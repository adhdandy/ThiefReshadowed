/* ThiefReshadowed guest runtime interface - included by every generated file.
 *
 * Guest model
 *   - Registers live in Ctx; recompiled functions take `Ctx* c`.
 *   - Guest memory is a flat 32-bit space. T3R_PTR maps a guest address to a
 *     host pointer: identity on 32-bit hosts,
 *     base+offset on 64-bit hosts.
 *   - Arithmetic flags are evaluated lazily from (fop, fa, fb, fr, fcf), C
 *     locals of each recompiled function, so the C compiler drops flags that
 *     are never read.
 *   - x87 is emulated with doubles (Ctx::st, ftop, fsw, fcw).
 *
 * This header and the generated code are portable C99: any compiler, 32- or
 * 64-bit, x86 or ARM, little-endian (as the guest). The functions declared
 * here come from two places:
 *   - the portable core (src/core): t3r_call, the instruction helpers, the
 *     x87 helpers and t3r_rebuild_normals;
 *   - the platform host: everything under "host interface" below. A new
 *     platform implements those (src/core/host_unported.cpp lists them).
 */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "ThiefReshadowed needs a little-endian host (the guest is x86)"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Ctx {
  uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
  uint32_t fs_base; /* guest TEB */
  uint32_t df;      /* direction flag */
  double st[8];
  uint32_t ftop;
  uint32_t fsw, fcw;
} Ctx;

/* Generated functions take c restrict: guest memory never holds the host's
   Ctx, so a guest store cannot change a register, and the compiler may keep
   registers and the x87 stack out of memory between stores. */
#if defined(_MSC_VER)
#define T3R_RESTRICT __restrict
#else
#define T3R_RESTRICT __restrict__
#endif
typedef void (*T3RFn)(Ctx*);
typedef struct T3RFunction {
  uint32_t va;
  T3RFn fn;
} T3RFunction;
extern const T3RFunction t3r_functions[];
extern const unsigned t3r_function_count;
extern const unsigned t3r_binary_timestamp;

/* ---- memory ------------------------------------------------------------ */
#if UINTPTR_MAX == 0xFFFFFFFFu
#define T3R_PTR(a) ((uint8_t*)(uintptr_t)(uint32_t)(a))
#else
extern uint8_t* t3r_membase;
#define T3R_PTR(a) (t3r_membase + (uint32_t)(a))
#endif

static inline uint8_t R8(uint32_t a) { return *T3R_PTR(a); }
static inline uint16_t R16(uint32_t a) { uint16_t v; memcpy(&v, T3R_PTR(a), 2); return v; }
static inline uint32_t R32(uint32_t a) { uint32_t v; memcpy(&v, T3R_PTR(a), 4); return v; }
static inline uint64_t R64(uint32_t a) { uint64_t v; memcpy(&v, T3R_PTR(a), 8); return v; }
static inline float RF32(uint32_t a) { float v; memcpy(&v, T3R_PTR(a), 4); return v; }
static inline double RF64(uint32_t a) { double v; memcpy(&v, T3R_PTR(a), 8); return v; }
static inline void W8(uint32_t a, uint32_t v) { *T3R_PTR(a) = (uint8_t)v; }
static inline void W16(uint32_t a, uint32_t v) { uint16_t t = (uint16_t)v; memcpy(T3R_PTR(a), &t, 2); }
static inline void W32(uint32_t a, uint32_t v) { memcpy(T3R_PTR(a), &v, 4); }
static inline void W64(uint32_t a, uint64_t v) { memcpy(T3R_PTR(a), &v, 8); }
static inline void WF32(uint32_t a, float v) { memcpy(T3R_PTR(a), &v, 4); }
static inline void WF64(uint32_t a, double v) { memcpy(T3R_PTR(a), &v, 8); }
double t3r_read_f80(uint32_t a);
void t3r_write_f80(uint32_t a, double v);
#define RF80(a) t3r_read_f80(a)
#define WF80(a, v) t3r_write_f80((a), (v))

