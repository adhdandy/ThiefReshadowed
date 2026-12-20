#!/usr/bin/env python3
"""ThiefReshadowed static recompiler: lifts T3Main.exe (x86, PE32) to portable C.

    python -P tools/recomp/thiefreshadowed.py <T3Main.exe> -o build/gen [--config config/recomp.toml]

Pipeline
  1. Discover functions: entry point, TLS callbacks, `call` targets, prologues
     after padding, code addresses stored in data (vtables, EH tables) and
     code addresses used as immediates (SEH handlers, window procs, threads).
  2. Decode each function by recursive descent; resolve MSVC jump tables.
  3. Emit one C function per guest function. Guest registers live in a
     context struct, guest memory is addressed through R8/R16/R32/W*
     macros (identity-mapped on 32-bit Windows, base+offset elsewhere),
     arithmetic flags are lazily evaluated in C locals so the C compiler
     removes the ones nobody reads, and x87 is emulated with doubles.
  4. Apply the patch file (config/recomp.toml): instruction replacements and
     whole-function overrides implemented in C++.

Output: gen/t3_funcs.h, gen/t3_func_table.c, gen/t3_code_NNN.c, gen/report.txt.
The generated sources are derived from your copy of the game - do not
redistribute them.
"""

from __future__ import annotations

import argparse
import bisect
import collections
import os
import re
import struct
import sys
import tomllib
from pathlib import Path

import capstone
from capstone import x86_const as X

# ---------------------------------------------------------------------------
# PE image
# ---------------------------------------------------------------------------



# A condition whose flag-setting operation is known is emitted as the plain
# C comparison: the CC() helper is a switch on the operation, and in the big
# recompiled functions MSVC calls it rather than folding it. Same results as
# t3r_cc in recomp.h, for the operations listed; the rest keep CC().
def direct_cond(fop, cc):
    m = re.fullmatch(r"F_([A-Z]+)(8|16|32)", fop)
    if not m:
        return None
    op, bits = m.group(1), int(m.group(2))
    mask = {8: "0xFFu", 16: "0xFFFFu", 32: "0xFFFFFFFFu"}[bits]
    sign = {8: "0x80u", 16: "0x8000u", 32: "0x80000000u"}[bits]
    st = {8: "int8_t", 16: "int16_t", 32: "int32_t"}[bits]
    def mk(v):
        return v if bits == 32 else f"({v} & {mask})"
    zf = f"({mk('fr')} == 0)"
    sf = f"((fr & {sign}) != 0)"
    if op == "SUB":  # cmp / sub: compare the operands themselves
        a, b = mk("fa"), mk("fb")
        sa, sb = f"({st})fa", f"({st})fb"
        return {"E": f"({a} == {b})", "NE": f"({a} != {b})",
                "B": f"({a} < {b})", "AE": f"({a} >= {b})",
                "BE": f"({a} <= {b})", "A": f"({a} > {b})",
                "L": f"({sa} < {sb})", "GE": f"({sa} >= {sb})",
                "LE": f"({sa} <= {sb})", "G": f"({sa} > {sb})",
                "S": sf, "NS": f"!{sf}"}.get(cc)
    if op == "LOGIC":  # and / or / xor / test: CF = OF = 0
        return {"E": zf, "NE": f"!{zf}", "S": sf, "NS": f"!{sf}",
                "B": "0", "AE": "1", "O": "0", "NO": "1",
                "BE": zf, "A": f"!{zf}",
                "L": sf, "GE": f"!{sf}",
                "LE": f"({zf} || {sf})", "G": f"(!{zf} && !{sf})"}.get(cc)
    if op in ("ADD", "INC", "DEC"):
        if op == "ADD":
            cf = f"({mk('fr')} < {mk('fa')})"
            of = f"(((~(fa ^ fb) & (fa ^ fr)) & {sign}) != 0)"
        elif op == "INC":
            cf = "(fcf != 0)"
            of = f"({mk('fr')} == {sign})"
        else:
            cf = "(fcf != 0)"
            of = f"({mk('fa')} == {sign})"
        return {"E": zf, "NE": f"!{zf}", "S": sf, "NS": f"!{sf}",
                "B": cf, "AE": f"!{cf}", "O": of, "NO": f"!{of}",
                "BE": f"({cf} || {zf})", "A": f"(!{cf} && !{zf})",
                "L": f"({sf} != {of})", "GE": f"({sf} == {of})",
                "LE": f"({zf} || {sf} != {of})", "G": f"(!{zf} && {sf} == {of})"}.get(cc)
    return None

class Image:
    def __init__(self, data: bytes):
        self.data = data
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        nsec, = struct.unpack_from("<H", data, pe + 6)
        optsz, = struct.unpack_from("<H", data, pe + 20)
        opt = pe + 24
        self.timestamp, = struct.unpack_from("<I", data, pe + 8)
        self.entry_rva, = struct.unpack_from("<I", data, opt + 16)
        self.base, = struct.unpack_from("<I", data, opt + 28)
        self.dirs = [struct.unpack_from("<II", data, opt + 96 + i * 8) for i in range(16)]
        self.sections = []
        for i in range(nsec):
            o = opt + optsz + i * 40
            name, vsize, va, rsize, roff = struct.unpack_from("<8sIIII", data, o)
            chars, = struct.unpack_from("<I", data, o + 36)
            self.sections.append(dict(name=name.rstrip(b"\0").decode(), va=self.base + va,
                                      vsize=vsize, roff=roff, rsize=rsize, chars=chars))
        code = [s for s in self.sections if s["chars"] & 0x20000000]
        self.text_lo = min(s["va"] for s in code)
        self.text_hi = max(s["va"] + s["vsize"] for s in code)

    def in_text(self, va: int) -> bool:
        return self.text_lo <= va < self.text_hi

    def off(self, va: int):
        for s in self.sections:
            if s["va"] <= va < s["va"] + max(s["vsize"], s["rsize"]):
                rel = va - s["va"]
                return s["roff"] + rel if rel < s["rsize"] else None
        return None

    def u32(self, va: int):
        o = self.off(va)
        return None if o is None or o + 4 > len(self.data) else struct.unpack_from("<I", self.data, o)[0]

    def u8(self, va: int):
        o = self.off(va)
        return None if o is None else self.data[o]

    def bytes_at(self, va: int, n: int) -> bytes:
        o = self.off(va)
        return b"" if o is None else self.data[o:o + n]


# ---------------------------------------------------------------------------
# Decoding
# ---------------------------------------------------------------------------

MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
MD.detail = True

JCC = {
    "jo": "O", "jno": "NO", "jb": "B", "jae": "AE", "je": "E", "jne": "NE", "jbe": "BE",
    "ja": "A", "js": "S", "jns": "NS", "jp": "P", "jnp": "NP", "jl": "L", "jge": "GE",
    "jle": "LE", "jg": "G",
}
SETCC = {"set" + k[1:]: v for k, v in JCC.items()}
CMOVCC = {"cmov" + k[1:]: v for k, v in JCC.items()}
FCMOV = {"fcmovb": "B", "fcmove": "E", "fcmovbe": "BE", "fcmovu": "P", "fcmovnb": "AE",
         "fcmovne": "NE", "fcmovnbe": "A", "fcmovnu": "NP"}
TERMINATORS = {"ret", "retf", "iretd", "hlt", "int3", "ud2"}


class Func:
    __slots__ = ("start", "insns", "leaders", "tables", "tail_calls", "calls", "imms", "bad")

    def __init__(self, start):
        self.start = start
        self.insns = {}          # va -> capstone insn
        self.leaders = set()
        self.tables = {}         # jmp va -> (index_expr_info, [targets])
        self.tail_calls = set()
        self.calls = set()
        self.imms = set()
        self.bad = []            # (va, reason)


