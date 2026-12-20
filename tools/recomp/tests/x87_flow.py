"""Differential test for the x87 cache across labels.

Generates random guest functions with control flow (a counted loop, a
two-armed branch inside it, values pushed before the loop and carried
through it, calls to a helper that uses the stack) built from x87 and integer
instructions, and lifts each twice:

  * with the x87 cache, which keeps the stack in locals across labels, and
  * without it (T3R_NO_X87_CACHE): every operation on Ctx::st.

The C program runs both from the same state and compares ftop, the live
stack and the memory the function stored to. Built and run by CTest (target
t3r_x87_flow).

Usage: x87_flow.py <out.c>
"""
from __future__ import annotations

import collections
import os
import random
import sys
import types
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import thiefreshadowed  # noqa: E402

CASES = 1500
HELPER = 0x0FF00000
INITIAL = 3  # values on the stack at entry (Ctx::st[5..7])


class Asm:
    def __init__(self, base):
        self.base, self.b, self.fix, self.labels = base, bytearray(), [], {}

    def emit(self, *bs):
        self.b += bytes(bs)

    def label(self, name):
        self.labels[name] = len(self.b)

    def jump(self, op, name):
        """jz/jnz (0x74/0x75) or jmp (0xEB), emitted with a 32-bit offset."""
        self.emit(*({0xEB: (0xE9,)}.get(op) or (0x0F, op + 0x10)), 0, 0, 0, 0)
        self.fix.append((len(self.b) - 4, name))

    def call(self, target):
        at = self.base + len(self.b)
        self.emit(0xE8, *((target - (at + 5)) & 0xFFFFFFFF).to_bytes(4, "little"))

    def done(self):
        for pos, name in self.fix:
            rel = self.labels[name] - (pos + 4)
            self.b[pos:pos + 4] = (rel & 0xFFFFFFFF).to_bytes(4, "little")
        return bytes(self.b)


def segment(a, rng, depth, delta, out):
    """Random x87 operations from `depth` values, ending `delta` deeper (the
    stack stays between 1 and 7 deep). Returns the new depth."""
    goal = depth + delta
    for _ in range(rng.randint(1, 7)):
        k = rng.randrange(10)
        i = rng.randrange(depth)
        if k == 0 and depth < 7:
            a.emit(0xD9, 0x46, 4 * rng.randrange(16)); depth += 1        # fld [esi+x]
        elif k == 1 and depth < 7:
            a.emit(0xD9, 0xC0 + i); depth += 1                           # fld st(i)
        elif k == 2:
            a.emit(0xD8, rng.choice((0xC0, 0xC8, 0xE0)) + i)             # fadd/fmul/fsub st0, st(i)
        elif k == 3:
            a.emit(0xDC, 0xC0 + i)                                       # fadd st(i), st0
        elif k == 4 and depth > 1 and i > 0:
            a.emit(0xDE, rng.choice((0xC0, 0xC8)) + i); depth -= 1       # faddp/fmulp st(i)
        elif k == 5:
            a.emit(0xD9, 0xC8 + i)                                       # fxch st(i)
        elif k == 6:
            a.emit(0xD9, 0x57, out()); depth += 0                        # fst [edi+x]
        elif k == 7 and depth > 1:
            a.emit(0xD9, 0x5F, out()); depth -= 1                        # fstp [edi+x]
        elif k == 8:
            a.emit(0xD8, 0x46, 4 * rng.randrange(16))                    # fadd [esi+x]
        else:
            a.emit(0xD9, rng.choice((0xE0, 0xE1)))                       # fchs / fabs
    while depth < goal:
        a.emit(0xD9, 0x46, 4 * rng.randrange(16)); depth += 1
    while depth > goal:
        a.emit(0xD9, 0x5F, out()); depth -= 1
    return depth