/* ---- registers / stack --------------------------------------------------- */
#define SET16(r, v) ((r) = ((r) & 0xFFFF0000u) | ((uint32_t)(v) & 0xFFFFu))
#define SETLO8(r, v) ((r) = ((r) & 0xFFFFFF00u) | ((uint32_t)(v) & 0xFFu))
#define SETHI8(r, v) ((r) = ((r) & 0xFFFF00FFu) | (((uint32_t)(v) & 0xFFu) << 8))
#define PUSH32(v) do { uint32_t t3r_v_ = (uint32_t)(v); c->esp -= 4; W32(c->esp, t3r_v_); } while (0)
// The same on the local copy of esp the lifter keeps (RegCache in thiefreshadowed.py).
#define PUSH32R(v) do { uint32_t t3r_v_ = (uint32_t)(v); v_esp -= 4; W32(v_esp, t3r_v_); } while (0)
#define POP32R() (v_esp += 4u, R32(v_esp - 4u))
static inline uint32_t t3r_pop32(Ctx* c) { uint32_t v = R32(c->esp); c->esp += 4; return v; }
#define POP32() t3r_pop32(c)
#define BSWAP32(v) ((((v) >> 24) & 0xFFu) | (((v) >> 8) & 0xFF00u) | (((v) << 8) & 0xFF0000u) | ((v) << 24))

/* ---- lazy flags ---------------------------------------------------------- */
enum {
  F_ADD = 1, F_SUB, F_LOGIC, F_INC, F_DEC, F_ADC, F_SBB, F_SHL, F_SHR, F_SAR, F_MUL, F_EFL
};
#define T3R_FOP(op, sz) ((op) * 4 + (sz))
#define F_ADD8 T3R_FOP(F_ADD, 0)
#define F_ADD16 T3R_FOP(F_ADD, 1)
#define F_ADD32 T3R_FOP(F_ADD, 2)
#define F_SUB8 T3R_FOP(F_SUB, 0)
#define F_SUB16 T3R_FOP(F_SUB, 1)
#define F_SUB32 T3R_FOP(F_SUB, 2)
#define F_LOGIC8 T3R_FOP(F_LOGIC, 0)
#define F_LOGIC16 T3R_FOP(F_LOGIC, 1)
#define F_LOGIC32 T3R_FOP(F_LOGIC, 2)
#define F_INC8 T3R_FOP(F_INC, 0)
#define F_INC16 T3R_FOP(F_INC, 1)
#define F_INC32 T3R_FOP(F_INC, 2)
#define F_DEC8 T3R_FOP(F_DEC, 0)
#define F_DEC16 T3R_FOP(F_DEC, 1)
#define F_DEC32 T3R_FOP(F_DEC, 2)
#define F_ADC8 T3R_FOP(F_ADC, 0)
#define F_ADC16 T3R_FOP(F_ADC, 1)
#define F_ADC32 T3R_FOP(F_ADC, 2)
#define F_SBB8 T3R_FOP(F_SBB, 0)
#define F_SBB16 T3R_FOP(F_SBB, 1)
#define F_SBB32 T3R_FOP(F_SBB, 2)
#define F_SHL8 T3R_FOP(F_SHL, 0)
#define F_SHL16 T3R_FOP(F_SHL, 1)
#define F_SHL32 T3R_FOP(F_SHL, 2)
#define F_SHR8 T3R_FOP(F_SHR, 0)
#define F_SHR16 T3R_FOP(F_SHR, 1)
#define F_SHR32 T3R_FOP(F_SHR, 2)
#define F_SAR8 T3R_FOP(F_SAR, 0)
#define F_SAR16 T3R_FOP(F_SAR, 1)
#define F_SAR32 T3R_FOP(F_SAR, 2)
#define F_MUL32 T3R_FOP(F_MUL, 2)
#define F_EFL32 T3R_FOP(F_EFL, 2)

enum { CC_O, CC_NO, CC_B, CC_AE, CC_E, CC_NE, CC_BE, CC_A, CC_S, CC_NS, CC_P, CC_NP, CC_L, CC_GE, CC_LE, CC_G };

static inline uint32_t t3r_mask(int fop) { return (fop & 3) == 0 ? 0xFFu : (fop & 3) == 1 ? 0xFFFFu : 0xFFFFFFFFu; }
static inline uint32_t t3r_sign(int fop) { return (fop & 3) == 0 ? 0x80u : (fop & 3) == 1 ? 0x8000u : 0x80000000u; }
static inline int t3r_bits(int fop) { return (fop & 3) == 0 ? 8 : (fop & 3) == 1 ? 16 : 32; }