class Recompiler:
    def __init__(self, img: Image, config: dict):
        self.img = img
        self.cfg = config
        self.cache = {}
        self.funcs: dict[int, Func] = {}
        self.starts: set[int] = set()
        self.stats = collections.Counter()
        self.unimpl = collections.Counter()

    # -- decoding helpers --------------------------------------------------
    def insn(self, va):
        if va in self.cache:
            return self.cache[va]
        code = self.img.bytes_at(va, 16)
        ins = next(MD.disasm(code, va, 1), None) if code else None
        self.cache[va] = ins
        return ins

    def seed(self):
        img = self.img
        s = {img.base + img.entry_rva}
        tls_rva, _ = img.dirs[9]
        if tls_rva:
            cb = img.u32(img.base + tls_rva + 12)
            while cb:
                fn = img.u32(cb)
                if not fn:
                    break
                s.add(fn)
                cb += 4
        # Prologue after padding.
        prologues = (b"\x55\x8b\xec", b"\x6a\xff\x68", b"\x64\xa1\x00\x00\x00", b"\x83\xec",
                     b"\x81\xec", b"\x56\x8b\xf1", b"\x53\x56\x57", b"\x8b\x44\x24",
                     b"\x8b\x4c\x24", b"\x51\x56\x8b\xf1")
        for sec in img.sections:
            if not sec["chars"] & 0x20000000:
                continue
            blob = img.data[sec["roff"]:sec["roff"] + min(sec["vsize"], sec["rsize"])]
            for i in range(1, len(blob)):
                if blob[i - 1] in (0xCC, 0x90, 0xC3) and blob[i] not in (0xCC, 0x90) and \
                        blob.startswith(prologues, i) and (sec["va"] + i) % 16 == 0:
                    s.add(sec["va"] + i)
        # Code pointers stored in data sections (vtables, EH/scope tables).
        # Most dwords that merely fall inside .text are not code pointers, so
        # require either a function-boundary look (padding / ret before it) or
        # membership in a run of pointers into .text (vtables, tables).
        def boundary(v):
            p1 = img.bytes_at(v - 1, 1)
            p3 = img.bytes_at(v - 3, 3)
            return p1 in (b"\xcc", b"\x90", b"\xc3") or (len(p3) == 3 and p3[0] == 0xC2 and p3[2] == 0)

        for sec in img.sections:
            if sec["chars"] & 0x20000000:
                continue
            blob = img.data[sec["roff"]:sec["roff"] + min(sec["vsize"], sec["rsize"])]
            n = len(blob) // 4
            vals = struct.unpack_from(f"<{n}I", blob, 0)
            for i, v in enumerate(vals):
                if not img.in_text(v):
                    continue
                run = (i > 0 and img.in_text(vals[i - 1])) or (i + 1 < n and img.in_text(vals[i + 1]))
                if (run or boundary(v)) and self.insn(v) is not None:
                    s.add(v)
        s |= self.eh_seeds()
        for a in self.cfg.get("extra_functions", []):
            s.add(int(a))
        return s

    def eh_seeds(self):
        """Code reached only through exception metadata: SEH scope-table
        filters, __except handlers and __finally blocks (called by the CRT's
        _except_handler3 / _local_unwind), and C++ unwind actions and catch
        handlers (called by __CxxFrameHandler)."""
        img = self.img
        found = set()

        def code(v):
            return v is not None and img.in_text(v) and self.insn(v) is not None

        def data(v):
            return v is not None and img.off(v) is not None and not img.in_text(v)

        # C++ FuncInfo: {magic, maxState, pUnwindMap, nTryBlocks, pTryBlockMap, ...}
        for sec in img.sections:
            if sec["chars"] & 0x20000000:
                continue
            blob = img.data[sec["roff"]:sec["roff"] + min(sec["vsize"], sec["rsize"])]
            for i in range(0, len(blob) - 28, 4):
                magic, max_state, unwind, ntry, trymap = struct.unpack_from("<5I", blob, i)
                if magic not in (0x19930520, 0x19930521, 0x19930522) or max_state > 4096 or ntry > 1024:
                    continue
                if max_state and not data(unwind):
                    continue
                for k in range(max_state):
                    act = img.u32(unwind + 8 * k + 4)
                    if act and code(act):
                        found.add(act)
                if ntry and data(trymap):
                    for t in range(ntry):
                        ncatch = img.u32(trymap + 20 * t + 12) or 0
                        handlers = img.u32(trymap + 20 * t + 16)
                        if ncatch > 256 or not data(handlers):
                            continue
                        for h in range(ncatch):
                            addr = img.u32(handlers + 16 * h + 12)
                            if code(addr):
                                found.add(addr)
        cxx = len(found)

        # SEH3 scope tables, pushed as an immediate in the prologue:
        #   push -1 / push table / push _except_handler3   or
        #   push size / push table / call __SEH_prolog
        # Entries are {enclosing level, filter (0 = __finally), handler}.
        for sec in img.sections:
            if not sec["chars"] & 0x20000000:
                continue
            blob = img.data[sec["roff"]:sec["roff"] + min(sec["vsize"], sec["rsize"])]
            i = blob.find(b"\x68")
            while i >= 0 and i + 5 <= len(blob):
                table = struct.unpack_from("<I", blob, i + 1)[0]
                nxt = blob[i + 5:i + 6]
                if data(table) and nxt in (b"\x68", b"\xe8", b"\x64"):
                    entries = []
                    for k in range(64):
                        prev, flt, hnd = (img.u32(table + 12 * k + j) for j in (0, 4, 8))
                        if prev is None or not (prev == 0xFFFFFFFF or prev < k):
                            break
                        if flt and not code(flt) or not code(hnd):
                            break
                        entries.append((flt, hnd))
                    if entries and img.u32(table) == 0xFFFFFFFF:
                        for flt, hnd in entries:
                            if flt:
                                found.add(flt)
                            found.add(hnd)
                i = blob.find(b"\x68", i + 1)
        self.stats["EH seeds (C++)"] = cxx
        self.stats["EH seeds (SEH)"] = len(found) - cxx
        return found

    def decode(self, start: int) -> Func:
        f = Func(start)
        work = [start]
        f.leaders.add(start)
        while work:
            va = work.pop()
            while True:
                if va in f.insns:
                    f.leaders.add(va)
                    break
                ins = self.insn(va)
                if ins is None or not self.img.in_text(va):
                    f.bad.append((va, "undecodable"))
                    f.insns[va] = None
                    break
                f.insns[va] = ins
                m = ins.mnemonic
                nxt = va + ins.size
                for op in ins.operands:
                    if op.type == X.X86_OP_IMM and self.img.in_text(op.imm & 0xFFFFFFFF) \
                            and m not in JCC and m not in ("jmp", "call", "jecxz", "loop", "loope", "loopne"):
                        f.imms.add(op.imm & 0xFFFFFFFF)
                    if op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 \
                            and self.img.in_text(op.mem.disp & 0xFFFFFFFF) and m == "mov":
                        pass
                if m in JCC or m in ("jecxz", "loop", "loope", "loopne"):
                    t = ins.operands[0].imm
                    if t in self.starts and t != start:
                        f.tail_calls.add(t)
                    else:
                        f.leaders.add(t)
                        work.append(t)
                    f.leaders.add(nxt)
                    va = nxt
                    continue
                if m == "jmp":
                    op = ins.operands[0]
                    if op.type == X.X86_OP_IMM:
                        t = op.imm
                        if t in self.starts and t != start:
                            f.tail_calls.add(t)
                        elif self.img.in_text(t):
                            f.leaders.add(t)
                            work.append(t)
                        else:
                            f.bad.append((va, "jmp outside text"))
                    else:
                        tbl = self.jump_table(f, ins)
                        if tbl:
                            f.tables[va] = tbl
                            for t in tbl[1]:
                                f.leaders.add(t)
                                work.append(t)
                    break
                if m == "call":
                    op = ins.operands[0]
                    if op.type == X.X86_OP_IMM:
                        f.calls.add(op.imm)
                    if self.noreturn_call(ins):
                        break
                    va = nxt
                    continue
                if m in TERMINATORS or m.startswith("ret"):
                    break
                va = nxt
        return f

    def noreturn_call(self, ins) -> bool:
        op = ins.operands[0]
        if op.type == X.X86_OP_IMM:
            return op.imm in self.noreturn
        return False

    def jump_table(self, f: Func, ins):
        op = ins.operands[0]
        if op.type != X.X86_OP_MEM or op.mem.base != 0 or op.mem.index == 0 or op.mem.scale != 4:
            return None
        table = op.mem.disp & 0xFFFFFFFF
        idx = ins.reg_name(op.mem.index)
        # Look back for "cmp idx, N" / "movzx idx, byte [idx2 + tbl2]".
        prev = self.prev_insns(f, ins.address, 12)
        bound = None
        byte_table = None
        for p in prev:
            if p.mnemonic == "movzx" and p.operands[0].type == X.X86_OP_REG and \
                    p.reg_name(p.operands[0].reg) == idx and p.operands[1].type == X.X86_OP_MEM and \
                    p.operands[1].size == 1 and p.operands[1].mem.base == 0:
                byte_table = (p.operands[1].mem.disp & 0xFFFFFFFF,
                              p.reg_name(p.operands[1].mem.index) if p.operands[1].mem.index else
                              p.reg_name(p.operands[1].mem.base))
                idx2 = byte_table[1]
                for q in prev:
                    if q.address < p.address and q.mnemonic == "cmp" and q.operands[0].type == X.X86_OP_REG \
                            and q.reg_name(q.operands[0].reg) == idx2 and q.operands[1].type == X.X86_OP_IMM:
                        n = q.operands[1].imm + 1
                        if 0 < n <= 4096:
                            entries = [self.img.u8(byte_table[0] + i) for i in range(n)]
                            if None not in entries:
                                bound = max(entries) + 1
                break
            if p.mnemonic == "cmp" and p.operands[0].type == X.X86_OP_REG and \
                    p.reg_name(p.operands[0].reg) == idx and p.operands[1].type == X.X86_OP_IMM:
                bound = p.operands[1].imm + 1
                break
        # The emitted code switches on the *loaded target address*, so the
        # set only has to contain every possible target, not be exact.
        # Collect plausible entries forwards (tolerating a few leading
        # non-pointers, e.g. a table whose entry 0 overlaps the jmp itself)
        # and backwards (hand-written CRT asm indexes with negative values).
        def ok(t):
            return t is not None and self.img.in_text(t) and abs(t - ins.address) <= 0x40000

        targets = set()
        limit = bound if bound and 0 < bound <= 4096 else 1024
        misses = 0
        for i in range(limit):
            t = self.img.u32(table + i * 4)
            if ok(t):
                targets.add(t)
            elif targets or misses >= 2:
                if not bound:
                    break
            else:
                misses += 1
        for i in range(1, 17):
            t = self.img.u32(table - i * 4)
            if not ok(t):
                break
            targets.add(t)
        if not targets:
            return None
        self.stats["jump tables"] += 1
        return (idx, sorted(targets))

    def prev_insns(self, f: Func, va: int, n: int):
        """Previous decoded instructions in address order (linear, same function)."""
        out = []
        keys = sorted(k for k in f.insns if k < va and f.insns[k] is not None)
        for k in reversed(keys[-n:]):
            out.append(f.insns[k])
        return out

    def discover(self):
        self.noreturn = {int(a) for a in self.cfg.get("noreturn", [])}
        self.starts = self.seed()
        pending = set(self.starts)
        while pending:
            batch = sorted(pending)
            pending = set()
            for s in batch:
                if s in self.funcs:
                    continue
                f = self.decode(s)
                self.funcs[s] = f
                for t in f.calls | f.imms | f.tail_calls:
                    if self.img.in_text(t) and t not in self.starts and self.insn(t) is not None:
                        self.starts.add(t)
                        pending.add(t)
            # A newly found start may turn an earlier intra-function jmp into a
            # tail call; that is harmless (code is duplicated), so no redo.
        self.stats["functions"] = len(self.funcs)
        self.stats["instructions"] = sum(len(f.insns) for f in self.funcs.values())


# ---------------------------------------------------------------------------
# C emission
# ---------------------------------------------------------------------------

REG32 = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"}
REG16 = {"ax": "eax", "cx": "ecx", "dx": "edx", "bx": "ebx", "sp": "esp", "bp": "ebp",
         "si": "esi", "di": "edi"}
REG8L = {"al": "eax", "cl": "ecx", "dl": "edx", "bl": "ebx"}
REG8H = {"ah": "eax", "ch": "ecx", "dh": "edx", "bh": "ebx"}
UT = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}
ST = {1: "int8_t", 2: "int16_t", 4: "int32_t", 8: "int64_t"}
SZ = {1: 0, 2: 1, 4: 2}


HUGE_BLOCK = 400  # instructions in one basic block


def write_if_changed(path, text):
    """Keeps timestamps of unchanged generated files so rebuilds stay incremental."""
    if path.exists() and path.read_text() == text:
        return
    path.write_text(text)


def sti(name):
    """x87 register index from a capstone name such as 'st(3)'."""
    digits = "".join(ch for ch in name if ch.isdigit())
    return digits or "0"


def hx(v):
    return f"0x{v & 0xFFFFFFFF:X}u"


