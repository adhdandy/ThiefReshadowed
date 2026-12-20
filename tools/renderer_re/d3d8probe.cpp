#include <unordered_map>
// Scratch measurement proxy (not part of the repo): placed as vulkan\d3d8.dll in a
// scratch copy of dist, loads the real DXVK d3d8 as d3d8_dxvk.dll, patches every
// vtable slot of the D3D8 objects it hands out with a counting/timing thunk, and
// writes per-window statistics to d3d8probe.log next to it.
#include <windows.h>
#include <intrin.h>
#include <cstdio>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

enum Kind { K_D3D, K_DEV, K_TEX, K_CUBE, K_VOL, K_VB, K_IB, K_SURF, K_SWAP, K_VOLUME, K_COUNT };
static const char* kKindName[K_COUNT] = {"IDirect3D8", "Device8", "Texture8", "CubeTexture8", "VolumeTexture8",
                                         "VertexBuffer8", "IndexBuffer8", "Surface8", "SwapChain8", "Volume8"};
static const int kKindSlots[K_COUNT] = {16, 97, 19, 19, 19, 14, 14, 11, 5, 11};

static const char* kDevNames[97] = {
    "QueryInterface", "AddRef", "Release", "TestCooperativeLevel", "GetAvailableTextureMem",
    "ResourceManagerDiscardBytes", "GetDirect3D", "GetDeviceCaps", "GetDisplayMode", "GetCreationParameters",
    "SetCursorProperties", "SetCursorPosition", "ShowCursor", "CreateAdditionalSwapChain", "Reset", "Present",
    "GetBackBuffer", "GetRasterStatus", "SetGammaRamp", "GetGammaRamp", "CreateTexture", "CreateVolumeTexture",
    "CreateCubeTexture", "CreateVertexBuffer", "CreateIndexBuffer", "CreateRenderTarget",
    "CreateDepthStencilSurface", "CreateImageSurface", "CopyRects", "UpdateTexture", "GetFrontBuffer",
    "SetRenderTarget", "GetRenderTarget", "GetDepthStencilSurface", "BeginScene", "EndScene", "Clear",
    "SetTransform", "GetTransform", "MultiplyTransform", "SetViewport", "GetViewport", "SetMaterial",
    "GetMaterial", "SetLight", "GetLight", "LightEnable", "GetLightEnable", "SetClipPlane", "GetClipPlane",
    "SetRenderState", "GetRenderState", "BeginStateBlock", "EndStateBlock", "ApplyStateBlock",
    "CaptureStateBlock", "DeleteStateBlock", "CreateStateBlock", "SetClipStatus", "GetClipStatus", "GetTexture",
    "SetTexture", "GetTextureStageState", "SetTextureStageState", "ValidateDevice", "GetInfo",
    "SetPaletteEntries", "GetPaletteEntries", "SetCurrentTexturePalette", "GetCurrentTexturePalette",
    "DrawPrimitive", "DrawIndexedPrimitive", "DrawPrimitiveUP", "DrawIndexedPrimitiveUP", "ProcessVertices",
    "CreateVertexShader", "SetVertexShader", "GetVertexShader", "DeleteVertexShader", "SetVertexShaderConstant",
    "GetVertexShaderConstant", "GetVertexShaderDeclaration", "GetVertexShaderFunction", "SetStreamSource",
    "GetStreamSource", "SetIndices", "GetIndices", "CreatePixelShader", "SetPixelShader", "GetPixelShader",
    "DeletePixelShader", "SetPixelShaderConstant", "GetPixelShaderConstant", "GetPixelShaderFunction",
    "DrawRectPatch", "DrawTriPatch", "DeletePatch"};
static const char* kD3DNames[16] = {"QueryInterface", "AddRef", "Release", "RegisterSoftwareDevice",
                                    "GetAdapterCount", "GetAdapterIdentifier", "GetAdapterModeCount",
                                    "EnumAdapterModes", "GetAdapterDisplayMode", "CheckDeviceType",
                                    "CheckDeviceFormat", "CheckDeviceMultiSampleType", "CheckDepthStencilMatch",
                                    "GetDeviceCaps", "GetAdapterMonitor", "CreateDevice"};