static inline int t3r_cf(int fop, uint32_t a, uint32_t b, uint32_t r, uint32_t cin) {
  uint32_t m = t3r_mask(fop);
  switch (fop >> 2) {
    case F_ADD: return (r & m) < (a & m);
    case F_ADC: return cin ? (r & m) <= (a & m) : (r & m) < (a & m);
    case F_SUB: return (a & m) < (b & m);
    case F_SBB: return cin ? (a & m) <= (b & m) : (a & m) < (b & m);
    case F_INC: case F_DEC: return cin != 0;
    case F_SHL: return b <= (uint32_t)t3r_bits(fop) ? (int)((a >> (t3r_bits(fop) - b)) & 1u) : 0;
    case F_SHR: return (int)(((a & m) >> (b - 1)) & 1u);
    case F_SAR: {
      int32_t s = (fop & 3) == 0 ? (int8_t)a : (fop & 3) == 1 ? (int16_t)a : (int32_t)a;
      return (int)(((uint32_t)(s >> (b > 31 ? 31 : b - 1))) & 1u);
    }
    case F_MUL: return b != 0;
    case F_EFL: return (int)(r & 1u);
    default: return 0;
  }
}
static inline int t3r_of(int fop, uint32_t a, uint32_t b, uint32_t r, uint32_t cin) {
  uint32_t s = t3r_sign(fop);
  switch (fop >> 2) {
    case F_ADD: case F_ADC: return ((~(a ^ b) & (a ^ r)) & s) != 0;
    case F_SUB: case F_SBB: return (((a ^ b) & (a ^ r)) & s) != 0;
    case F_INC: return (r & t3r_mask(fop)) == s;
    case F_DEC: return (a & t3r_mask(fop)) == s;
    case F_SHL: return ((r & s) != 0) ^ t3r_cf(fop, a, b, r, cin);
    case F_SHR: return (a & s) != 0;
    case F_MUL: return b != 0;
    case F_EFL: return (int)((r >> 11) & 1u);
    default: return 0;
  }
}
static inline int t3r_zf(int fop, uint32_t r) {
  return (fop >> 2) == F_EFL ? (int)((r >> 6) & 1u) : (r & t3r_mask(fop)) == 0;
}
static inline int t3r_sf(int fop, uint32_t r) {
  return (fop >> 2) == F_EFL ? (int)((r >> 7) & 1u) : (r & t3r_sign(fop)) != 0;
}
static inline int t3r_pf(int fop, uint32_t r) {
  if ((fop >> 2) == F_EFL) return (int)((r >> 2) & 1u);
  uint32_t v = r & 0xFFu;
  v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
  return (v & 1u) == 0;
}
static inline int t3r_cc(int fop, uint32_t a, uint32_t b, uint32_t r, uint32_t cin, int cc) {
  switch (cc) {
    case CC_O: return t3r_of(fop, a, b, r, cin);
    case CC_NO: return !t3r_of(fop, a, b, r, cin);
    case CC_B: return t3r_cf(fop, a, b, r, cin);
    case CC_AE: return !t3r_cf(fop, a, b, r, cin);
    case CC_E: return t3r_zf(fop, r);
    case CC_NE: return !t3r_zf(fop, r);
    case CC_BE: return t3r_cf(fop, a, b, r, cin) || t3r_zf(fop, r);
    case CC_A: return !t3r_cf(fop, a, b, r, cin) && !t3r_zf(fop, r);
    case CC_S: return t3r_sf(fop, r);
    case CC_NS: return !t3r_sf(fop, r);
    case CC_P: return t3r_pf(fop, r);
    case CC_NP: return !t3r_pf(fop, r);
    case CC_L: return t3r_sf(fop, r) != t3r_of(fop, a, b, r, cin);
    case CC_GE: return t3r_sf(fop, r) == t3r_of(fop, a, b, r, cin);
    case CC_LE: return t3r_zf(fop, r) || t3r_sf(fop, r) != t3r_of(fop, a, b, r, cin);
    case CC_G: return !t3r_zf(fop, r) && t3r_sf(fop, r) == t3r_of(fop, a, b, r, cin);
  }
  return 0;
}
#define CC(fop, a, b, r, cin, cc) t3r_cc((fop), (a), (b), (r), (cin), (cc))

