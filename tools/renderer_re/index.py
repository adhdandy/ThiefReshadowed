import sys, pickle, collections
sys.path.insert(0, 'D:/Projects/ThiefReshadowed/tools/recomp')
import thiefreshadowed as T
from capstone import x86 as X
from pathlib import Path
img = T.Image(Path('E:/Games/steamapps/common/Thief Deadly Shadows/System/T3Main.exe').read_bytes())
cfg = T.load_config(Path('D:/Projects/ThiefReshadowed/config/recomp.toml'))
rc = T.Recompiler(img, cfg); rc.discover()
out = {}
for s, f in rc.funcs.items():
    vas = [v for v, i in f.insns.items() if i is not None]
    refs = set(); icalls = []
    for v in vas:
        ins = f.insns[v]
        for op in ins.operands:
            if op.type == X.X86_OP_IMM: refs.add(op.imm & 0xFFFFFFFF)
            elif op.type == X.X86_OP_MEM:
                d = op.mem.disp & 0xFFFFFFFF
                if op.mem.base == 0 and op.mem.index == 0: refs.add(d)
                if ins.mnemonic == 'call' and op.mem.base != 0: icalls.append((v, op.mem.disp))
    out[s] = dict(lo=min(vas) if vas else s, hi=max(vas) if vas else s, n=len(vas), calls=set(f.calls)|set(f.tail_calls), refs=refs, icalls=icalls)
pickle.dump(dict(funcs=out, sections=img.sections), open('index.pkl', 'wb'))
print(len(out))
