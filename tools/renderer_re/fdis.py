# Disassemble a whole function (recursive descent via the recompiler), ordered by address.
import sys
sys.path.insert(0,'D:/Projects/ThiefReshadowed/tools/recomp')
import thiefreshadowed as T
from pathlib import Path
img=T.Image(Path('E:/Games/steamapps/common/Thief Deadly Shadows/System/T3Main.exe').read_bytes())
cfg=T.load_config(Path('D:/Projects/ThiefReshadowed/config/recomp.toml'))
rc=T.Recompiler(img,cfg); rc.noreturn={int(a) for a in cfg.get("noreturn",[])}
only_calls='-c' in sys.argv
for a in [x for x in sys.argv[1:] if not x.startswith('-')]:
    f=rc.decode(int(a,16))
    print(f'=== {int(a,16):08X} ({len(f.insns)} insns)')
    for va in sorted(f.insns):
        i=f.insns[va]
        if i is None: continue
        if only_calls and not (i.mnemonic in ('call','ret') or i.mnemonic.startswith('j') and i.mnemonic!='jmp' and False): continue
        lead='>' if va in f.leaders else ' '
        print(f'{lead}{va:08X} {i.mnemonic} {i.op_str}')
