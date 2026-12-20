// Instruction helpers the generated code calls: string instructions, CPUID,
// RDTSC and the x87 operations that are not inline (portable).

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>

#if defined(_M_IX86) || defined(_M_X64)
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#include <x86intrin.h>
#endif

#include "runtime/recomp.h"

extern "C" void t3r_rep_movsd(Ctx* c) {
  uint32_t n = c->ecx;
  if (!n) return;
  if (!c->df) {
    memmove(T3R_PTR(c->edi), T3R_PTR(c->esi), static_cast<size_t>(n) * 4);
    c->esi += n * 4;
    c->edi += n * 4;
  } else {
    for (; n; --n, c->esi -= 4, c->edi -= 4) W32(c->edi, R32(c->esi));
  }
  c->ecx = 0;
}

extern "C" void t3r_rep_movsb(Ctx* c) {
  uint32_t n = c->ecx;
  if (!n) return;
  if (!c->df) {
    // Byte-wise forward copy semantics (overlap replicates bytes), as rep movsb.
    if (c->edi > c->esi && c->edi < c->esi + n) {
      for (; n; --n) W8(c->edi++, R8(c->esi++));
    } else {
      memcpy(T3R_PTR(c->edi), T3R_PTR(c->esi), n);
      c->esi += n;
      c->edi += n;
    }
  } else {
    for (; n; --n, --c->esi, --c->edi) W8(c->edi, R8(c->esi));
  }
  c->ecx = 0;
}

extern "C" void t3r_rep_stosd(Ctx* c) {
  uint32_t n = c->ecx;
  if (!n) return;
  if (!c->df) {
    if (c->eax == 0) {
      memset(T3R_PTR(c->edi), 0, static_cast<size_t>(n) * 4);
      c->edi += n * 4;
    } else {
      for (; n; --n, c->edi += 4) W32(c->edi, c->eax);
    }
  } else {
    for (; n; --n, c->edi -= 4) W32(c->edi, c->eax);
  }
  c->ecx = 0;
}

extern "C" void t3r_rep_stosb(Ctx* c) {
  uint32_t n = c->ecx;
  if (!n) return;
  if (!c->df) {
    memset(T3R_PTR(c->edi), static_cast<uint8_t>(c->eax), n);
    c->edi += n;
  } else {
    for (; n; --n, --c->edi) W8(c->edi, c->eax);
  }
  c->ecx = 0;
}

// The time-stamp counter: the CPU's own on x86, a nanosecond clock elsewhere
// (the game calibrates its cycle rate against wall time at startup).
extern "C" uint64_t t3r_rdtsc(void) {
#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
  return __rdtsc();
#else
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
#endif
}

extern "C" void t3r_cpuid(Ctx* c) {
  // Report a plain x87 CPU (no MMX/SSE/3DNow!) so the game, Havok and D3DX
  // select their x87 code paths, which are the ones the recompiler lifts.
  switch (c->eax) {
    case 0:
      c->eax = 1;
      c->ebx = 0x756E6547;  // "GenuineIntel"
      c->edx = 0x49656E69;
      c->ecx = 0x6C65746E;
      break;
    case 1:
      c->eax = 0x00000695;  // family 6 model 9 (Pentium M era)
      c->ebx = 0;
      c->ecx = 0;
      c->edx = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15);  // FPU TSC CX8 CMOV
      break;
    case 0x80000000:
      c->eax = 0x80000000;  // no extended leaves -> no 3DNow!
      c->ebx = c->ecx = c->edx = 0;
      break;
    default:
      c->eax = c->ebx = c->ecx = c->edx = 0;
  }
}

// ---- x87 helpers ---------------------------------------------------------
static double RoundByControl(uint32_t cw, double v) {
  switch ((cw >> 10) & 3) {
    case 0: return std::nearbyint(v);  // host default rounding: nearest-even
    case 1: return std::floor(v);
    case 2: return std::ceil(v);
    default: return std::trunc(v);
  }
}

extern "C" double t3r_fround(Ctx* c, double v) { return RoundByControl(c->fcw, v); }