static const char* kResNames[11] = {"QueryInterface", "AddRef", "Release", "GetDevice", "SetPrivateData",
                                    "GetPrivateData", "FreePrivateData", "SetPriority", "GetPriority", "PreLoad",
                                    "GetType"};
static const char* kTexNames[19] = {"", "", "", "", "", "", "", "", "", "", "", "SetLOD", "GetLOD", "GetLevelCount",
                                    "GetLevelDesc", "GetSurfaceLevel", "LockRect", "UnlockRect", "AddDirtyRect"};
static const char* kBufNames[14] = {"", "", "", "", "", "", "", "", "", "", "", "Lock", "Unlock", "GetDesc"};
static const char* kSurfNames[11] = {"QueryInterface", "AddRef", "Release", "GetDevice", "SetPrivateData",
                                     "GetPrivateData", "FreePrivateData", "GetContainer", "GetDesc", "LockRect",
                                     "UnlockRect"};
static const char* kSwapNames[5] = {"QueryInterface", "AddRef", "Release", "Present", "GetBackBuffer"};

static std::string SlotName(int k, int s) {
  const char* n = "";
  switch (k) {
    case K_D3D: n = kD3DNames[s]; break;
    case K_DEV: n = kDevNames[s]; break;
    case K_TEX: case K_CUBE: case K_VOL: n = s < 11 ? kResNames[s] : kTexNames[s]; break;
    case K_VB: case K_IB: n = s < 11 ? kResNames[s] : kBufNames[s]; break;
    case K_SURF: case K_VOLUME: n = kSurfNames[s]; break;
    case K_SWAP: n = kSwapNames[s]; break;
  }
  if (k == K_CUBE && s == 15) n = "GetCubeMapSurface";
  if (k == K_VOL && s == 15) n = "GetVolumeLevel";
  if (k == K_VOL && s == 16) n = "LockBox";
  if (k == K_VOL && s == 17) n = "UnlockBox";
  if (k == K_VOLUME && s == 9) n = "LockBox";
  if (k == K_VOLUME && s == 10) n = "UnlockBox";
  return n;
}

struct Entry { int kind, slot; void* orig; };
static Entry g_entries[8192];
static volatile LONG g_nentries = 0;
static uint8_t* g_thunks = nullptr;
static CRITICAL_SECTION g_cs;
static std::set<void*> g_patched;

// statistics
static uint64_t g_calls[K_COUNT][128], g_tsc[K_COUNT][128];  // window
static uint64_t g_ever[K_COUNT][128];
static uint64_t g_outerTsc = 0, g_outerCalls = 0;             // present-thread outermost D3D time (window)
static uint64_t g_presentTsc = 0;                              // time inside Present (window)
static DWORD g_presentThread = 0;
static uint64_t g_frames = 0, g_winStartTsc = 0, g_winFrames = 0;
static LARGE_INTEGER g_winStartQpc;
static std::map<uint32_t, std::map<uint32_t, uint64_t>> g_rs;           // state -> value -> count (all time)
static std::map<uint32_t, std::map<uint32_t, uint64_t>> g_tss;          // stage<<8|type -> value -> count
static std::map<std::string, uint64_t> g_misc;                          // free-form counters (all time)
static std::map<std::string, uint64_t> g_miscWin;                       // free-form (window)
static std::set<uint32_t> g_vsHandles;
static std::map<uint32_t, uint64_t> g_vsOps, g_psOps;
static std::set<std::vector<uint32_t>> g_vsFuncs, g_psFuncs, g_decls;
static std::set<uint32_t> g_fvfs;
static FILE* g_log = nullptr;
static std::map<uint64_t, uint64_t> g_sites;  // (kind<<56 | slot<<40 | guest ret) -> count
static char g_dir[MAX_PATH];

