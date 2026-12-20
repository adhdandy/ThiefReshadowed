import sys,collections
sys.path.insert(0,'D:/Projects/ThiefReshadowed/tools/recomp')
import thiefreshadowed as T
from capstone import x86 as X
from pathlib import Path
img=T.Image(Path('E:/Games/steamapps/common/Thief Deadly Shadows/System/T3Main.exe').read_bytes())
cfg=T.load_config(Path('D:/Projects/ThiefReshadowed/config/recomp.toml'))
rc=T.Recompiler(img,cfg); rc.noreturn={int(a) for a in cfg.get("noreturn",[])}
DEV={0x94:'SetTransform',0xA0:'SetViewport',0xA4:'GetViewport',0xA8:'SetMaterial',0xC8:'RS',0xF4:'SetTexture',0xFC:'TSS',0x118:'DP',0x11C:'DIP',0x120:'DPUP',0x130:'SetVS',0x13C:'VSConst',0x14C:'SetStream',0x154:'SetIndices',0x160:'SetPS',0x16C:'PSConst',0x7C:'SetRT',0x90:'Clear',0x98:'GetTransform',0x88:'BeginScene',0x8C:'EndScene',0x3C:'Present',0x0C:'TestCoop'}
RSN={7:'ZENABLE',8:'FILLMODE',9:'SHADEMODE',14:'ZWRITE',15:'ALPHATEST',19:'SRCBLEND',20:'DESTBLEND',22:'CULL',23:'ZFUNC',24:'ALPHAREF',25:'ALPHAFUNC',26:'DITHER',27:'ALPHABLEND',28:'FOG',29:'SPECULAR',34:'FOGCOLOR',35:'FOGTABLEMODE',36:'FOGSTART',37:'FOGEND',47:'ZBIAS',48:'RANGEFOG',52:'STENCIL',53:'STENCILFAIL',54:'STENCILZFAIL',55:'STENCILPASS',56:'STENCILFUNC',57:'STENCILREF',58:'STENCILMASK',59:'STENCILWRITEMASK',60:'TFACTOR',128:'WRAP0',129:'WRAP1',130:'WRAP2',131:'WRAP3',137:'LIGHTING',139:'AMBIENT',141:'COLORVERTEX',168:'COLORWRITE',171:'BLENDOP'}
TSSN={1:'COLOROP',2:'COLORARG1',3:'COLORARG2',4:'ALPHAOP',5:'ALPHAARG1',6:'ALPHAARG2',11:'TCI',13:'ADDRU',14:'ADDRV',16:'MAG',17:'MIN',18:'MIP',19:'LODBIAS',21:'ANISO',24:'TTF'}
def summ(a):
    f=rc.decode(a)
    insns=[f.insns[v] for v in sorted(f.insns) if f.insns[v] is not None]
    ret=[i.op_str for i in insns if i.mnemonic=='ret']
    usesecx=False; wrote=set()
    for i in insns[:12]:
        if 'ecx' in i.op_str.split(',')[-1] and i.mnemonic in('mov','push','lea','cmp','test'): usesecx=True; break
        if i.op_str.startswith('ecx'): break
    pushes=[]; d3d=[]; calls=[]; glb=set()
    for i in insns:
        m=i.mnemonic
        for op in i.operands:
            if op.type==X.X86_OP_MEM and op.mem.base==0 and op.mem.index==0 and 0x10ee0000<=(op.mem.disp&0xffffffff)<0x11100000: glb.add(op.mem.disp&0xffffffff)
        if m=='push':
            op=i.operands[0]; pushes.append(op.imm&0xffffffff if op.type==X.X86_OP_IMM else None)
        elif m=='call':
            op=i.operands[0]
            if op.type==X.X86_OP_MEM and op.mem.base!=0 and op.mem.disp in DEV:
                n=DEV[op.mem.disp]; args=list(reversed(pushes))[1:4]  # skip device ptr
                if n=='RS' and args and args[0] is not None: n+=f'({RSN.get(args[0],args[0])}' + (f'={args[1]:X})' if len(args)>1 and args[1] is not None else ')')
                elif n=='TSS' and len(args)>1 and args[1] is not None: n+=f'({args[0] if args[0] is not None else "s"}.{TSSN.get(args[1],args[1])}' + (f'={args[2]:X})' if len(args)>2 and args[2] is not None else ')')
                elif n=='SetTransform' and args and args[0] is not None: n+=f'({args[0]})'
                d3d.append(n)
            elif op.type==X.X86_OP_IMM: calls.append(f'{op.imm:08X}')
            pushes=[]
        elif m.startswith('j') or m=='ret': pushes=[]
    return dict(n=len(insns),ret=ret,ecx=usesecx,d3d=d3d,calls=calls,glb=sorted(glb))
if __name__=='__main__':
    for a in sys.argv[1:]:
        s=summ(int(a,16))
        print(f"{a} n={s['n']} ret={','.join(sorted(set(s['ret'])))or'-'} this={'ecx' if s['ecx'] else '?'} d3d=[{', '.join(s['d3d'][:14])}{' ...' if len(s['d3d'])>14 else ''}] calls={' '.join(s['calls'][:8])} glb={' '.join(hex(g) for g in s['glb'][:6])}")