static inline uint32_t t3r_eflags(int fop, uint32_t a, uint32_t b, uint32_t r, uint32_t cin) {
  if ((fop >> 2) == F_EFL) return r;
  return (uint32_t)t3r_cf(fop, a, b, r, cin) | ((uint32_t)t3r_pf(fop, r) << 2) |
         ((uint32_t)t3r_zf(fop, r) << 6) | ((uint32_t)t3r_sf(fop, r) << 7) |
         ((uint32_t)t3r_of(fop, a, b, r, cin) << 11);
}
#define EFLAGS(fop, a, b, r, cin) t3r_eflags((fop), (a), (b), (r), (cin))

/* Rotates update CF/OF in a materialised EFLAGS value. */
static inline uint32_t t3r_rot(int kind, uint32_t v, uint32_t n, int bits, uint32_t* ef) {
  uint32_t m = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1u;
  uint32_t msb = 1u << (bits - 1);
  uint32_t cf = *ef & 1u;
  v &= m;
  if (kind <= 1) { /* rol / ror */
    n %= (uint32_t)bits;
    if (n) v = kind == 0 ? ((v << n) | (v >> (bits - n))) & m : ((v >> n) | (v << (bits - n))) & m;
    cf = kind == 0 ? (v & 1u) : ((v & msb) != 0);
    uint32_t of = kind == 0 ? (((v & msb) != 0) ^ cf) : (((v & msb) != 0) ^ ((v & (msb >> 1)) != 0));
    *ef = (*ef & ~0x801u) | cf | (of << 11);
    return v;
  }
  n %= (uint32_t)(bits + 1);
  while (n--) {
    if (kind == 2) { uint32_t out = (v & msb) != 0; v = ((v << 1) | cf) & m; cf = out; } /* rcl */
    else { uint32_t out = v & 1u; v = (v >> 1) | (cf ? msb : 0u); cf = out; }        /* rcr */
  }
  *ef = (*ef & ~1u) | cf;
  return v;
}
#define ROT_ROL(v, n, bits, ef) t3r_rot(0, (v), (n), (bits), (ef))
#define ROT_ROR(v, n, bits, ef) t3r_rot(1, (v), (n), (bits), (ef))
#define ROT_RCL(v, n, bits, ef) t3r_rot(2, (v), (n), (bits), (ef))
#define ROT_RCR(v, n, bits, ef) t3r_rot(3, (v), (n), (bits), (ef))

/* ---- x87 ----------------------------------------------------------------- */
#define ST(i) (c->st[(c->ftop + (i)) & 7u])
#define FPUSH(v) do { double t3r_f_ = (v); c->ftop = (c->ftop - 1u) & 7u; c->st[c->ftop] = t3r_f_; } while (0)
#define FPOP() (c->ftop = (c->ftop + 1u) & 7u)
#define FSW() ((c->fsw & ~0x3800u) | (c->ftop << 11))
/* fcom's condition codes (C3 C2 C0 of the status word): 0x100 below, 0x4000
 * equal, 0 above, 0x4500 unordered. The lifter keeps the status word in a
 * local, so the compiler folds fcom, fnstsw ax, test ah and the jump into
 * one compare. */
static inline uint32_t t3r_fcc(double a, double b) {
  return a < b ? 0x0100u : a == b ? 0x4000u : a > b ? 0u : 0x4500u;
}
#define FCOM(a, b) (c->fsw = (c->fsw & ~0x4500u) | t3r_fcc((a), (b)))
int16_t t3r_fist16(Ctx* c, double v);
int32_t t3r_fist32(Ctx* c, double v);
int64_t t3r_fist64(Ctx* c, double v);
double t3r_fround(Ctx* c, double v);
/* MSVC's _ftol2 (every (int) cast of a float): v truncated towards zero;
   NaN and out of range give the x87 "integer indefinite". Most values fit
   in 32 bits, where this is one SSE/NEON truncation. */
static inline int64_t t3r_ftrunc64(double v) {
  if (v > -2147483649.0 && v < 2147483648.0) return (int32_t)v;
  return (v >= -9223372036854775808.0 && v < 9223372036854775808.0) ? (int64_t)v : INT64_MIN;
}
double t3r_fsqrt(double v);
/* fsqrt: one sqrtsd / fsqrt instruction with clang (no errno call). */
#if defined(__clang__) || defined(__GNUC__)
#define T3R_FSQRT(v) __builtin_elementwise_sqrt(v)
#else
#define T3R_FSQRT(v) t3r_fsqrt(v)
#endif
void t3r_fxam(Ctx* c);
void t3r_fninit(Ctx* c);
void t3r_fnstenv(Ctx* c, uint32_t a);
void t3r_fldenv(Ctx* c, uint32_t a);