static void Misc(const char* fmt, ...) {
  char b[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  ++g_misc[b];
  ++g_miscWin[b];
}

static void PatchObject(void* obj, int kind);

struct Frame { uint32_t ret; uint64_t tsc; uint32_t id; uint32_t args[12]; bool outer; };
static __declspec(thread) Frame t_stack[64];
static __declspec(thread) int t_depth = 0;

static uint32_t ShaderLen(const uint32_t* f) {
  uint32_t n = 1;
  while (f[n - 1] != 0x0000FFFF && n < 65536) ++n;
  return n;
}

static void RecordShader(const uint32_t* f, bool pixel) {
  if (!f) return;
  uint32_t n = ShaderLen(f);
  std::vector<uint32_t> v(f, f + n);
  (pixel ? g_psFuncs : g_vsFuncs).insert(v);
  Misc("%s version %08X", pixel ? "PS" : "VS", f[0]);
  auto& ops = pixel ? g_psOps : g_vsOps;
  for (uint32_t i = 1; i < n;) {
    uint32_t tok = f[i];
    if (tok == 0x0000FFFF) break;
    uint32_t op = tok & 0xFFFF;
    if (op == 0xFFFE) { i += 1 + ((tok >> 16) & 0x7FFF); continue; }  // comment
    ++ops[op | (pixel ? (tok & 0x40000000) : 0)];                      // coissue bit for ps
    // D3D8 shaders have no length field: walk parameter tokens (bit 31 set)
    ++i;
    if (op == 0x51) { i += 5; continue; }  // def: dst + 4 raw floats
    while (i < n && (f[i] & 0x80000000)) ++i;
  }
}

static void RecordDecl(const uint32_t* d) {
  if (!d) return;
  std::vector<uint32_t> v;
  for (uint32_t i = 0; i < 256; ++i) {
    v.push_back(d[i]);
    if (d[i] == 0xFFFFFFFF) break;
    uint32_t type = d[i] >> 29;
    if (type == 2 && !(d[i] & 0x10000000)) Misc("VSD reg data type %u", (d[i] >> 16) & 0xF);
    if (type == 1) Misc("VSD stream");
    if (type == 2 && (d[i] & 0x10000000)) Misc("VSD skip");
    if (type == 3) Misc("VSD tessellator");
    if (type == 4) { Misc("VSD const"); i += ((d[i] >> 25) & 0xF) * 4; }
  }
  g_decls.insert(v);
}


static const uint64_t kLogFrame = 1500;
static FILE* g_frameLog = nullptr;
static bool InText(uint32_t v) { return v >= 0x10901000 && v < 0x10E47000; }
// Readable memory, by VirtualQuery with a small cache of committed readable
// regions (IsBadReadPtr's exceptions cost far too much at this call rate).
struct Region { uint32_t lo, hi; };
static Region g_regions[16];
static unsigned g_regionNext;
static bool Readable(uint32_t p, uint32_t n) {
  if (p < 0x10000 || p + n < p) return false;
  for (const Region& r : g_regions)
    if (p >= r.lo && p + n <= r.hi) return true;
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
  const uint32_t lo = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mbi.BaseAddress));
  const uint32_t hi = lo + static_cast<uint32_t>(mbi.RegionSize);
  if (p + n > hi) return false;
  g_regions[g_regionNext++ & 15] = {lo, hi};
  return true;
}
// Guest return address check: the bytes before it are a call instruction.
static bool IsReturnAddress(uint32_t v) {
  if (!InText(v)) return false;
  const uint8_t* b = reinterpret_cast<const uint8_t*>(v);
  if (b[-5] == 0xE8) return true;                                   // call rel32
  if (b[-6] == 0xFF && (b[-5] & 0x38) == 0x10) return true;         // call [disp32] / [reg+disp32]
  if (b[-3] == 0xFF && (b[-2] & 0x38) == 0x10 && (b[-2] & 0xC0) == 0x40) return true;  // call [reg+disp8]
  if (b[-2] == 0xFF && (b[-1] & 0x38) == 0x10 && ((b[-1] & 0xC0) == 0xC0 || (b[-1] & 0xC0) == 0)) return true;  // call reg / [reg]
  if (b[-7] == 0xFF && (b[-6] & 0x38) == 0x10) return true;         // call [reg+reg*s+disp32]
  if (b[-4] == 0xFF && (b[-3] & 0x38) == 0x10) return true;         // call [sib+disp8]
  return false;
}
// The guest's argument block (guest esp + 4): NativeCall passes it in esi;
// when a host hook clobbered esi, find the host stack slot that points at it.
static std::unordered_map<uint32_t, uint32_t> g_unresolved;  // host return address -> failed scans
static uint32_t* GuestArgsScan(uint32_t* ret);
static uint32_t* GuestArgs(uint32_t* ret) {
  // Calls made by native host code (not NativeCall) never resolve: after a
  // few failures, stop scanning for that return address.
  static const bool noSites = GetEnvironmentVariableA("PROBE_NOSITES", nullptr, 0) != 0;
  if (noSites) return nullptr;
  auto it = g_unresolved.find(ret[0]);
  if (it != g_unresolved.end() && it->second >= 8) return nullptr;
  uint32_t* r = GuestArgsScan(ret);
  if (!r) ++g_unresolved[ret[0]];
  return r;
}
static uint32_t* GuestArgsScan(uint32_t* ret) {
  uint32_t esi = ret[-8];
  if (Readable(esi - 4, 8) && *reinterpret_cast<uint32_t*>(esi) == ret[1] && InText(*reinterpret_cast<uint32_t*>(esi - 4)))
    return reinterpret_cast<uint32_t*>(esi);
  for (int i = 0; i < 160; ++i) {
    uint32_t p = ret[i];
    if (p == esi || !Readable(p - 4, 8)) continue;
    if (*reinterpret_cast<uint32_t*>(p) == ret[1] && IsReturnAddress(*reinterpret_cast<uint32_t*>(p - 4)))
      return reinterpret_cast<uint32_t*>(p);
  }
  return nullptr;
}
static int Chain(uint32_t* gargs, uint32_t* out, int max) {
  int n = 0;
  for (int i = 0; i < 1024 && n < max; ++i) {
    if (!Readable(reinterpret_cast<uint32_t>(gargs + i), 4)) break;
    uint32_t v = gargs[i];
    if (IsReturnAddress(v)) out[n++] = v;
  }
  return n;
}
static void FrameLog(int k, int s, uint32_t site, uint32_t* gargs, uint32_t* ret) {
  if (!g_frameLog) g_frameLog = fopen((std::string(g_dir) + "d3d8probe_frame.txt").c_str(), "w");
  if (!g_frameLog) return;
  uint32_t* a = ret + 2;
  fprintf(g_frameLog, "%08X %s.%s", site, kKindName[k], SlotName(k, s).c_str());
  if (k == K_DEV) switch (s) {
    case 50: fprintf(g_frameLog, " rs %u = %X", a[0], a[1]); break;
    case 63: fprintf(g_frameLog, " tss %u.%u = %X", a[0], a[1], a[2]); break;
    case 61: fprintf(g_frameLog, " stage %u = %08X", a[0], a[1]); break;
    case 71: fprintf(g_frameLog, " type %u min %u verts %u start %u prims %u", a[0], a[1], a[2], a[3], a[4]); break;
    case 72: fprintf(g_frameLog, " type %u prims %u stride %u", a[0], a[1], a[3]); break;
    case 76: case 88: fprintf(g_frameLog, " %08X", a[0]); break;
    case 79: case 91: fprintf(g_frameLog, " c%u x%u", a[0], a[2]); break;
    case 37: fprintf(g_frameLog, " %u", a[0]); break;
    case 83: fprintf(g_frameLog, " stream %u vb %08X stride %u", a[0], a[1], a[2]); break;
    case 85: fprintf(g_frameLog, " ib %08X base %u", a[0], a[1]); break;
    case 31: fprintf(g_frameLog, " rt %08X ds %08X", a[0], a[1]); break;
    case 36: fprintf(g_frameLog, " flags %u color %08X", a[2], a[3]); break;
    case 40: { const uint32_t* v = reinterpret_cast<const uint32_t*>(a[0]); if (v) fprintf(g_frameLog, " %u,%u %ux%u", v[0], v[1], v[2], v[3]); break; }
  }
  if (gargs && (k == K_DEV && (s == 71 || s == 72 || s == 31 || s == 36))) {
    uint32_t c[12];
    int n = Chain(gargs, c, 12);
    fprintf(g_frameLog, " <-");
    for (int i = 0; i < n; ++i) fprintf(g_frameLog, " %08X", c[i]);
  }
  fprintf(g_frameLog, "\n");
}