class X87Cache:
    """Keeps the x87 stack in C locals across a function.

    The lifted statements use ST(i), FPUSH(v), FPOP() and FSW(), which index
    Ctx::st by the runtime ftop: every operation reloads ftop and goes
    through memory. Between two points that may look at Ctx the depth change
    is known statically, so each stack position (relative to `ft`, a local
    copy of ftop) can be a local. The locals are written back to Ctx
    ("flush") before anything that may look at the stack: returns, calls,
    helpers taking `c`. After a call the cache restarts from Ctx.

    Across labels: every path into a label hands over the same state, the
    label's "entry set": `ft` rebased to the top of the stack and a fixed
    set of positions (relative to that top) held in locals. Each jump and
    fall-through into the label emits a transition: locals renamed to their
    rebased positions, entry-set positions not held loaded from Ctx, held
    ones outside it stored. Any entry set is correct; emit() grows them to a
    fixpoint (the union of what the paths into each label hold), so a loop
    keeps its accumulators in registers. Labels where that cannot work
    (function entry, patched code, traced functions, entry sets naming one
    register twice) are "reset" labels: paths flush and the label reloads
    ftop. Positions not held are read from Ctx.

    Positions 8 apart are one register: code that pushes without popping
    (fld ... ffree) walks the top round the stack, so a pushed position can
    meet a held one 8 away. canon() keeps one name per register, and a
    flush asserts it."""

    TOKEN = re.compile(r"(?<![\w.])(?:ST\((\d)\)(\s*=(?!=))?|(FPUSH\()|(FPOP\(\))|(FSW\(\)))")
    CALL = re.compile(r"\b([A-Za-z_]\w*)\(c[,)]")
    # Helpers that take c only for the control word.
    PURE = {"t3r_fist16", "t3r_fist32", "t3r_fist64", "t3r_fround"}
    EXIT = re.compile(r"\bgoto\b|\breturn\b")
    GOTO = re.compile(r"\bgoto L([0-9A-F]{8});")

    def __init__(self, entry=None, dirty_in=None, resets=()):
        self.on = not os.environ.get("T3R_NO_X87_CACHE")
        self.used = set()
        self.entry = entry if entry is not None else {}     # label -> entry set
        self.dirty_in = dirty_in if dirty_in is not None else {}  # label -> positions maybe dirty
        self.resets = set(resets)
        self.seen = collections.defaultdict(set)        # label -> positions paths hold
        self.seen_dirty = collections.defaultdict(set)  # label -> positions paths hold dirty
        self.reset()

    def reset(self):
        self.d = 0          # pushes since ft was read (negative: pops)
        self.synced = 0     # depth Ctx::ftop reflects (None: unknown)
        self.over = {}      # position -> local holding it
        self.dirty = set()  # positions whose local differs from Ctx

    @staticmethod
    def off(q):
        return f"ft + {q}u" if q >= 0 else f"ft - {-q}u"

    def slot(self, q):
        return f"c->st[({self.off(q)}) & 7u]"

    def local(self, q):
        n = f"x87_{q + 32}"
        self.used.add(n)
        return n

    def _flush_code(self):
        # Two dirty names for one register would store a stale value (canon
        # keeps them apart).
        assert len({q & 7 for q in self.dirty}) == len(self.dirty), sorted(self.dirty)
        out = [f"{self.slot(q)} = {self.over[q]};" for q in sorted(self.dirty)]
        if self.d != self.synced:
            out.append(f"c->ftop = ({self.off(-self.d)}) & 7u;")
        return out

    def flush(self):
        out = self._flush_code()
        self.dirty.clear()
        self.synced = self.d
        return " ".join(out)

    def cached(self, va):
        return self.on and va not in self.resets

    def transition(self, va):
        """Code for a jump (or fall-through) to label va from the current
        state; changes nothing (it may sit in a conditional branch)."""
        if not self.on:
            return ""
        if not self.cached(va):
            return " ".join(self._flush_code())
        held = {q + self.d for q in self.over}
        self.seen[va] |= held
        self.seen_dirty[va] |= {q + self.d for q in self.dirty}
        want = self.entry.get(va, set())
        # (Ctx::ftop is left as it is: the label does not know it is in step.)
        out = [f"{self.slot(q)} = {self.over[q]};" for q in sorted(self.dirty) if q + self.d not in want]
        temps, sets = [], []
        for i, qn in enumerate(sorted(want)):
            q = qn - self.d
            self.canon(q)
            src = self.over.get(q) or self.slot(q)
            dst = self.local(qn)
            if src != dst:
                temps.append(f"double x87t_{i} = {src};")
                sets.append(f"{dst} = x87t_{i};")
        if self.d:
            temps.append(f"ft = ({self.off(-self.d)}) & 7u;")
        return " ".join(out + temps + sets)

    def from_ctx(self, va):
        """A jump to label va made where Ctx holds the whole stack (inside a
        statement that runs on Ctx)."""
        if not self.cached(va):
            return ""
        want = self.entry.get(va, set())
        return " ".join(["ft = c->ftop;"] + [f"{self.local(q)} = {self.slot(q)};" for q in sorted(want)])

    def label(self, va=None):
        """At a label: the state every path into it handed over."""
        if va is None or not self.cached(va):
            self.reset()
            return "ft = c->ftop;"
        want = self.entry.get(va, set())
        self.d = 0
        self.synced = None
        self.over = {q: self.local(q) for q in want}
        self.dirty = set(self.dirty_in.get(va, want)) & set(want)
        return ""

    def _gotos(self, s, fn):
        return self.GOTO.sub(lambda m: (lambda t: f"{{ {t} goto L{m.group(1)}; }}" if t else m.group(0))(
            fn(int(m.group(1), 16))), s)

    def statement(self, s):
        if not self.on:
            return s
        has_x87 = bool(self.TOKEN.search(s))
        calls = any(m.group(1) not in self.PURE for m in self.CALL.finditer(s))
        if calls or "c->ftop" in s or "c->st[" in s or (has_x87 and self.EXIT.search(s)):
            # Runs on Ctx itself: sync, run, restart from Ctx.
            pre = self.flush()
            self.reset()
            s = self._gotos(s, self.from_ctx)
            return f"{pre} {s} ft = c->ftop;".strip()
        if self.EXIT.search(s):
            pre = self.flush() if re.search(r"\breturn\b", s) else ""
            s = self._gotos(s, self.transition)
            return f"{pre} {s}".strip()
        if not has_x87:
            return s
        pre = []
        body = self.rewrite(s, pre)
        return " ".join(pre + [body])

    @staticmethod
    def _close(s, i):
        """Index of the ')' closing the '(' at s[i]."""
        depth = 0
        for j in range(i, len(s)):
            if s[j] == "(":
                depth += 1
            elif s[j] == ")":
                depth -= 1
                if depth == 0:
                    return j
        raise ValueError(s)

    @staticmethod
    def _end(s, i):
        """Index of the ';' ending the expression starting at s[i]."""
        depth = 0
        for j in range(i, len(s)):
            if s[j] in "([":
                depth += 1
            elif s[j] in ")]":
                depth -= 1
            elif s[j] == ";" and depth == 0:
                return j
        raise ValueError(s)

    def canon(self, q, overwrite=False):
        """Positions 8 apart are the same register: before position q is
        used, another held name for it is renamed to q (its value is the
        register's), or dropped when q is about to be overwritten."""
        for p in [p for p in self.over if p != q and (p - q) % 8 == 0]:
            name = self.over.pop(p)
            was_dirty = p in self.dirty
            self.dirty.discard(p)
            if not overwrite and q not in self.over:
                self.over[q] = name
                if was_dirty:
                    self.dirty.add(q)

    def rewrite(self, s, pre):
        out, i = [], 0
        while True:
            m = self.TOKEN.search(s, i)
            if not m:
                out.append(s[i:])
                return "".join(out)
            out.append(s[i:m.start()])
            if m.group(1) is not None:
                q = int(m.group(1)) - self.d
                if m.group(2):  # ST(k) = rhs;  (rhs reads the old values)
                    end = self._end(s, m.end())
                    rhs = self.rewrite(s[m.end():end], pre)
                    self.canon(q)
                    if q not in self.over:
                        # Load it first: the assignment may be conditional (fcmov).
                        self.over[q] = self.local(q)
                        pre.append(f"{self.over[q]} = {self.slot(q)};")
                    out.append(f"{self.over[q]} = {rhs.strip()}")
                    self.dirty.add(q)
                    i = end
                else:
                    self.canon(q)
                    out.append(self.over.get(q) or self.slot(q))
                    i = m.end()
            elif m.group(3):
                end = self._close(s, m.end() - 1)
                expr = self.rewrite(s[m.end():end], pre)
                self.d += 1
                q = -self.d
                self.canon(q, overwrite=True)
                self.over[q] = self.local(q)
                self.dirty.add(q)
                out.append(f"({self.over[q]} = ({expr}))")
                i = end + 1
            elif m.group(4):
                q = -self.d
                self.over.pop(q, None)
                self.dirty.discard(q)
                self.d -= 1
                out.append("(void)0")
                i = m.end()
            else:
                out.append(f"((c->fsw & ~0x3800u) | ((({self.off(-self.d)}) & 7u) << 11))")
                i = m.end()