/* ---- runtime services ---------------------------------------------------- */
void t3r_call(Ctx* c, uint32_t target); /* guest function or native import */
void t3r_rep_movsd(Ctx* c);
void t3r_rep_stosd(Ctx* c);
void t3r_rep_movsb(Ctx* c);
void t3r_rep_stosb(Ctx* c);
uint64_t t3r_rdtsc(void);
void t3r_cpuid(Ctx* c);

#if defined(_MSC_VER)
#define T3R_NORETURN __declspec(noreturn)
#else
#define T3R_NORETURN __attribute__((noreturn))
#endif
/* The normal-map rebuild's texel loop (0x10929030), natively (core). */
void t3r_rebuild_normals(uint32_t srcBits, int32_t srcPitch, uint32_t dstBits, int32_t dstPitch,
                         uint32_t w, uint32_t h);
/* _ftol2 ([[override]] in recomp.toml; core). */
void t3r_ovr_ftol2(Ctx* c);
/* Box against planes culling test ([[override]] in recomp.toml; core). */
void t3r_ovr_box_vs_planes(Ctx* c);
/* Polygon clipping to a plane set ([[override]] in recomp.toml; core). */
void t3r_ovr_clip_polygon(Ctx* c);
void t3r_ovr_sphere_leaves(Ctx* c);

/* ---- host interface ------------------------------------------------------
   Implemented by the platform host (src/hle on 64-bit Windows). */
void t3r_trace(Ctx* c, uint32_t va); /* [debug] trace in recomp.toml */
/* Front-end mouse cursor: replaces the game's `pos += delta` for one axis
   (field = guest address of the X or Y position, axis 0 = X, 1 = Y). */
void t3r_menu_cursor_axis(Ctx* c, uint32_t field, uint32_t delta, int axis);
/* Startup movies: the game's [PCStartup] ShowIntroMovies (found, value) ->
   whether to play them (always 0: straight to the main menu). */
int t3r_show_intro_movies(int found, int value);
// Mod texture overrides: called with a resource block (.ibt) directory once
// the engine has read and verified it, and the guest address of its path.
void t3r_ibt_directory(uint32_t dir, uint32_t path);
/* The options screen's A/V page and t3r.ini [Graphics] (src/hle/options.cpp,
   recomp.toml "Options screen"). */
void t3r_options_rows(uint32_t array);
void t3r_options_shown(void);
uint32_t t3r_option_get(uint32_t self, uint32_t option);
int t3r_option_set(uint32_t self, uint32_t option, uint32_t value);
int t3r_option_default(uint32_t option, uint32_t* value);
uint32_t t3r_option_name(uint32_t option);
void t3r_option_label(uint32_t option, uint32_t text);
void t3r_option_resolution(uint32_t width, uint32_t height);
void t3r_options_commit(void);
int t3r_options_reset_wanted(void);
uint32_t t3r_options_target(int height);
/* The player camera's field of view (src/hle/camera.cpp). */
double t3r_camera_fov(uint32_t camera, double fov, float normal, uint32_t dt_bits);
uint32_t t3r_camera_game_fov(uint32_t camera);
void t3r_camera_scripted(uint32_t camera);
/* The front end's layout and the pause screen's Options tab (src/hle/menus.cpp,
   recomp.toml "Menus"). */