def make_wrap_case(rng, base):
    """The D3DX matrix code's idiom: each pass pushes four values, uses them
    and frees them with ffree (no pop), so the stack top walks round the
    eight registers."""
    a = Asm(base)
    slots = iter(range(0, 0x78, 4))
    out = lambda: next(slots, 0x78)  # noqa: E731
    for _ in range(INITIAL):
        a.emit(0xD9, 0x5F, out())                                         # fstp [edi+x]: start empty
    a.emit(0xB9, rng.randint(2, 5), 0, 0, 0)                              # mov ecx, n
    a.label("outer")
    a.emit(0xD9, 0x04, 0x8E)                                              # fld [esi+ecx*4] (differs per pass)
    for _ in range(3):
        a.emit(0xD9, 0x46, 4 * rng.randrange(16))                         # fld [esi+x]
    if rng.random() < 0.6:
        # As in D3DX's matrix multiply: an inner loop working on the four.
        a.emit(0xB8, rng.randint(1, 3), 0, 0, 0)                          # mov eax, n
        a.label("inner")
        for _ in range(4):
            a.emit(0xD9, 0xC3)                                            # fld st(3)
            a.emit(0xD8, 0x4E, 4 * rng.randrange(16))                     # fmul [esi+x]
        for _ in range(3):
            a.emit(0xDE, 0xC1)                                            # faddp st(1)
        a.emit(0xD9, 0x5F, out())                                         # fstp [edi+x]
        a.emit(0x48)                                                      # dec eax
        a.jump(0x75, "inner")                                             # jnz inner
    for _ in range(rng.randint(1, 4)):
        k = rng.randrange(3)
        i = rng.randrange(4)
        if k == 0:
            a.emit(0xD8, rng.choice((0xC0, 0xC8)) + i)                    # fadd/fmul st0, st(i)
        elif k == 1:
            a.emit(0xD9, 0xC8 + i)                                        # fxch st(i)
        else:
            a.emit(0xD9, 0x57, out())                                     # fst [edi+x]
    for i in range(4):
        a.emit(0xDD, 0xC0 + i)                                            # ffree st(i)
    a.emit(0x49)                                                          # dec ecx
    a.jump(0x75, "outer")                                                 # jnz outer
    a.emit(0xC3)
    return a.done()


WRAP = set()  # cases from make_wrap_case: only the four registers it leaves are defined


def make_case(rng, base):
    if rng.random() < 0.2:
        WRAP.add(base)
        return make_wrap_case(rng, base)
    a = Asm(base)
    slots = iter(range(0, 0x78, 4))  # 8-bit displacements are signed
    out = lambda: next(slots, 0x78)  # noqa: E731
    depth = INITIAL
    a.emit(0xB9, rng.randint(1, 4), 0, 0, 0)                              # mov ecx, n
    depth = segment(a, rng, depth, rng.randint(-1, 2), out)               # carried into the loop
    a.label("loop")
    depth = segment(a, rng, depth, 0, out)
    if depth >= 2 and rng.random() < 0.5:
        # The compiler's float compare: fcom st(1); fnstsw ax; test ah, 41h; jnz/jz.
        a.emit(0xD8, 0xD1)
        a.emit(0xDF, 0xE0)
        a.emit(0xF6, 0xC4, 0x41)
        a.jump(rng.choice((0x74, 0x75)), "skip")
    else:
        a.emit(0xF6, 0xC1, 0x01)                                          # test cl, 1
        a.jump(0x74, "skip")                                              # jz skip
    arm = rng.randint(0, 1)
    d1 = segment(a, rng, depth, arm, out)
    if depth >= 2 and rng.random() < 0.4:
        a.call(HELPER)                                                    # uses st0, st1
    a.jump(0xEB, "join")
    a.label("skip")
    d2 = segment(a, rng, depth, arm, out)
    assert d1 == d2
    a.label("join")
    depth = segment(a, rng, d1, -arm, out)
    if rng.random() < 0.5:
        a.emit(0xF6, 0xC1, 0x02)                                          # test cl, 2
        a.jump(0x75, "exit")                                              # jnz exit (leaves the loop)
        depth = segment(a, rng, depth, 0, out)
    a.emit(0x49)                                                          # dec ecx
    a.jump(0x75, "loop")                                                  # jnz loop
    a.label("exit")
    depth = segment(a, rng, depth, rng.randint(1, 7) - depth, out)
    a.emit(0xC3)
    return a.done()


def func(code, start):
    f = thiefreshadowed.Func(start)
    f.leaders.add(start)
    va = start
    for ins in thiefreshadowed.MD.disasm(code, start):
        f.insns[ins.address] = ins
        if ins.mnemonic.startswith("j"):
            f.leaders.add(ins.operands[0].imm)
            f.leaders.add(ins.address + ins.size)
        va = ins.address + ins.size
    assert va == start + len(code)
    return f


def lift(rc, f, cached):
    old = os.environ.pop("T3R_NO_X87_CACHE", None)
    if not cached:
        os.environ["T3R_NO_X87_CACHE"] = "1"
    try:
        return thiefreshadowed.Lift(rc, f).emit()
    finally:
        os.environ.pop("T3R_NO_X87_CACHE", None)
        if old is not None:
            os.environ["T3R_NO_X87_CACHE"] = old