class RegCache:
    """Keeps the guest's general registers in C locals across a function.

    Lifted statements name registers as Ctx fields (c->eax), which the C
    compiler has to keep in memory: every call may read or change them. Here
    each register the function names becomes a local (v_eax) for the whole
    function, read from Ctx at entry. Ctx is only brought up to date where
    something else can look at it: before each call or helper that takes
    `c` (the registers this function writes are stored), after it (every
    register it names is read back, as the callee may have changed it), and
    before returning. A register the function never writes always equals its
    Ctx field, so it is never stored. Nothing else reads Ctx while the
    function runs: guest C++ exceptions are not unwound through recompiled
    frames, and native callbacks enter through a fresh call."""

    # fsw, the x87 status word, too: fcom's result then stays in a local.
    REGS = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "fsw")
    FIELD = re.compile(r"\bc->(eax|ecx|edx|ebx|esp|ebp|esi|edi|fsw)\b")
    CALL = re.compile(r"(?<![\w.>])([A-Za-z_]\w*)\(c([,)])")
    # Helpers that take c only for the x87 control word.
    PURE = X87Cache.PURE
    WRITE = re.compile(r"\bv_(e[a-z]{2}|fsw)\s*(?:(?:<<|>>|[-+*/%&|^])?=(?!=)|\+\+|--)|(?:\+\+|--)v_(e[a-z]{2})\b"
                       r"|\b(?:SET16|SETLO8|SETHI8)\(v_(e[a-z]{2})\b|\b(PUSH32R|POP32R)\(")
    OUT, IN = "@SYNC_OUT@", "@SYNC_IN@"

    def __init__(self):
        self.on = not os.environ.get("T3R_NO_REG_CACHE")

    def statement(self, s):
        if not self.on:
            return s
        # FSW() (left when the x87 cache is off) reads c->fsw.
        s = s.replace("FSW()", "((c->fsw & ~0x3800u) | (c->ftop << 11))")
        # The push and pop macros use c->esp: their local-esp forms.
        s = self.FIELD.sub(r"v_\1", s).replace("PUSH32(", "PUSH32R(").replace("POP32()", "POP32R()")
        if re.search(r"\bc->(?:eax|ecx|edx|ebx|esp|ebp|esi|edi)\b|\bPOP32\(|\bPUSH32\(", s):
            raise RuntimeError(f"RegCache: register access left in {s}")
        # Calls as statements: store before, reload after.
        for m in reversed(list(self.CALL.finditer(s))):
            if m.group(1) in self.PURE:
                continue
            before = s[:m.start()].rstrip()
            if before and before[-1] not in ";{}:)/":
                raise RuntimeError(f"RegCache: call inside an expression: {s}")
            close = X87Cache._close(s, m.end(1))
            end = close + 1
            while end < len(s) and s[end] == " ":
                end += 1
            if end >= len(s) or s[end] != ";":
                raise RuntimeError(f"RegCache: call not ending a statement: {s}")
            s = f"{s[:m.start()]}{{ {self.OUT} {s[m.start():end + 1]} {self.IN} }}{s[end + 1:]}"
        s = re.sub(r"\breturn;", f"{{ {self.OUT} return; }}", s)
        # A tail call: Ctx is already what the callee left.
        return s.replace(f"{self.IN} }} {{ {self.OUT} return; }}", "} return;")

    def patch(self, s):
        """A [[patch]] from recomp.toml runs on Ctx itself: its host helpers
        may read the guest registers without being passed c. Ctx is brought
        up to date before it, and the locals read back after it and before
        each of its gotos (a return leaves Ctx as the patch left it)."""
        if not self.on:
            return s
        s = re.sub(r"\bgoto (L[0-9A-Fa-f]{8});", rf"{{ {self.IN} goto \1; }}", s)
        return f"{self.OUT} {s} {self.IN}"

    def finish(self, lines):
        """Fills in the syncs and returns the declaration line (or None)."""
        if not self.on:
            return None
        text = "\n".join(lines)
        named = [r for r in self.REGS
                 if re.search(rf"\bv_{r}\b", text) or (r == "esp" and re.search(r"\b(?:PUSH32R|POP32R)\(", text))]
        written = set()
        for m in self.WRITE.finditer(text):
            written.add("esp" if m.group(4) else m.group(1) or m.group(2) or m.group(3))
        out = " ".join(f"c->{r} = v_{r};" for r in named if r in written)
        inn = " ".join(f"v_{r} = c->{r};" for r in named)
        for i, line in enumerate(lines):
            if self.OUT in line or self.IN in line:
                lines[i] = line.replace(self.OUT, out).replace(self.IN, inn)
        if not named:
            return None
        return "  uint32_t " + ", ".join(f"v_{r} = c->{r}" for r in named) + ";"