void ProbeEpilogue();
extern "C" uint32_t __cdecl ProbeEnter(uint32_t id, uint32_t* ret) {
  Entry& e = g_entries[id];
  int k = e.kind, s = e.slot;
  // ret[0] = return address, ret[1] = this, ret[2..] = args
  EnterCriticalSection(&g_cs);
  {
    uint32_t* gargs = GuestArgs(ret);
    uint32_t gret = gargs ? gargs[-1] : 0;
    ++g_sites[(uint64_t(k) << 56) | (uint64_t(s) << 40) | gret];
    if (g_frames >= kLogFrame && g_frames < kLogFrame + 1) FrameLog(k, s, gret, gargs, ret);
  }
  ++g_calls[k][s];
  ++g_ever[k][s];
  if (k == K_DEV) {
    uint32_t* a = ret + 2;
    switch (s) {
      case 50: ++g_rs[a[0]][a[1]]; break;
      case 63: ++g_tss[a[0] << 8 | a[1]][a[2]]; break;
      case 70: Misc("DrawPrimitive type %u", a[0]); break;
      case 71: Misc("DrawIndexedPrimitive type %u", a[0]); break;
      case 72: Misc("DrawPrimitiveUP type %u stride %u", a[0], a[3]); break;
      case 73: Misc("DrawIndexedPrimitiveUP type %u idxfmt %u stride %u", a[0], a[5], a[7]); break;
      case 20: Misc("CreateTexture fmt %u pool %u usage %08X levels %s", a[4], a[5], a[3], a[2] == 1 ? "1" : "many"); break;
      case 21: Misc("CreateVolumeTexture fmt %u pool %u usage %08X", a[5], a[6], a[4]); break;
      case 22: Misc("CreateCubeTexture fmt %u pool %u usage %08X", a[3], a[4], a[2]); break;
      case 23: Misc("CreateVertexBuffer usage %08X fvf %08X pool %u", a[1], a[2], a[3]); break;
      case 24: Misc("CreateIndexBuffer usage %08X fmt %u pool %u", a[1], a[2], a[3]); break;
      case 25: Misc("CreateRenderTarget %ux%u fmt %u ms %u lockable %u", a[0], a[1], a[2], a[3], a[4]); break;
      case 26: Misc("CreateDepthStencilSurface %ux%u fmt %u ms %u", a[0], a[1], a[2], a[3]); break;
      case 27: Misc("CreateImageSurface fmt %u", a[2]); break;
      case 36: Misc("Clear flags %u rects %u", a[2], a[0]); break;
      case 37: Misc("SetTransform %u", a[0]); break;
      case 44: Misc("SetLight type %u", a[1] ? *reinterpret_cast<uint32_t*>(a[1]) : 0); break;
      case 46: Misc("LightEnable index %u", a[0]); break;
      case 48: Misc("SetClipPlane %u", a[0]); break;
      case 75: {
        Misc("CreateVertexShader usage %u function %s", a[3], a[1] ? "yes" : "no (fixed-function decl)");
        RecordDecl(reinterpret_cast<const uint32_t*>(a[0]));
        RecordShader(reinterpret_cast<const uint32_t*>(a[1]), false);
        break;
      }
      case 76: {
        if (g_vsHandles.count(a[0])) ++g_miscWin["SetVertexShader programmable"], ++g_misc["SetVertexShader programmable"];
        else { g_fvfs.insert(a[0]); ++g_miscWin["SetVertexShader FVF"]; ++g_misc["SetVertexShader FVF"]; }
        break;
      }
      case 79: Misc("SetVertexShaderConstant count %u", a[2]); break;
      case 87: RecordShader(reinterpret_cast<const uint32_t*>(a[0]), true); break;
      case 91: Misc("SetPixelShaderConstant count %u", a[2]); break;
      case 31: Misc("SetRenderTarget rt=%s ds=%s", a[0] ? "set" : "null", a[1] ? "set" : "null"); break;
      case 28: Misc("CopyRects rects %u", a[2]); break;
      case 29: Misc("UpdateTexture"); break;
      case 18: Misc("SetGammaRamp flags %u", a[0]); break;
      case 74: Misc("ProcessVertices"); break;
      case 57: Misc("CreateStateBlock type %u", a[0]); break;
      case 66: case 68: Misc("Palette %s", kDevNames[s]); break;
      case 83: Misc("SetStreamSource stream %u", a[0]); break;
    }
  } else if (k == K_VB || k == K_IB) {
    if (s == 11) Misc("%s Lock flags %08X %s", kKindName[k], ret[5], ret[3] ? "range" : "whole");
  } else if (k == K_TEX || k == K_CUBE || k == K_SURF) {
    uint32_t flags = k == K_TEX ? ret[5] : k == K_CUBE ? ret[6] : ret[4];
    if ((k != K_SURF && s == 16) || (k == K_SURF && s == 9)) Misc("%s LockRect flags %08X", kKindName[k], flags);
  } else if (k == K_D3D) {
    if (s == 10) Misc("CheckDeviceFormat usage %08X rtype %u fmt %u", ret[5], ret[6], ret[7]);
    if (s == 12) Misc("CheckDepthStencilMatch ds %u", ret[6]);
  }
  LeaveCriticalSection(&g_cs);

  uint32_t target = reinterpret_cast<uint32_t>(e.orig);
  if (t_depth >= 64) return target;
  Frame& f = t_stack[t_depth];
  f.outer = t_depth == 0;
  ++t_depth;
  f.ret = ret[0];
  f.id = id;
  for (int i = 0; i < 12; ++i) f.args[i] = ret[1 + i];
  extern void ProbeEpilogue();
  ret[0] = reinterpret_cast<uint32_t>(&ProbeEpilogue);
  f.tsc = __rdtsc();
  return target;
}