def main(argv):
    out = Path(argv[1])
    rng = random.Random(8787)
    # fld st(0); fmul st(0), st(2); fstp [edi+0x7C]; ret
    helper = bytes((0xD9, 0xC0, 0xD8, 0xCA, 0xD9, 0x5F, 0x7C, 0xC3))
    codes = [(0x10000000 + 0x1000 * k, None) for k in range(CASES)]
    codes = [(base, make_case(rng, base)) for base, _ in codes]
    funcs = {HELPER: func(helper, HELPER)}
    funcs.update({base: func(code, base) for base, code in codes})
    rc = types.SimpleNamespace(funcs=funcs, overrides={}, patch_labels=set(), traced=set(), patches={},
                               unimpl=collections.Counter(), stats=collections.Counter())
    lines = [
        "/* Generated by tools/recomp/tests/x87_flow.py - do not edit. */",
        "#include <math.h>", "#include <stdio.h>", "#include <string.h>",
        '#include "runtime/recomp.h"',
        lift(rc, funcs[HELPER], True),
    ]
    for base, _ in codes:
        lines.append(lift(rc, funcs[base], True))
        lines.append(lift(rc, funcs[base], False).replace(f"void f{base:08X}(", f"void u{base:08X}(", 1))
    lines += [
        "typedef void (*Fn)(Ctx*);",
        "static float g_in[16];",
        "static float g_out[2][64];",
        "static void Run(Fn fn, Ctx* c, int k) {",
        "  memset(c, 0, sizeof *c); c->fcw = 0x37F;",
        "  c->ftop = 5; c->st[5] = 1.5; c->st[6] = -0.75; c->st[7] = 2.25;",
        "  static uint32_t stack[2][64];",
        "  c->esp = (uint32_t)(uintptr_t)&stack[k][60];",
        "  c->esi = (uint32_t)(uintptr_t)g_in; c->edi = (uint32_t)(uintptr_t)g_out[k];",
        "  memset(g_out[k], 0, sizeof g_out[k]);",
        "  fn(c);",
        "  c->esp -= (uint32_t)(uintptr_t)&stack[k][60];  /* relative to the start */",
        "}",
        "static int Same(double a, double b) { return a == b || (a != a && b != b); }",
        "int main(void) {",
        "  int fail = 0, run = 0;",
        "  for (int i = 0; i < 16; ++i) g_in[i] = (float)(0.25 * (i % 7) - 0.6 + 0.01 * i);",
        "  static const struct { Fn cached, plain; unsigned live; } kCases[] = {",
        *[f"    {{ f{base:08X}, u{base:08X}, {4 if base in WRAP else 0}u }}," for base, _ in codes],
        "  };",
        "  for (int i = 0; i < (int)(sizeof kCases / sizeof kCases[0]); ++i) {",
        "    Ctx a, b;",
        "    Run(kCases[i].cached, &a, 0); Run(kCases[i].plain, &b, 1);",
        "    int bad = a.ftop != b.ftop || a.esp != b.esp || a.ecx != b.ecx ||"
        " memcmp(g_out[0], g_out[1], sizeof g_out[0]) != 0;",
        "    if (kCases[i].live)",
        "      for (unsigned q = 0; !bad && q < kCases[i].live; ++q)"
        " bad = !Same(a.st[(a.ftop + q) & 7], b.st[(b.ftop + q) & 7]);",
        "    else",
        "      for (unsigned q = a.ftop; !bad && q < 8; ++q) bad = !Same(a.st[q], b.st[q]);",
        "    ++run;",
        "    if (bad) {",
        "      ++fail;",
        '      printf("MISMATCH case %d: ftop %u/%u\\n", i, a.ftop, b.ftop);',
        "      for (unsigned q = 0; q < 8; ++q) printf(\"  st[%u] %g / %g\\n\", q, a.st[q], b.st[q]);",
        "      for (int q = 0; q < 64; ++q) if (g_out[0][q] != g_out[1][q] && !(g_out[0][q] != g_out[0][q]))"
        ' printf("  out[%d] %g / %g\\n", q, g_out[0][q], g_out[1][q]);',
        "    }",
        "  }",
        '  printf("x87 flow test: %d functions, %d mismatches\\n", run, fail);',
        "  return fail ? 1 : 0;",
        "}",
    ]
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main(sys.argv)