class Lift:
    """Lifts one function."""

    def __init__(self, rc: Recompiler, f: Func):
        self.rc = rc
        self.f = f
        self.out = []
        self.static_fop = None  # flag op known in the current block

    # -- operands -----------------------------------------------------------
    def reg_read(self, name):
        if name in REG32:
            return f"c->{name}"
        if name in REG16:
            return f"((uint16_t)c->{REG16[name]})"
        if name in REG8L:
            return f"((uint8_t)c->{REG8L[name]})"
        if name in REG8H:
            return f"((uint8_t)(c->{REG8H[name]} >> 8))"
        raise Unsupported(f"register {name}")

    def reg_write(self, name, v):
        if name in REG32:
            return f"c->{name} = (uint32_t)({v});"
        if name in REG16:
            return f"SET16(c->{REG16[name]}, {v});"
        if name in REG8L:
            return f"SETLO8(c->{REG8L[name]}, {v});"
        if name in REG8H:
            return f"SETHI8(c->{REG8H[name]}, {v});"
        raise Unsupported(f"register {name}")

    def addr(self, ins, op):
        m = op.mem
        parts = []
        if m.segment:
            seg = ins.reg_name(m.segment)
            if seg == "fs":
                parts.append("c->fs_base")
            elif seg not in ("ds", "ss", "es", "cs"):
                raise Unsupported(f"segment {seg}")
        if m.base:
            parts.append(self.reg_read(ins.reg_name(m.base)))
        if m.index:
            r = self.reg_read(ins.reg_name(m.index))
            parts.append(r if m.scale == 1 else f"{r}*{m.scale}")
        if m.disp or not parts:
            parts.append(hx(m.disp))
        return "(uint32_t)(" + " + ".join(parts) + ")"

    def read(self, ins, op, size=None):
        size = size or op.size
        if op.type == X.X86_OP_REG:
            return self.reg_read(ins.reg_name(op.reg))
        if op.type == X.X86_OP_IMM:
            return f"(({UT[size]}){hx(op.imm)})"
        if op.type == X.X86_OP_MEM:
            return f"R{size * 8}({self.addr(ins, op)})"
        raise Unsupported("operand")

    def write(self, ins, op, v, size=None):
        size = size or op.size
        if op.type == X.X86_OP_REG:
            return self.reg_write(ins.reg_name(op.reg), v)
        if op.type == X.X86_OP_MEM:
            return f"W{size * 8}({self.addr(ins, op)}, {v});"
        raise Unsupported("write operand")

    # For read-modify-write on memory, bind the address once.
    def rmw(self, ins, op):
        if op.type == X.X86_OP_MEM:
            size = op.size
            return (f"uint32_t A = {self.addr(ins, op)};", f"R{size * 8}(A)",
                    lambda v: f"W{size * 8}(A, {v});")
        return ("", self.read(ins, op), lambda v: self.write(ins, op, v))

    # -- flags ----------------------------------------------------------------
    def setf(self, op, size, a, b, r):
        code = f"F_{op}{8 * size}"
        self.static_fop = code
        return f"fop = {code}; fa = (uint32_t)({a}); fb = (uint32_t)({b}); fr = (uint32_t)({r});"

    def cond(self, cc):
        fop = self.static_fop or "fop"
        direct = direct_cond(self.static_fop, cc) if self.static_fop else None
        return direct or f"CC({fop}, fa, fb, fr, fcf, CC_{cc})"

    def keep_cf(self):
        # INC/DEC/rotates read the carry produced so far.
        return f"fcf = {self.cond('B')};"

    # -- control flow -------------------------------------------------------
    def call_target(self, t):
        ov = self.rc.overrides.get(t)
        return ov if ov else f"f{t:08X}"

    def goto_or_tail(self, t):
        f = self.f
        if t in f.tail_calls or (t not in f.insns and t in self.rc.funcs):
            return f"{{ {self.call_target(t)}(c); return; }}"
        if t in f.insns and f.insns[t] is not None:
            return f"goto L{t:08X};"
        return f"T3R_BADJUMP(c, {hx(t)});"

    # -- main -----------------------------------------------------------------
    def emit(self):
        f = self.f
        o = self.out
        o.append(f"void f{f.start:08X}(Ctx* T3R_RESTRICT c) {{")
        o.append("  uint32_t fa = 0, fb = 0, fr = 0, fcf = 0; int fop = F_EFL32; (void)fa; (void)fb; (void)fr; (void)fcf; (void)fop;")
        regs = RegCache()
        decl_at = len(o)
        o.append("  uint32_t ft = c->ftop; (void)ft;")
        # Entry may not be the lowest address.
        if min(f.insns) != f.start:
            o.append(f"  goto L{f.start:08X};")
        # Lift once: ("label", va, falls_into), ("x", stmt), ("trace", stmt),
        # ("patch", comment, stmt). The x87 cache then runs over these until
        # its label entry sets settle.
        items = []
        prev_fallthrough = False
        block_len = max_block = 0
        for va in sorted(f.insns):
            ins = f.insns[va]
            block_len += 1
            if va in f.leaders or va in self.rc.patch_labels or not prev_fallthrough:
                items.append(("label", va, prev_fallthrough))
                if f.start in self.rc.traced:
                    items.append(("trace", f"t3r_trace(c, {hx(va)});"))
                self.static_fop = None
                block_len = 0
            max_block = max(max_block, block_len)
            if ins is None:
                items.append(("x", f"T3R_UNDECODABLE(c, {hx(va)});"))
                prev_fallthrough = False
                continue
            patch = self.rc.patches.get(va)
            if patch is not None:
                items.append(("patch", f"/* patched {ins.mnemonic} {ins.op_str} */", patch))
                self.static_fop = None
                stmt = None
                ft = True
            else:
                try:
                    stmt, ft = self.lift(ins)
                except Unsupported as e:
                    self.rc.unimpl[ins.mnemonic] += 1
                    stmt, ft = f'T3R_UNIMPL(c, {hx(va)}, "{ins.mnemonic} {ins.op_str}");', False
                    self.static_fop = None
            if stmt is not None:
                items.append(("x", stmt))
            nxt = va + ins.size
            # Falling into an address we did not decode (e.g. after a call that
            # returned into data) must not silently run the next function.
            if ft and nxt not in f.insns:
                items.append(("x", self.goto_or_tail(nxt) if nxt in self.rc.funcs else
                              f"T3R_BADJUMP(c, {hx(nxt)});"))
                ft = False
            prev_fallthrough = ft

        resets = {f.start} | (set(self.rc.patch_labels) & set(f.insns))
        if f.start in self.rc.traced:
            resets |= {it[1] for it in items if it[0] == "label"}
        entry, dirty_in = {}, {}
        has_x87 = any(it[0] != "label" and X87Cache.TOKEN.search(it[-1]) for it in items)
        for _ in range(8 if has_x87 else 1):
            x87, lines = self.x87_pass(items, entry, dirty_in, resets)
            # An entry set must name distinct registers (positions 8 apart
            # are the same one): otherwise the label reloads from Ctx.
            bad = set()
            for va, held in x87.seen.items():
                u = held | entry.get(va, set())
                if any(not -8 <= q <= 7 for q in u) or len({q & 7 for q in u}) != len(u):
                    bad.add(va)
            if bad - resets:
                resets |= bad
                continue
            new_dirty = {va: x87.seen_dirty[va] & x87.seen[va] for va in x87.seen}
            if all(x87.seen[va] <= entry.get(va, set()) for va in x87.seen) and all(
                    new_dirty[va] <= dirty_in.get(va, set()) for va in new_dirty):
                break
            entry = {va: entry.get(va, set()) | x87.seen[va] for va in x87.seen}
            dirty_in = {va: dirty_in.get(va, set()) | new_dirty.get(va, set()) for va in entry}
        else:
            # Did not settle: every entry-set position may be dirty (always safe).
            x87, lines = self.x87_pass(items, entry, {va: set(e) for va, e in entry.items()}, resets)
            self.rc.stats["functions whose x87 entry sets did not settle"] += 1
        for kind, text in lines:
            if kind == "label":
                o.append(text)
            elif kind == "patch":
                o.append(f"  {text[0]} {regs.patch(text[1])}")
            else:
                o.append("  " + regs.statement(text))
        if x87.used:
            o.insert(decl_at, f"  double {', '.join(sorted(x87.used))};")
        regs_decl = regs.finish(o)
        if regs_decl:
            o.insert(decl_at, regs_decl)
        o.append("}")
        if max_block > HUGE_BLOCK:
            # MSVC's global optimiser is superlinear on very long basic blocks
            # (e.g. giant static initialisers); those compile with local
            # optimisation only.
            self.rc.stats["functions without global optimisation"] += 1
            o.insert(0, "#ifdef _MSC_VER\n#pragma optimize(\"g\", off)\n#endif")
            o.append("#ifdef _MSC_VER\n#pragma optimize(\"\", on)\n#endif")
        return "\n".join(o)

    @staticmethod
    def x87_pass(items, entry, dirty_in, resets):
        """Runs the x87 cache over the lifted items (see emit)."""
        x87 = X87Cache(entry, dirty_in, resets)
        lines = []
        for it in items:
            if it[0] == "label":
                _, va, falls_into = it
                if falls_into:
                    t = x87.transition(va)
                    if t:
                        lines.append(("x", f"{{ {t} }}"))
                lines.append(("label", f"L{va:08X}:; {x87.label(va)}"))
            elif it[0] == "trace":
                lines.append(("x", it[1]))
            elif it[0] == "patch":
                lines.append(("patch", (it[1], x87.statement(it[2]))))
            else:
                lines.append(("x", x87.statement(it[1])))
        return x87, lines

    def lift(self, ins):
        """Returns (C statement, falls_through)."""
        m = ins.mnemonic
        ops = ins.operands
        va = ins.address
        nxt = va + ins.size
        h = getattr(self, "i_" + m.replace(" ", "_"), None)
        if m in JCC:
            return f"if ({self.cond(JCC[m])}) {self.goto_or_tail(ops[0].imm)}", True
        if m in SETCC:
            return self.write(ins, ops[0], f"{self.cond(SETCC[m])} ? 1 : 0"), True
        if m in CMOVCC:
            return f"if ({self.cond(CMOVCC[m])}) {self.write(ins, ops[0], self.read(ins, ops[1]))}", True
        if m in FCMOV:
            src = ins.reg_name(ops[1].reg)
            return f"if ({self.cond(FCMOV[m])}) ST(0) = ST({sti(src)});", True
        if h is None:
            raise Unsupported(m)
        r = h(ins, ops)
        if isinstance(r, tuple):
            return r
        return r, True

    # ---- data movement ----
    def i_mov(self, ins, ops):
        if ops[0].type == X.X86_OP_REG and ins.reg_name(ops[0].reg) in ("ds", "es", "fs", "gs", "ss", "cs") or \
                ops[1].type == X.X86_OP_REG and ins.reg_name(ops[1].reg) in ("ds", "es", "fs", "gs", "ss", "cs"):
            raise Unsupported("segment move")
        return self.write(ins, ops[0], self.read(ins, ops[1]))

    def i_movzx(self, ins, ops):
        return self.write(ins, ops[0], f"(uint32_t){self.read(ins, ops[1])}")

    def i_movsx(self, ins, ops):
        s = ops[1].size
        return self.write(ins, ops[0], f"(uint32_t)(int32_t)({ST[s]}){self.read(ins, ops[1])}")

    def i_lea(self, ins, ops):
        return self.write(ins, ops[0], self.addr(ins, ops[1]))

    def i_xchg(self, ins, ops):
        a0, ra, wa = self.rmw(ins, ops[0])
        rb = self.read(ins, ops[1])
        wb = self.write(ins, ops[1], "t0")
        return f"{{ {a0} uint32_t t0 = {ra}; uint32_t t1 = {rb}; {wb} {wa('t1')} }}"

    def i_push(self, ins, ops):
        if ops[0].type == X.X86_OP_REG and ins.reg_name(ops[0].reg) in ("ds", "es", "fs", "gs", "ss", "cs"):
            raise Unsupported("push sreg")
        v = self.read(ins, ops[0], 4 if ops[0].type == X.X86_OP_IMM else None)
        if ops[0].size == 2:
            return f"{{ uint16_t t = {v}; c->esp -= 2; W16(c->esp, t); }}"
        return f"{{ uint32_t t = (uint32_t){v}; PUSH32(t); }}"

    def i_pop(self, ins, ops):
        if ops[0].type == X.X86_OP_MEM:
            # pop [esp+x] uses esp after the increment.
            return f"{{ uint32_t t = R32(c->esp); c->esp += 4; {self.write(ins, ops[0], 't')} }}"
        return f"{{ uint32_t t = R32(c->esp); c->esp += 4; {self.write(ins, ops[0], 't')} }}"

    def i_pushal(self, ins, ops):
        return ("{ uint32_t t = c->esp; PUSH32(c->eax); PUSH32(c->ecx); PUSH32(c->edx); PUSH32(c->ebx);"
                " PUSH32(t); PUSH32(c->ebp); PUSH32(c->esi); PUSH32(c->edi); }")

    def i_popal(self, ins, ops):
        return ("{ c->edi = POP32(); c->esi = POP32(); c->ebp = POP32(); c->esp += 4; c->ebx = POP32();"
                " c->edx = POP32(); c->ecx = POP32(); c->eax = POP32(); }")

    def i_pushfd(self, ins, ops):
        return "{ uint32_t t = EFLAGS(fop, fa, fb, fr, fcf) | (c->df ? 0x400u : 0u) | 0x202u; PUSH32(t); }"

    def i_popfd(self, ins, ops):
        self.static_fop = "F_EFL32"
        return "{ uint32_t t = POP32(); fop = F_EFL32; fr = t; c->df = (t >> 10) & 1; }"

    i_popf = i_popfd

    def i_lahf(self, ins, ops):
        return "SETHI8(c->eax, EFLAGS(fop, fa, fb, fr, fcf) | 2u);"

    def i_sahf(self, ins, ops):
        self.static_fop = "F_EFL32"
        return "{ fr = (EFLAGS(fop, fa, fb, fr, fcf) & ~0xFFu) | ((c->eax >> 8) & 0xD5u); fop = F_EFL32; }"

    def i_cdq(self, ins, ops):
        return "c->edx = (uint32_t)((int32_t)c->eax >> 31);"

    def i_cwde(self, ins, ops):
        return "c->eax = (uint32_t)(int32_t)(int16_t)c->eax;"

    def i_cbw(self, ins, ops):
        return "SET16(c->eax, (uint16_t)(int16_t)(int8_t)c->eax);"

    def i_cwd(self, ins, ops):
        return "SET16(c->edx, ((int16_t)c->eax < 0) ? 0xFFFFu : 0u);"

    def i_bswap(self, ins, ops):
        r = self.reg_read(ins.reg_name(ops[0].reg))
        return self.reg_write(ins.reg_name(ops[0].reg), f"BSWAP32({r})")

    def i_nop(self, ins, ops):
        return "/* nop */"

    def i_wait(self, ins, ops):
        return "/* fwait */"

    # Cache hints: no architectural effect, so nothing to emit.
    def i_prefetchnta(self, ins, ops):
        return "/* prefetchnta */"

    i_prefetcht0 = i_prefetcht1 = i_prefetcht2 = i_prefetch = i_prefetchw = i_prefetchnta

    def i_leave(self, ins, ops):
        return "{ c->esp = c->ebp; c->ebp = POP32(); }"

    def i_enter(self, ins, ops):
        if ops[1].imm != 0:
            raise Unsupported("enter nested")
        return f"{{ PUSH32(c->ebp); c->ebp = c->esp; c->esp -= {ops[0].imm}u; }}"

    def i_cld(self, ins, ops):
        return "c->df = 0;"

    def i_std(self, ins, ops):
        return "c->df = 1;"

    def i_clc(self, ins, ops):
        self.static_fop = "F_EFL32"
        return "{ fr = EFLAGS(fop, fa, fb, fr, fcf) & ~1u; fop = F_EFL32; }"

    def i_stc(self, ins, ops):
        self.static_fop = "F_EFL32"
        return "{ fr = EFLAGS(fop, fa, fb, fr, fcf) | 1u; fop = F_EFL32; }"

    def i_cmc(self, ins, ops):
        self.static_fop = "F_EFL32"
        return "{ fr = EFLAGS(fop, fa, fb, fr, fcf) ^ 1u; fop = F_EFL32; }"

    def i_rdtsc(self, ins, ops):
        return "{ uint64_t t = t3r_rdtsc(); c->eax = (uint32_t)t; c->edx = (uint32_t)(t >> 32); }"

    def i_cpuid(self, ins, ops):
        return "t3r_cpuid(c);"

    def i_xlatb(self, ins, ops):
        return "SETLO8(c->eax, R8(c->ebx + (uint8_t)c->eax));"

    # ---- arithmetic ----
    def _bin(self, ins, ops, op, expr, flagop, store=True, carry=False):
        size = ops[0].size
        a0, ra, wa = self.rmw(ins, ops[0])
        rb = self.read(ins, ops[1], size)
        t = UT[size]
        pre = ""
        if carry:
            pre = f"uint32_t cin = {self.cond('B')} ? 1u : 0u; "
        body = f"{{ {a0} {pre}{t} a = {ra}; {t} b = ({t}){rb}; {t} r = ({t})({expr}); "
        if store:
            body += wa("r") + " "
        if carry:
            body += f"fcf = cin; "
        body += self.setf(flagop, size, "a", "b", "r") + " }"
        return body

    def i_add(self, ins, ops):
        return self._bin(ins, ops, "+", "a + b", "ADD")

    def i_sub(self, ins, ops):
        return self._bin(ins, ops, "-", "a - b", "SUB")

    def i_cmp(self, ins, ops):
        return self._bin(ins, ops, "-", "a - b", "SUB", store=False)

    def i_and(self, ins, ops):
        return self._bin(ins, ops, "&", "a & b", "LOGIC")

    def i_or(self, ins, ops):
        return self._bin(ins, ops, "|", "a | b", "LOGIC")

    def i_xor(self, ins, ops):
        if ops[0].type == X.X86_OP_REG and ops[1].type == X.X86_OP_REG and ops[0].reg == ops[1].reg:
            size = ops[0].size
            return self.write(ins, ops[0], "0") + " " + self.setf("LOGIC", size, "0", "0", "0")
        return self._bin(ins, ops, "^", "a ^ b", "LOGIC")

    def i_test(self, ins, ops):
        return self._bin(ins, ops, "&", "a & b", "LOGIC", store=False)

    def i_adc(self, ins, ops):
        return self._bin(ins, ops, "+", "a + b + cin", "ADC", carry=True)

    def i_sbb(self, ins, ops):
        return self._bin(ins, ops, "-", "a - b - cin", "SBB", carry=True)

    def i_inc(self, ins, ops):
        size = ops[0].size
        a0, ra, wa = self.rmw(ins, ops[0])
        t = UT[size]
        cf = self.keep_cf()
        return f"{{ {a0} {cf} {t} a = {ra}; {t} r = ({t})(a + 1); {wa('r')} {self.setf('INC', size, 'a', '1', 'r')} }}"

    def i_dec(self, ins, ops):
        size = ops[0].size
        a0, ra, wa = self.rmw(ins, ops[0])
        t = UT[size]
        cf = self.keep_cf()
        return f"{{ {a0} {cf} {t} a = {ra}; {t} r = ({t})(a - 1); {wa('r')} {self.setf('DEC', size, 'a', '1', 'r')} }}"

    def i_neg(self, ins, ops):
        size = ops[0].size
        a0, ra, wa = self.rmw(ins, ops[0])
        t = UT[size]
        return f"{{ {a0} {t} b = {ra}; {t} r = ({t})(0 - b); {wa('r')} {self.setf('SUB', size, '0', 'b', 'r')} }}"

    def i_not(self, ins, ops):
        size = ops[0].size
        a0, ra, wa = self.rmw(ins, ops[0])
        return f"{{ {a0} {wa(f'({UT[size]})~{ra}')} }}"

    def _shift(self, ins, ops, kind):
        size = ops[0].size
        bits = size * 8
        a0, ra, wa = self.rmw(ins, ops[0])
        t = UT[size]
        cnt = "1" if len(ops) == 1 else f"({self.read(ins, ops[1], 1)} & 31)"
        if kind == "SHL":
            expr = f"({t})((uint32_t)a << n)"
        elif kind == "SHR":
            expr = f"({t})((uint32_t)a >> n)"
        else:
            expr = f"({t})((int32_t)({ST[size]})a >> n)"
        self.static_fop = None  # count may be zero at runtime
        return (f"{{ {a0} uint32_t n = {cnt}; if (n) {{ {t} a = {ra}; {t} r = {expr}; {wa('r')} "
                f"fop = F_{kind}{bits}; fa = a; fb = n; fr = r; }} }}")

    def i_shl(self, ins, ops):
        return self._shift(ins, ops, "SHL")

    i_sal = i_shl

    def i_shr(self, ins, ops):
        return self._shift(ins, ops, "SHR")

    def i_sar(self, ins, ops):
        return self._shift(ins, ops, "SAR")

    def _rot(self, ins, ops, kind):
        size = ops[0].size
        bits = size * 8
        a0, ra, wa = self.rmw(ins, ops[0])
        t = UT[size]
        cnt = "1" if len(ops) == 1 else f"({self.read(ins, ops[1], 1)} & 31)"
        self.static_fop = None
        return (f"{{ {a0} uint32_t n = {cnt}; if (n) {{ uint32_t ef = EFLAGS(fop, fa, fb, fr, fcf); "
                f"uint32_t v = {ra}; v = ROT_{kind}(v, n, {bits}, &ef); {wa(f'({t})v')} fop = F_EFL32; fr = ef; }} }}")

    def i_rol(self, ins, ops):
        return self._rot(ins, ops, "ROL")

    def i_ror(self, ins, ops):
        return self._rot(ins, ops, "ROR")

    def i_rcl(self, ins, ops):
        return self._rot(ins, ops, "RCL")

    def i_rcr(self, ins, ops):
        return self._rot(ins, ops, "RCR")

    def i_shld(self, ins, ops):
        a0, ra, wa = self.rmw(ins, ops[0])
        src = self.read(ins, ops[1])
        cnt = f"({self.read(ins, ops[2], 1)} & 31)"
        self.static_fop = None
        return (f"{{ {a0} uint32_t n = {cnt}; if (n) {{ uint32_t a = {ra}; uint32_t r = (a << n) | ({src} >> (32 - n)); "
                f"{wa('r')} fop = F_SHL32; fa = a; fb = n; fr = r; }} }}")

    def i_shrd(self, ins, ops):
        a0, ra, wa = self.rmw(ins, ops[0])
        src = self.read(ins, ops[1])
        cnt = f"({self.read(ins, ops[2], 1)} & 31)"
        self.static_fop = None
        return (f"{{ {a0} uint32_t n = {cnt}; if (n) {{ uint32_t a = {ra}; uint32_t r = (a >> n) | ({src} << (32 - n)); "
                f"{wa('r')} fop = F_SHR32; fa = a; fb = n; fr = r; }} }}")

    def _bt(self, ins, ops, op):
        size = ops[0].size
        upd = {"": "", "s": "v |= m;", "r": "v &= ~m;", "c": "v ^= m;"}[op]
        if ops[0].type == X.X86_OP_MEM and ops[1].type == X.X86_OP_REG:
            # The register is a signed bit offset that can reach outside the
            # operand: address the containing word/dword.
            bits = size * 8
            shift = {16: 4, 32: 5}[bits]
            off = self.read(ins, ops[1], size)
            store = f"W{bits}(a, ({UT[size]})v);" if op else ""
            self.static_fop = "F_EFL32"
            return (f"{{ int32_t o = (int32_t)({'(int16_t)' if bits == 16 else ''}{off}); "
                    f"uint32_t a = {self.addr(ins, ops[0])} + (uint32_t)((o >> {shift}) * {size}); "
                    f"uint32_t v = R{bits}(a); uint32_t m = 1u << (o & {bits - 1}); "
                    f"uint32_t ef = EFLAGS(fop, fa, fb, fr, fcf); ef = (ef & ~1u) | ((v & m) ? 1u : 0u); "
                    f"{upd} {store} fop = F_EFL32; fr = ef; }}")
        a0, ra, wa = self.rmw(ins, ops[0])
        n = f"({self.read(ins, ops[1], 4)} & {size * 8 - 1})"
        store = wa(f"({UT[size]})v") if op else ""
        self.static_fop = "F_EFL32"
        return (f"{{ {a0} uint32_t v = {ra}; uint32_t m = 1u << {n}; uint32_t ef = EFLAGS(fop, fa, fb, fr, fcf); "
                f"ef = (ef & ~1u) | ((v & m) ? 1u : 0u); {upd} {store} fop = F_EFL32; fr = ef; }}")

    def i_bt(self, ins, ops):
        return self._bt(ins, ops, "")

    def i_bts(self, ins, ops):
        return self._bt(ins, ops, "s")

    def i_btr(self, ins, ops):
        return self._bt(ins, ops, "r")

    def i_btc(self, ins, ops):
        return self._bt(ins, ops, "c")

    def i_mul(self, ins, ops):
        size = ops[0].size
        src = self.read(ins, ops[0])
        if size == 4:
            body = (f"uint64_t p = (uint64_t)c->eax * (uint32_t){src}; c->eax = (uint32_t)p; c->edx = (uint32_t)(p >> 32); "
                    "fop = F_MUL32; fb = c->edx != 0; fr = c->eax;")
        elif size == 2:
            body = (f"uint32_t p = (uint32_t)(uint16_t)c->eax * (uint16_t){src}; SET16(c->eax, p); SET16(c->edx, p >> 16); "
                    "fop = F_MUL32; fb = (p >> 16) != 0; fr = p;")
        else:
            body = (f"uint32_t p = (uint32_t)(uint8_t)c->eax * (uint8_t){src}; SET16(c->eax, p); "
                    "fop = F_MUL32; fb = (p >> 8) != 0; fr = p;")
        self.static_fop = "F_MUL32"
        return "{ " + body + " }"

    def i_imul(self, ins, ops):
        self.static_fop = "F_MUL32"
        if len(ops) == 1:
            size = ops[0].size
            src = self.read(ins, ops[0])
            if size == 4:
                return (f"{{ int64_t p = (int64_t)(int32_t)c->eax * (int32_t){src}; c->eax = (uint32_t)p; c->edx = (uint32_t)((uint64_t)p >> 32); "
                        "fop = F_MUL32; fb = p != (int64_t)(int32_t)p; fr = c->eax; }")
            if size == 2:
                return (f"{{ int32_t p = (int32_t)(int16_t)c->eax * (int16_t){src}; SET16(c->eax, (uint32_t)p); SET16(c->edx, (uint32_t)p >> 16); "
                        "fop = F_MUL32; fb = p != (int16_t)p; fr = (uint32_t)p; }")
            return (f"{{ int32_t p = (int32_t)(int8_t)c->eax * (int8_t){src}; SET16(c->eax, (uint32_t)p); "
                    "fop = F_MUL32; fb = p != (int8_t)p; fr = (uint32_t)p; }")
        size = ops[0].size
        if len(ops) == 2:
            a, b = self.read(ins, ops[0]), self.read(ins, ops[1], size)
        else:
            a, b = self.read(ins, ops[1]), self.read(ins, ops[2], size)
        t = ST[size]
        return (f"{{ int64_t p = (int64_t)({t}){a} * (int64_t)({t}){b}; "
                f"{self.write(ins, ops[0], f'({UT[size]})p')} fop = F_MUL32; fb = p != ({t})p; fr = (uint32_t)p; }}")

    def i_div(self, ins, ops):
        size = ops[0].size
        src = self.read(ins, ops[0])
        if size == 4:
            return (f"{{ uint32_t d = {src}; if (!d) T3R_DIVZERO(c, {hx(ins.address)}); uint64_t n = ((uint64_t)c->edx << 32) | c->eax; "
                    "c->eax = (uint32_t)(n / d); c->edx = (uint32_t)(n % d); }")
        if size == 2:
            return (f"{{ uint32_t d = {src}; if (!d) T3R_DIVZERO(c, {hx(ins.address)}); uint32_t n = ((c->edx & 0xFFFFu) << 16) | (c->eax & 0xFFFFu); "
                    "SET16(c->eax, n / d); SET16(c->edx, n % d); }")
        return (f"{{ uint32_t d = {src}; if (!d) T3R_DIVZERO(c, {hx(ins.address)}); uint32_t n = c->eax & 0xFFFFu; "
                "SETLO8(c->eax, n / d); SETHI8(c->eax, n % d); }")

    def i_idiv(self, ins, ops):
        size = ops[0].size
        src = self.read(ins, ops[0])
        if size == 4:
            return (f"{{ int32_t d = (int32_t){src}; if (!d) T3R_DIVZERO(c, {hx(ins.address)}); int64_t n = (int64_t)(((uint64_t)c->edx << 32) | c->eax); "
                    "c->eax = (uint32_t)(int32_t)(n / d); c->edx = (uint32_t)(int32_t)(n % d); }")
        if size == 2:
            return (f"{{ int32_t d = (int16_t){src}; if (!d) T3R_DIVZERO(c, {hx(ins.address)}); int32_t n = (int32_t)(((c->edx & 0xFFFFu) << 16) | (c->eax & 0xFFFFu)); "
                    "SET16(c->eax, (uint32_t)(n / d)); SET16(c->edx, (uint32_t)(n % d)); }")
        return (f"{{ int32_t d = (int8_t){src}; if (!d) T3R_DIVZERO(c, {hx(ins.address)}); int32_t n = (int16_t)c->eax; "
                "SETLO8(c->eax, (uint32_t)(n / d)); SETHI8(c->eax, (uint32_t)(n % d)); }")

    # ---- string ops ----
    def _string(self, ins, kind, size, rep):
        step = f"(c->df ? -{size} : {size})"
        if kind == "movs":
            one = f"W{size*8}(c->edi, R{size*8}(c->esi)); c->esi += {step}; c->edi += {step};"
        elif kind == "stos":
            one = f"W{size*8}(c->edi, ({UT[size]})c->eax); c->edi += {step};"
        elif kind == "lods":
            r = {1: "SETLO8(c->eax, R8(c->esi));", 2: "SET16(c->eax, R16(c->esi));", 4: "c->eax = R32(c->esi);"}[size]
            one = f"{r} c->esi += {step};"
        elif kind == "scas":
            t = UT[size]
            one = (f"{{ {t} a = ({t})c->eax; {t} b = R{size*8}(c->edi); c->edi += {step}; "
                   f"fop = F_SUB{size*8}; fa = a; fb = b; fr = ({t})(a - b); }}")
        elif kind == "cmps":
            t = UT[size]
            one = (f"{{ {t} a = R{size*8}(c->esi); {t} b = R{size*8}(c->edi); c->esi += {step}; c->edi += {step}; "
                   f"fop = F_SUB{size*8}; fa = a; fb = b; fr = ({t})(a - b); }}")
        if kind in ("scas", "cmps"):
            self.static_fop = None
        if not rep:
            return one
        if kind == "movs" and size == 4:
            return "t3r_rep_movsd(c);"
        if kind == "stos" and size == 4:
            return "t3r_rep_stosd(c);"
        if kind == "movs" and size == 1:
            return "t3r_rep_movsb(c);"
        if kind == "stos" and size == 1:
            return "t3r_rep_stosb(c);"
        if rep == "rep" or kind in ("movs", "stos", "lods"):
            return f"while (c->ecx) {{ {one} c->ecx--; }}"
        # repe/repne scas/cmps: stop when ZF no longer matches the prefix.
        zf = f"(({UT[size]})fr == 0)"
        stop = f"!{zf}" if rep == "repe" else zf
        self.static_fop = None
        return f"while (c->ecx) {{ {one} c->ecx--; if ({stop}) break; }}"

    def string_op(self, ins):
        m = ins.mnemonic
        rep = None
        for p in ("repne ", "repe ", "rep "):
            if m.startswith(p):
                rep, m = p.strip(), m[len(p):]
        if m[:4] in ("movs", "stos", "lods", "scas", "cmps") and len(m) == 5 and m[4] in "bwd":
            if ins.op_count(X.X86_OP_REG) and any(ins.reg_name(o.reg).startswith(("xmm", "mm")) for o in ins.operands if o.type == X.X86_OP_REG):
                return None
            return self._string(ins, m[:4], {"b": 1, "w": 2, "d": 4}[m[4]], rep)
        return None

    # ---- control ----
    def i_call(self, ins, ops):
        ret = hx(ins.address + ins.size)
        op = ops[0]
        if op.type == X.X86_OP_IMM:
            t = op.imm
            if t not in self.rc.funcs and t not in self.rc.overrides:
                return f"T3R_BADJUMP(c, {hx(t)});", False
            self.static_fop = None
            if self.rc.overrides.get(t) == "t3r_ovr_ftol2":
                # Inline: no call, so registers and the x87 stack stay in locals.
                # (The return address the call would leave below esp is not kept.)
                return ("{ int64_t r_ = t3r_ftrunc64(ST(0)); FPOP(); c->eax = (uint32_t)r_; "
                        "c->edx = (uint32_t)((uint64_t)r_ >> 32); }"), True
            return f"PUSH32({ret}); {self.call_target(t)}(c);", True
        tgt = self.read(ins, op, 4)
        self.static_fop = None
        return f"{{ uint32_t t = {tgt}; PUSH32({ret}); t3r_call(c, t); }}", True

    def i_jmp(self, ins, ops):
        op = ops[0]
        if op.type == X.X86_OP_IMM:
            return self.goto_or_tail(op.imm), False
        tbl = self.f.tables.get(ins.address)
        if tbl:
            _, targets = tbl
            cases = " ".join(f"case {hx(t)}: goto L{t:08X};" for t in targets
                             if t in self.f.insns and self.f.insns[t] is not None)
            return (f"{{ uint32_t t = R32({self.addr(ins, op)}); switch (t) {{ {cases} "
                    f"default: t3r_call(c, t); return; }} }}"), False
        tgt = self.read(ins, op, 4)
        return f"{{ uint32_t t = {tgt}; t3r_call(c, t); return; }}", False

    def i_ret(self, ins, ops):
        n = ops[0].imm if ops else 0
        return f"c->esp += {4 + n}u; return;", False

    def i_jecxz(self, ins, ops):
        return f"if (c->ecx == 0) {self.goto_or_tail(ops[0].imm)}", True

    def i_loop(self, ins, ops):
        return f"if (--c->ecx != 0) {self.goto_or_tail(ops[0].imm)}", True

    def i_loope(self, ins, ops):
        return f"if (--c->ecx != 0 && {self.cond('E')}) {self.goto_or_tail(ops[0].imm)}", True

    def i_loopne(self, ins, ops):
        return f"if (--c->ecx != 0 && !{self.cond('E')}) {self.goto_or_tail(ops[0].imm)}", True

    def i_int3(self, ins, ops):
        return f"T3R_TRAP(c, {hx(ins.address)});", False

    # ---- x87 ----
    def fmem_read(self, ins, op, integer=False):
        a = self.addr(ins, op)
        if integer:
            return {2: f"(double)(int16_t)R16({a})", 4: f"(double)(int32_t)R32({a})",
                    8: f"(double)(int64_t)R64({a})"}[op.size]
        return {4: f"(double)RF32({a})", 8: f"RF64({a})", 10: f"RF80({a})"}[op.size]

    def fsrc(self, ins, op):
        if op.type == X.X86_OP_REG:
            return f"ST({sti(ins.reg_name(op.reg))})"
        return self.fmem_read(ins, op)

    def i_fld(self, ins, ops):
        return f"{{ double v = {self.fsrc(ins, ops[0])}; FPUSH(v); }}"

    def i_fild(self, ins, ops):
        return f"{{ double v = {self.fmem_read(ins, ops[0], True)}; FPUSH(v); }}"

    def _fstore(self, ins, op, pop):
        if op.type == X.X86_OP_REG:
            s = f"ST({sti(ins.reg_name(op.reg))}) = ST(0);"
        else:
            a = self.addr(ins, op)
            s = {4: f"WF32({a}, (float)ST(0));", 8: f"WF64({a}, ST(0));", 10: f"WF80({a}, ST(0));"}[op.size]
        return s + (" FPOP();" if pop else "")

    def i_fst(self, ins, ops):
        return self._fstore(ins, ops[0], False)

    def i_fstp(self, ins, ops):
        return self._fstore(ins, ops[0], True)

    def _fist(self, ins, op, pop):
        a = self.addr(ins, op)
        w = {2: f"W16({a}, (uint16_t)t3r_fist16(c, ST(0)));", 4: f"W32({a}, (uint32_t)t3r_fist32(c, ST(0)));",
             8: f"W64({a}, (uint64_t)t3r_fist64(c, ST(0)));"}[op.size]
        return w + (" FPOP();" if pop else "")

    def i_fist(self, ins, ops):
        return self._fist(ins, ops[0], False)

    def i_fistp(self, ins, ops):
        return self._fist(ins, ops[0], True)

    def _farith(self, ins, ops, expr, pop=False, integer=False):
        if len(ops) == 0:  # e.g. faddp with no operands = st(1) op st(0), pop
            return f"{{ double a = ST(1), b = ST(0); ST(1) = {expr}; FPOP(); }}"
        if len(ops) == 1 and pop:
            # "faddp st(i)" (capstone drops the implicit st(0)):
            # st(i) = st(i) op st(0), then pop.
            d = sti(ins.reg_name(ops[0].reg))
            return f"{{ double a = ST({d}), b = ST(0); ST({d}) = {expr}; FPOP(); }}"
        if len(ops) == 1:
            src = self.fmem_read(ins, ops[0], integer) if ops[0].type == X.X86_OP_MEM else self.fsrc(ins, ops[0])
            return f"{{ double a = ST(0), b = {src}; ST(0) = {expr}; }}"
        d = sti(ins.reg_name(ops[0].reg))
        s = sti(ins.reg_name(ops[1].reg))
        return f"{{ double a = ST({d}), b = ST({s}); ST({d}) = {expr}; {'FPOP();' if pop else ''} }}"

    def i_fadd(self, ins, ops): return self._farith(ins, ops, "a + b")
    def i_faddp(self, ins, ops): return self._farith(ins, ops, "a + b", True)
    def i_fiadd(self, ins, ops): return self._farith(ins, ops, "a + b", integer=True)
    def i_fsub(self, ins, ops): return self._farith(ins, ops, "a - b")
    def i_fsubp(self, ins, ops): return self._farith(ins, ops, "a - b", True)
    def i_fisub(self, ins, ops): return self._farith(ins, ops, "a - b", integer=True)
    def i_fsubr(self, ins, ops): return self._farith(ins, ops, "b - a")
    def i_fsubrp(self, ins, ops): return self._farith(ins, ops, "b - a", True)
    def i_fisubr(self, ins, ops): return self._farith(ins, ops, "b - a", integer=True)
    def i_fmul(self, ins, ops): return self._farith(ins, ops, "a * b")
    def i_fmulp(self, ins, ops): return self._farith(ins, ops, "a * b", True)
    def i_fimul(self, ins, ops): return self._farith(ins, ops, "a * b", integer=True)
    def i_fdiv(self, ins, ops): return self._farith(ins, ops, "a / b")
    def i_fdivp(self, ins, ops): return self._farith(ins, ops, "a / b", True)
    def i_fidiv(self, ins, ops): return self._farith(ins, ops, "a / b", integer=True)
    def i_fdivr(self, ins, ops): return self._farith(ins, ops, "b / a")
    def i_fdivrp(self, ins, ops): return self._farith(ins, ops, "b / a", True)
    def i_fidivr(self, ins, ops): return self._farith(ins, ops, "b / a", integer=True)

    def _fcom(self, ins, ops, pops, integer=False):
        if not ops:
            src = "ST(1)"
        elif ops[0].type == X.X86_OP_MEM:
            src = self.fmem_read(ins, ops[0], integer)
        else:
            src = self.fsrc(ins, ops[0])
        return f"c->fsw = (c->fsw & ~0x4500u) | t3r_fcc(ST(0), {src});" + " FPOP();" * pops

    def i_fcom(self, ins, ops): return self._fcom(ins, ops, 0)
    def i_fcomp(self, ins, ops): return self._fcom(ins, ops, 1)
    def i_fcompp(self, ins, ops): return self._fcom(ins, ops, 2)
    def i_fucom(self, ins, ops): return self._fcom(ins, ops, 0)
    def i_fucomp(self, ins, ops): return self._fcom(ins, ops, 1)
    def i_fucompp(self, ins, ops): return self._fcom(ins, ops, 2)
    def i_ficom(self, ins, ops): return self._fcom(ins, ops, 0, True)
    def i_ficomp(self, ins, ops): return self._fcom(ins, ops, 1, True)
    def i_ftst(self, ins, ops): return "c->fsw = (c->fsw & ~0x4500u) | t3r_fcc(ST(0), 0.0);"

    def _fcomi(self, ins, ops, pop):
        s = sti(ins.reg_name(ops[1].reg)) if len(ops) > 1 else sti(ins.reg_name(ops[0].reg))
        self.static_fop = "F_EFL32"
        return (f"{{ double a = ST(0), b = ST({s}); uint32_t ef = EFLAGS(fop, fa, fb, fr, fcf) & ~0x8D5u; "
                f"if (a != a || b != b) ef |= 0x45u; else if (a < b) ef |= 1u; else if (a == b) ef |= 0x40u; "
                f"fop = F_EFL32; fr = ef; {'FPOP();' if pop else ''} }}")

    def i_fcomi(self, ins, ops): return self._fcomi(ins, ops, False)
    def i_fcompi(self, ins, ops): return self._fcomi(ins, ops, True)
    def i_fucomi(self, ins, ops): return self._fcomi(ins, ops, False)
    def i_fucompi(self, ins, ops): return self._fcomi(ins, ops, True)

    def i_fnstsw(self, ins, ops):
        return self.write(ins, ops[0], "FSW()", 2)

    def i_fnstcw(self, ins, ops):
        return self.write(ins, ops[0], "c->fcw", 2)

    def i_fldcw(self, ins, ops):
        return f"c->fcw = {self.read(ins, ops[0], 2)};"

    def i_fnclex(self, ins, ops):
        return "c->fsw &= 0x7F00u;"

    def i_fninit(self, ins, ops):
        return "t3r_fninit(c);"

    def i_fxch(self, ins, ops):
        # capstone lists the implicit st(0) first: "fxch st(i)" -> [st(0), st(i)]
        s = sti(ins.reg_name(ops[-1].reg)) if ops else "1"
        return f"{{ double t = ST(0); ST(0) = ST({s}); ST({s}) = t; }}"

    def i_ffree(self, ins, ops):
        return "/* ffree */"

    def i_fchs(self, ins, ops): return "ST(0) = -ST(0);"
    def i_fabs(self, ins, ops): return "ST(0) = fabs(ST(0));"
    def i_fsqrt(self, ins, ops): return "ST(0) = T3R_FSQRT(ST(0));"
    def i_fsin(self, ins, ops): return "ST(0) = sin(ST(0)); c->fsw &= ~0x400u;"
    def i_fcos(self, ins, ops): return "ST(0) = cos(ST(0)); c->fsw &= ~0x400u;"
    def i_fsincos(self, ins, ops): return "{ double v = ST(0); ST(0) = sin(v); FPUSH(cos(v)); c->fsw &= ~0x400u; }"
    def i_fptan(self, ins, ops): return "{ ST(0) = tan(ST(0)); FPUSH(1.0); c->fsw &= ~0x400u; }"
    def i_fpatan(self, ins, ops): return "{ ST(1) = atan2(ST(1), ST(0)); FPOP(); }"
    def i_fyl2x(self, ins, ops): return "{ ST(1) = ST(1) * log2(ST(0)); FPOP(); }"
    def i_fyl2xp1(self, ins, ops): return "{ ST(1) = ST(1) * log2(ST(0) + 1.0); FPOP(); }"
    def i_f2xm1(self, ins, ops): return "ST(0) = exp2(ST(0)) - 1.0;"
    def i_fscale(self, ins, ops): return "ST(0) = ldexp(ST(0), (int)trunc(ST(1)));"
    def i_frndint(self, ins, ops): return "ST(0) = t3r_fround(c, ST(0));"
    def i_fprem(self, ins, ops): return "{ ST(0) = fmod(ST(0), ST(1)); c->fsw &= ~0x400u; }"
    def i_fprem1(self, ins, ops): return "{ ST(0) = remainder(ST(0), ST(1)); c->fsw &= ~0x400u; }"
    def i_fxam(self, ins, ops): return "t3r_fxam(c);"
    def i_fld1(self, ins, ops): return "FPUSH(1.0);"
    def i_fldz(self, ins, ops): return "FPUSH(0.0);"
    def i_fldpi(self, ins, ops): return "FPUSH(3.141592653589793238);"
    def i_fldl2e(self, ins, ops): return "FPUSH(1.442695040888963407);"
    def i_fldl2t(self, ins, ops): return "FPUSH(3.321928094887362348);"
    def i_fldlg2(self, ins, ops): return "FPUSH(0.301029995663981195);"
    def i_fldln2(self, ins, ops): return "FPUSH(0.693147180559945309);"

    def i_fnstenv(self, ins, ops):
        return f"t3r_fnstenv(c, {self.addr(ins, ops[0])});"

    def i_fldenv(self, ins, ops):
        return f"t3r_fldenv(c, {self.addr(ins, ops[0])});"