static void DumpWindow(uint64_t frames);

extern "C" uint32_t __cdecl ProbeLeave(uint32_t eaxResult) {
  uint64_t now = __rdtsc();
  Frame& f = t_stack[--t_depth];
  Entry& e = g_entries[f.id];
  int k = e.kind, s = e.slot;
  uint64_t dt = now - f.tsc;
  EnterCriticalSection(&g_cs);
  g_tsc[k][s] += dt;
  DWORD tid = GetCurrentThreadId();
  if (f.outer && tid == g_presentThread) { g_outerTsc += dt; ++g_outerCalls; }
  uint32_t* a = f.args;  // a[0] = this
  bool ok = static_cast<int32_t>(eaxResult) >= 0;
  if (k == K_D3D && s == 15 && ok) PatchObject(*reinterpret_cast<void**>(a[6]), K_DEV);
  if (k == K_DEV && ok) {
    switch (s) {
      case 13: PatchObject(*reinterpret_cast<void**>(a[2]), K_SWAP); break;
      case 16: case 30: case 32: case 33: if (s != 30) PatchObject(*reinterpret_cast<void**>(s == 16 ? a[3] : a[1]), K_SURF); break;
      case 20: PatchObject(*reinterpret_cast<void**>(a[7]), K_TEX); break;
      case 21: PatchObject(*reinterpret_cast<void**>(a[8]), K_VOL); break;
      case 22: PatchObject(*reinterpret_cast<void**>(a[6]), K_CUBE); break;
      case 23: PatchObject(*reinterpret_cast<void**>(a[5]), K_VB); break;
      case 24: PatchObject(*reinterpret_cast<void**>(a[5]), K_IB); break;
      case 25: PatchObject(*reinterpret_cast<void**>(a[6]), K_SURF); break;
      case 26: PatchObject(*reinterpret_cast<void**>(a[5]), K_SURF); break;
      case 27: PatchObject(*reinterpret_cast<void**>(a[4]), K_SURF); break;
      case 75: g_vsHandles.insert(*reinterpret_cast<uint32_t*>(a[3])); break;
      case 15: {
        g_presentThread = tid;
        g_presentTsc += dt;
        ++g_frames;
        ++g_winFrames;
        if (g_winFrames == 500) DumpWindow(g_frames);
        if (g_frames == kLogFrame + 1 && g_frameLog) { fclose(g_frameLog); g_frameLog = nullptr; }
        break;
      }
    }
  }
  if ((k == K_TEX || k == K_CUBE) && s == 15 && ok) PatchObject(*reinterpret_cast<void**>(k == K_TEX ? a[2] : a[3]), K_SURF);
  if (k == K_VOL && s == 15 && ok) PatchObject(*reinterpret_cast<void**>(a[2]), K_VOLUME);
  if (k == K_SWAP && s == 4 && ok) PatchObject(*reinterpret_cast<void**>(a[3]), K_SURF);
  LeaveCriticalSection(&g_cs);
  return f.ret;
}