extern "C" double t3r_fsqrt(double v) { return std::sqrt(v); }

extern "C" int16_t t3r_fist16(Ctx* c, double v) {
  double r = RoundByControl(c->fcw, v);
  return (r >= -32768.0 && r <= 32767.0) ? static_cast<int16_t>(r) : INT16_MIN;
}

extern "C" int32_t t3r_fist32(Ctx* c, double v) {
  double r = RoundByControl(c->fcw, v);
  return (r >= -2147483648.0 && r <= 2147483647.0) ? static_cast<int32_t>(r) : INT32_MIN;
}

extern "C" int64_t t3r_fist64(Ctx* c, double v) {
  double r = RoundByControl(c->fcw, v);
  return (r >= -9223372036854775808.0 && r < 9223372036854775808.0) ? static_cast<int64_t>(r)
                                                                     : INT64_MIN;
}

// _ftol2 (0x10D20E3C, [[override]] in recomp.toml): ST(0) truncated towards
// zero into edx:eax and popped; NaN and out of range give the x87 "integer
// indefinite", as the original's fistp does.
// Calls the recompiler sees are inlined (t3r_ftrunc64); this serves calls
// through a pointer and from native code.
extern "C" void t3r_ovr_ftol2(Ctx* c) {
  const double v = ST(0);
  FPOP();
  const int64_t r = t3r_ftrunc64(v);
  c->eax = static_cast<uint32_t>(r);
  c->edx = static_cast<uint32_t>(static_cast<uint64_t>(r) >> 32);
  c->esp += 4u;  // ret
}

extern "C" void t3r_fxam(Ctx* c) {
  double v = ST(0);
  uint32_t s = c->fsw & ~0x4700u;
  if (std::signbit(v)) s |= 0x0200u;  // C1 = sign
  if (std::isnan(v)) s |= 0x0100u;
  else if (std::isinf(v)) s |= 0x0500u;
  else if (v == 0.0) s |= 0x4000u;
  else s |= 0x0400u;  // normal
  c->fsw = s;
}

extern "C" void t3r_fninit(Ctx* c) {
  c->fcw = 0x037F;
  c->fsw = 0;
  c->ftop = 0;
}

extern "C" void t3r_fnstenv(Ctx* c, uint32_t a) {
  W32(a + 0, c->fcw | 0xFFFF0000u);
  W32(a + 4, FSW() | 0xFFFF0000u);
  W32(a + 8, 0xFFFFFFFFu);
  for (uint32_t i = 12; i < 28; i += 4) W32(a + i, 0);
  c->fcw |= 0x3F;  // fnstenv masks all exceptions
}

extern "C" void t3r_fldenv(Ctx* c, uint32_t a) {
  c->fcw = R16(a);
  c->fsw = R16(a + 4);
  c->ftop = (c->fsw >> 11) & 7;
}

extern "C" double t3r_read_f80(uint32_t a) {
  uint64_t mant = R64(a);
  uint16_t se = R16(a + 8);
  int exp = se & 0x7FFF;
  double sign = (se & 0x8000) ? -1.0 : 1.0;
  if (exp == 0 && mant == 0) return sign * 0.0;
  if (exp == 0x7FFF) return (mant << 1) ? NAN : sign * INFINITY;
  return sign * std::ldexp(static_cast<double>(mant), exp - 16383 - 63);
}

extern "C" void t3r_write_f80(uint32_t a, double v) {
  uint16_t se = std::signbit(v) ? 0x8000 : 0;
  uint64_t mant = 0;
  if (std::isnan(v)) {
    se |= 0x7FFF;
    mant = 0xC000000000000000ull;
  } else if (std::isinf(v)) {
    se |= 0x7FFF;
    mant = 0x8000000000000000ull;
  } else if (v != 0.0) {
    int e;
    double m = std::frexp(std::fabs(v), &e);  // m in [0.5, 1)
    mant = static_cast<uint64_t>(std::ldexp(m, 64));
    se |= static_cast<uint16_t>(e - 1 + 16383);
  }
  W64(a, mant);
  W16(a + 8, se);
}