class Unsupported(Exception):
    pass


# Hook the string-op handler into Lift.lift without listing every mnemonic.
_orig_lift = Lift.lift


def _lift_with_strings(self, ins):
    s = self.string_op(ins)
    if s is not None:
        return s, True
    return _orig_lift(self, ins)


Lift.lift = _lift_with_strings


# ---------------------------------------------------------------------------
# Driver
# ---------------------------------------------------------------------------

def load_config(path: Path | None) -> dict:
    if not path or not path.exists():
        return {}
    with path.open("rb") as fh:
        return tomllib.load(fh)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("exe")
    ap.add_argument("-o", "--out", default="build/gen")
    ap.add_argument("--config", default=str(Path(__file__).resolve().parents[2] / "config" / "recomp.toml"))
    ap.add_argument("--chunk-bytes", type=int, default=1_500_000, help="approximate size of each generated .c file")
    args = ap.parse_args(argv)

    img = Image(Path(args.exe).read_bytes())
    cfg = load_config(Path(args.config))
    expect = cfg.get("binary", {}).get("timestamp")
    if expect is not None and int(expect) != img.timestamp:
        sys.exit(f"T3Main.exe timestamp {img.timestamp:08X} does not match the config ({int(expect):08X})")

    rc = Recompiler(img, cfg)
    rc.patches = {int(p["address"]): p["code"] for p in cfg.get("patch", [])}
    # [render_calls]: Direct3D COM calls routed to the native renderer. Each
    # listed call instruction becomes t3r_rc_<method>(c) (src/render/flesh/calls.cpp), which takes
    # the object and arguments from the guest stack and pops them, as the
    # __stdcall callee would.
    for method, sites in cfg.get("render_calls", {}).items():
        for site in sites:
            site = int(site)
            if site in rc.patches:
                sys.exit(f"render_calls {method}: {site:08X} is already patched")
            rc.patches[site] = f"t3r_rc_{method}(c);"
    # A patch may jump anywhere in its function, also where no jump goes.
    rc.patch_labels = {int(m, 16) for code in rc.patches.values()
                       for m in re.findall(r"\bgoto L([0-9A-Fa-f]{8})\b", code)}
    rc.overrides = {int(o["address"]): o["function"] for o in cfg.get("override", [])}
    rc.traced = {int(a) for a in cfg.get("debug", {}).get("trace", [])}
    print("discovering functions ...", flush=True)
    rc.discover()
    print(f"  {rc.stats['functions']} functions, {rc.stats['instructions']} instructions, "
          f"{rc.stats['jump tables']} jump tables", flush=True)

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    header = ["/* Generated by tools/recomp/thiefreshadowed.py - do not edit. */", "#pragma once",
              '#include "runtime/recomp.h"', "#ifdef __cplusplus", 'extern "C" {', "#endif"]
    for s in sorted(rc.funcs):
        header.append(f"void f{s:08X}(Ctx* c);")
    for name in sorted(set(rc.overrides.values())):
        header.append(f"void {name}(Ctx* c);")
    header += ["#ifdef __cplusplus", "}", "#endif"]
    write_if_changed(out / "t3_funcs.h", "\n".join(header) + "\n")

    chunk, chunk_size, n_chunks = [], 0, 0
    files = []

    def flush():
        nonlocal chunk, chunk_size, n_chunks
        if not chunk:
            return
        name = f"t3_code_{n_chunks:03d}.c"
        write_if_changed(out / name, '/* Generated - do not edit. */\n#include "t3_funcs.h"\n\n' + "\n\n".join(chunk) + "\n")
        files.append(name)
        n_chunks += 1
        chunk, chunk_size = [], 0

    for i, s in enumerate(sorted(rc.funcs)):
        if s in rc.overrides:
            continue
        code = Lift(rc, rc.funcs[s]).emit()
        chunk.append(code)
        chunk_size += len(code)
        if chunk_size >= args.chunk_bytes:
            flush()
        if i % 2000 == 0:
            print(f"  lifted {i}/{len(rc.funcs)}", flush=True)
    flush()
    for old in out.glob("t3_code_*.c"):
        if old.name not in files:
            old.unlink()

    table = ['/* Generated - do not edit. */', '#include "t3_funcs.h"', "",
             "const T3RFunction t3r_functions[] = {"]
    for s in sorted(rc.funcs):
        table.append(f"  {{ 0x{s:08X}u, {rc.overrides.get(s, f'f{s:08X}')} }},")
    table += ["};", f"const unsigned t3r_function_count = {len(rc.funcs)}u;",
              f"const unsigned t3r_binary_timestamp = 0x{img.timestamp:08X}u;"]
    write_if_changed(out / "t3_func_table.c", "\n".join(table) + "\n")
    write_if_changed(out / "sources.txt", "\n".join(files + ["t3_func_table.c"]) + "\n")

    rep = [f"functions: {rc.stats['functions']}", f"instructions: {rc.stats['instructions']}",
           f"jump tables: {rc.stats['jump tables']}", f"patches: {len(rc.patches)}",
           f"overrides: {len(rc.overrides)}", "unimplemented (lifted as traps):"]
    rep += [f"  {m}: {n}" for m, n in rc.unimpl.most_common()]
    (out / "report.txt").write_text("\n".join(rep) + "\n")
    print("\n".join(rep[:8] + rep[8:30]))
    print(f"wrote {len(files)} code files to {out}")


if __name__ == "__main__":
    main()