extern "C" uint32_t __cdecl ProbeEnter(uint32_t id, uint32_t* ret);
__declspec(naked) void ProbeCommon() {
  __asm {
    pushad
    lea eax, [esp + 36]
    push eax
    push dword ptr [esp + 36]
    call ProbeEnter
    add esp, 8
    mov [esp + 32], eax
    popad
    ret
  }
}

__declspec(naked) void ProbeEpilogue() {
  __asm {
    push eax
    push eax
    push edx
    push eax
    call ProbeLeave
    add esp, 4
    mov [esp + 8], eax
    pop edx
    pop eax
    ret
  }
}

static void* MakeThunk(int kind, int slot, void* orig) {
  LONG id = InterlockedIncrement(&g_nentries) - 1;
  g_entries[id] = {kind, slot, orig};
  uint8_t* t = g_thunks + id * 16;
  t[0] = 0x68;
  *reinterpret_cast<uint32_t*>(t + 1) = id;
  t[5] = 0xE9;
  *reinterpret_cast<int32_t*>(t + 6) = static_cast<int32_t>(reinterpret_cast<uint8_t*>(&ProbeCommon) - (t + 10));
  return t;
}

static void PatchObject(void* obj, int kind) {
  if (!obj) return;
  void** vt = *reinterpret_cast<void***>(obj);
  if (g_patched.count(vt)) return;
  g_patched.insert(vt);
  int n = kKindSlots[kind];
  DWORD old;
  VirtualProtect(vt, n * sizeof(void*), PAGE_READWRITE, &old);
  for (int s = 0; s < n; ++s) vt[s] = MakeThunk(kind, s, vt[s]);
  VirtualProtect(vt, n * sizeof(void*), old, &old);
  Misc("patched vtable kind %s", kKindName[kind]);
}