int t3r_ui_config(uint32_t esp);
void t3r_pause_file(uint32_t self, uint32_t file, uint32_t section);
void t3r_pause_build(uint32_t self);
int t3r_pause_extra(uint32_t self);
void t3r_save_build(uint32_t self, uint32_t file, uint32_t section);
void t3r_save_show(uint32_t self, uint32_t state);
void t3r_save_reset(uint32_t self);
uint32_t t3r_save_button(uint32_t self, uint32_t item);
void t3r_save_update(uint32_t self);
void t3r_pause_pairs(uint32_t self, uint32_t pairs);
void t3r_pause_states(uint32_t self);
void t3r_popup_begin(uint32_t self, uint32_t section);
void t3r_popup_records(uint32_t self, uint32_t records);
uint32_t t3r_popup_rows(uint32_t self, uint32_t count);
void t3r_popup_label(uint32_t option, uint32_t text);
// In-process level travel (the original restarts the game for every level).
void t3r_travel_request(void);
void t3r_travel_tick(Ctx* c);
int t3r_restart_begin(void);
int t3r_restart_pending(void);
void t3r_resource_freed(uint32_t handle);
int t3r_resource_dead(uint32_t handle);
void t3r_resource_created(uint32_t handle);
void t3r_static_mesh_no_material(uint32_t mesh);
/* SetSectionName before the game object at 0x10F35DC4 exists: the name is
   kept (early, at the handler's call) and set once the object is created
   (replay). See recomp.toml. */
void t3r_section_name_early(Ctx* c);
void t3r_section_name_replay(Ctx* c);
int t3r_fast_load_surface(Ctx* c);
int t3r_loading_redraw_due(void);
/* The performance overlay, from the engine's frame end (src/render/overlay.cpp). */
void t3r_overlay_frame_end(Ctx* c);
/* The 3D scene's parts, for temporal anti-aliasing (src/hle/d3d8.cpp). */
void t3r_scene_begin(uint32_t scene, uint32_t options);
void t3r_scene_end(uint32_t options);
/* A light with its shadow volumes, in the light pass (src/hle/d3d8.cpp). */
void t3r_shadow_light_begin(uint32_t light);
void t3r_shadow_light_end(void);
/* Direct3D calls routed to the renderer ([render_calls], src/render/flesh/calls.cpp). */
void t3r_rc_name(Ctx* c);
void t3r_rc_name(Ctx* c);
void t3r_rc_TestCooperativeLevel(Ctx* c);
void t3r_rc_BeginScene(Ctx* c);
void t3r_rc_EndScene(Ctx* c);
void t3r_rc_Present(Ctx* c);
void t3r_rc_CreateVertexBuffer(Ctx* c);
void t3r_rc_CreateIndexBuffer(Ctx* c);
void t3r_rc_SetRenderTarget(Ctx* c);
void t3r_rc_Clear(Ctx* c);
void t3r_rc_SetTransform(Ctx* c);
void t3r_rc_GetTransform(Ctx* c);
void t3r_rc_SetViewport(Ctx* c);
void t3r_rc_GetViewport(Ctx* c);
void t3r_rc_SetRenderState(Ctx* c);
void t3r_rc_SetTexture(Ctx* c);
void t3r_rc_SetTextureStageState(Ctx* c);
void t3r_rc_DrawPrimitive(Ctx* c);
void t3r_rc_DrawIndexedPrimitive(Ctx* c);
void t3r_rc_DrawPrimitiveUP(Ctx* c);
void t3r_rc_SetVertexShaderConstant(Ctx* c);
void t3r_rc_SetPixelShaderConstant(Ctx* c);
void t3r_rc_AddRef(Ctx* c);
void t3r_rc_Release(Ctx* c);
void t3r_rc_BufferLock(Ctx* c);
void t3r_rc_BufferUnlock(Ctx* c);
void t3r_rc_TextureGetLevelDesc(Ctx* c);
void t3r_rc_TextureGetSurfaceLevel(Ctx* c);
void t3r_rc_SurfaceGetDesc(Ctx* c);
/* GetFileAttributes of <folder>\default.ini, cached ([[override]]). */
void t3r_ovr_has_default_ini(Ctx* c);
T3R_NORETURN void t3r_fatal(Ctx* c, uint32_t va, const char* what, const char* detail);
#define T3R_UNIMPL(c, va, text) t3r_fatal((c), (va), "unimplemented instruction", (text))
#define T3R_BADJUMP(c, va) t3r_fatal((c), (va), "jump/call to unrecompiled address", 0)
#define T3R_TRAP(c, va) t3r_fatal((c), (va), "int3 / trap", 0)
#define T3R_DIVZERO(c, va) t3r_fatal((c), (va), "integer divide by zero", 0)
#define T3R_UNDECODABLE(c, va) t3r_fatal((c), (va), "undecodable bytes", 0)

#ifdef __cplusplus
}
#endif
