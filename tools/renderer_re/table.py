import collections
from fn import owner,F
from summ import summ
NAMES={
0x10c83450:'D3DDrv frame begin (UD3DRenderDevice::Lock): TestCooperativeLevel, BeginScene, viewport',
0x10c83760:'D3DDrv frame end: EndScene, Present',
0x10c90f50:'D3DDrv state reset at frame start',0x10c910d0:'D3DDrv: transforms, releases',
0x109fcf10:'view render (per viewport): camera, calls scene entry 0x10917F80',
0x109f4630:'viewport query (GetViewport)',
0x10917c90:'set viewport (renderer)',0x10919240:'set viewport (camera)',
0x1091e8c0:'camera: set transform',0x1091e940:'camera: set transform',0x1091ea50:'camera: set view/proj',0x1091eb80:'camera: set view/proj',
0x1091ef90:'bind texture (fixed slot)',0x109241e0:'bind texture (stage, tex)',
0x109243f0:'set back buffer as target',0x109246b0:'set scene render target (bloom source)',
0x10924e80:'preset: overlay/UI states',0x10925290:'begin scene view: viewport + Clear',0x10925520:'preset: full-screen copy (post)',
0x10926f20:'Scene::Render(options): runs renderer vtable phases',
0x1092db20:'post-process: bloom/blur chain (7 RT switches, 8 quads)',
0x1092f850:'batch-list setup (per material group)',0x1092fde0:'light pass geometry (after shadows)',
0x10930300:'phase +8: main pass list (transforms, then up to 8 passes from options+0x18)',
0x109311e0:'phase +C: translucent / particles',0x10931c10:'phase +14: debug / wireframe overlay',0x10932030:'phase +10: overlay (first-person/HUD 3D)',
0x10933230:'VB pool: release',0x10934a20:'VB pool: unlock',0x10934b10:'VB pool: lock',0x10934bd0:'VB pool: acquire buffer',
0x10935150:'material: setup variant A',0x10935930:'material: alpha/constant setup',0x10935d10:'material: additive variant',0x10935d70:'material: setup variant B',0x10936020:'material: setup variant C',
0x10936890:'RenderState::Clear(flags,color,z,stencil)',0x10936a40:'RenderState: viewport',0x10936a60:'RenderState: bind VS+PS pair',
0x10936ac0:'RenderState::SetStream(vb, stride) cached',0x10936b20:'RenderState::SetIndices(ib, base) cached',0x10936b70:'RenderState::SetTextureFactor cached',
0x10936bf0:'RenderState: texture stage, sampler set A',0x10936cf0:'RenderState: texture stage, sampler set B',0x10936eb0:'RenderState: sampler filter/address',0x10937010:'RenderState: texture stage, sampler set C (LOD bias)',
0x10937140:'RenderState::SetVSConst cached',0x109371d0:'RenderState::SetVSConst (no cache)',0x10937280:'RenderState::SetPSConst cached',0x10937310:'RenderState::SetPSConst (alt)',
0x109373d0:'RenderState::SetVertexShader cached (this+0x6B0)',0x10937400:'RenderState::SetPixelShader cached',0x10937430:'RenderState: world matrix + VS consts',
0x109377d0:'RenderState::BeginView(camera): transforms + default states',0x10937c70:'RenderState::BeginView variant (debug)',
0x10938230:'preset: opaque, no blend',0x10938330:'preset: additive, alpha test',0x10938430:'preset: z-equal, no write (ambient-after-z)',0x10938520:'preset: stencil/defaults reset',0x10938690:'preset: z-equal, specular',
0x109387c0:'preset: opaque, vertex colour',0x109388c0:'preset: dest-alpha blend',0x109389b0:'preset: no z write',0x10938a50:'preset: alpha blend',0x10938b30:'preset: 2D (no z), SetMaterial',0x10938da0:'preset: VS const',
0x109402c0:'texture bind: 3 stages (light projection)',0x10940880:'texture bind: select-arg1 stage',
0x10941310:'dynamic IB create',0x109413a0:'dynamic VB create',0x10941480:'UI/HUD batch draw',0x109415f0:'dynamic buffers release',0x109416f0:'dynamic buffers fill',
0x109428a0:'TriangleGroup (BSP) ::Draw(batch, passType)',0x10942a30:'TriangleGroup::DrawShadowVolume (z-fail, two cull passes)',
0x10949c40:'mesh: world matrix + VS consts',0x1094d020:'light pass: stencil shadow setup per light',0x1094d740:'overlay quad (DrawPrimitiveUP)',
0x1094eaf0:'BlendMesh (character) ::Draw(batch, passType)',0x1094ec90:'BlendMesh::DrawShadowVolume',
0x10954b20:'static mesh ::Draw(batch, passType, context)',0x10955b20:'sampler address/filter from material',0x10955c80:'texture stage from material channel',0x10955db0:'texture stages from material (multi)',
0x109568f0:'material: TFACTOR + channel textures',0x109569f0:'Material::SetupPass (blend, VS/PS, constants)',
0x10919190:'object transform: SetTransform(WORLD) + VS matrix constants (hottest)',
0x109b03a0:'particles: fill dynamic index buffer',0x10dca8b0:'static mesh ::DrawShadowVolume (z-fail)',
}
c=collections.defaultdict(collections.Counter)
for l in open('frame.txt'):
    p=l.split(); site=int(p[0],16)
    if not site: continue
    c[owner(site)][p[1].split('.')[1]]+=1
rows=[]
for o,cc in sorted(c.items()):
    s=summ(o)
    rb=sorted(set(s['ret']))
    args='this' if s['ecx'] else ''
    rb=[int(x,16) if x.startswith('0x') else int(x) for x in rb if x]
    nargs=f"{max(rb)//4} args" if rb else '0 args / cdecl'
    rows.append(f"| `{o:08X}` | {s['n']} | {('ecx, ' if s['ecx'] else '')+nargs} | {NAMES.get(o,'(unnamed)')} | {', '.join(f'{k} {v}' for k,v in cc.most_common(4))} |")
print('\n'.join(rows))
print(len(rows), sum(1 for o in c if o not in NAMES),'unnamed')