static void DumpWindow(uint64_t frames) {
  LARGE_INTEGER now, freq;
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&freq);
  uint64_t tscNow = __rdtsc();
  double sec = double(now.QuadPart - g_winStartQpc.QuadPart) / double(freq.QuadPart);
  double tscPerMs = double(tscNow - g_winStartTsc) / (sec * 1000.0);
  double nf = double(g_winFrames);
  fprintf(g_log, "\n===== window ending at frame %llu: %llu frames in %.3f s = %.1f fps, %.3f ms/frame =====\n",
          frames, g_winFrames, sec, nf / sec, sec * 1000.0 / nf);
  fprintf(g_log, "present-thread outermost D3D8 time: %.3f ms/frame (%.1f%%), %.0f outer calls/frame; inside Present: %.3f ms/frame\n",
          g_outerTsc / tscPerMs / nf, 100.0 * g_outerTsc / tscPerMs / (sec * 1000.0), g_outerCalls / nf,
          g_presentTsc / tscPerMs / nf);
  fprintf(g_log, "per-frame calls / inclusive us per frame:\n");
  for (int k = 0; k < K_COUNT; ++k)
    for (int s = 0; s < 128; ++s)
      if (g_calls[k][s])
        fprintf(g_log, "  %-15s %-28s %10.1f calls  %9.1f us\n", kKindName[k], SlotName(k, s).c_str(),
                g_calls[k][s] / nf, g_tsc[k][s] / tscPerMs * 1000.0 / nf);
  fprintf(g_log, "window misc (per frame):\n");
  for (auto& m : g_miscWin) fprintf(g_log, "  %8.2f  %s\n", m.second / nf, m.first.c_str());
  fprintf(g_log, "--- cumulative ---\never called:\n");
  for (int k = 0; k < K_COUNT; ++k)
    for (int s = 0; s < 128; ++s)
      if (g_ever[k][s]) fprintf(g_log, "  %-15s %-28s %llu\n", kKindName[k], SlotName(k, s).c_str(), g_ever[k][s]);
  fprintf(g_log, "render states (state: value x count):\n");
  for (auto& r : g_rs) {
    fprintf(g_log, "  RS %3u:", r.first);
    int i = 0;
    for (auto& v : r.second) { if (i++ < 12) fprintf(g_log, " %X x%llu", v.first, v.second); }
    if (r.second.size() > 12) fprintf(g_log, " ... (%zu values)", r.second.size());
    fprintf(g_log, "\n");
  }
  fprintf(g_log, "texture stage states (stage.type: value x count):\n");
  for (auto& r : g_tss) {
    fprintf(g_log, "  TSS %u.%2u:", r.first >> 8, r.first & 0xFF);
    int i = 0;
    for (auto& v : r.second) { if (i++ < 12) fprintf(g_log, " %X x%llu", v.first, v.second); }
    if (r.second.size() > 12) fprintf(g_log, " ... (%zu values)", r.second.size());
    fprintf(g_log, "\n");
  }
  fprintf(g_log, "misc (cumulative):\n");
  for (auto& m : g_misc) fprintf(g_log, "  %10llu  %s\n", m.second, m.first.c_str());
  {
    FILE* b = fopen((std::string(g_dir) + "d3d8probe_sites.txt").c_str(), "w");
    if (b) {
      for (auto& e : g_sites)
        fprintf(b, "%s %s %08X %llu\n", kKindName[e.first >> 56], SlotName(int(e.first >> 56), int((e.first >> 40) & 0xFFFF)).c_str(),
                uint32_t(e.first), e.second);
      fclose(b);
    }
  }
  fprintf(g_log, "FVFs:");
  for (auto f : g_fvfs) fprintf(g_log, " %X", f);
  fprintf(g_log, "\nvertex shaders: %zu distinct functions, %zu distinct declarations; opcodes:", g_vsFuncs.size(), g_decls.size());
  for (auto& o : g_vsOps) fprintf(g_log, " %X x%llu", o.first, o.second);
  fprintf(g_log, "\npixel shaders: %zu distinct; opcodes:", g_psFuncs.size());
  for (auto& o : g_psOps) fprintf(g_log, " %X x%llu", o.first, o.second);
  fprintf(g_log, "\n");
  fflush(g_log);
  // dump shader binaries once
  static bool dumped = false;
  if (!dumped && (g_psFuncs.size() || g_vsFuncs.size())) {
    dumped = true;
    FILE* b = fopen((std::string(g_dir) + "d3d8probe_shaders.txt").c_str(), "w");
    if (b) {
      for (auto& v : g_vsFuncs) { fprintf(b, "VS"); for (auto t : v) fprintf(b, " %08X", t); fprintf(b, "\n"); }
      for (auto& v : g_psFuncs) { fprintf(b, "PS"); for (auto t : v) fprintf(b, " %08X", t); fprintf(b, "\n"); }
      for (auto& v : g_decls) { fprintf(b, "DECL"); for (auto t : v) fprintf(b, " %08X", t); fprintf(b, "\n"); }
      fclose(b);
    }
  }
  memset(g_calls, 0, sizeof g_calls);
  memset(g_tsc, 0, sizeof g_tsc);
  g_miscWin.clear();
  g_outerTsc = g_outerCalls = g_presentTsc = 0;
  g_winFrames = 0;
  g_winStartTsc = __rdtsc();
  QueryPerformanceCounter(&g_winStartQpc);
}

using PFN_Create = void*(WINAPI*)(UINT);
static PFN_Create g_realCreate = nullptr;

extern "C" __declspec(dllexport) void* WINAPI Direct3DCreate8(UINT sdk) {
  if (!g_realCreate) {
    wchar_t path[MAX_PATH];
    HMODULE self;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Direct3DCreate8), &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    wcscpy(wcsrchr(path, L'\\') + 1, L"d3d8_dxvk.dll");
    HMODULE m = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (m) g_realCreate = reinterpret_cast<PFN_Create>(GetProcAddress(m, "Direct3DCreate8"));
    if (!g_realCreate) return nullptr;
  }
  void* d3d = g_realCreate(sdk);
  EnterCriticalSection(&g_cs);
  PatchObject(d3d, K_D3D);
  LeaveCriticalSection(&g_cs);
  return d3d;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    InitializeCriticalSection(&g_cs);
    g_thunks = static_cast<uint8_t*>(VirtualAlloc(nullptr, 8192 * 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    char dir[MAX_PATH];
    GetModuleFileNameA(inst, dir, MAX_PATH);
    *(strrchr(dir, '\\') + 1) = 0;
    strcpy(g_dir, dir);
    g_log = fopen((std::string(dir) + "d3d8probe.log").c_str(), "w");
    g_winStartTsc = __rdtsc();
    QueryPerformanceCounter(&g_winStartQpc);
  }
  return TRUE;
}
