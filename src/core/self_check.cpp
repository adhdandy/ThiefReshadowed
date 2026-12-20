// The portable self-check (see self_check.h).

#include "core/self_check.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/dxt.h"
#include "core/guest.h"

namespace t3r {
namespace {
void (*g_sink)(const char*) = nullptr;
int g_failed = 0;

void Print(const char* fmt, ...) {
  char line[256];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(line, sizeof line, fmt, args);
  va_end(args);
  size_t n = std::strlen(line);
  if (n && line[n - 1] == '\n') line[n - 1] = 0;
  g_sink(line);
}

void Check(bool ok, const char* what) {
  Print("%s: %s\n", ok ? "ok  " : "FAIL", what);
  g_failed += !ok;
}
}  // namespace

int RunSelfCheck(void (*sink)(const char* line)) {
  g_sink = sink;
  g_failed = 0;
  using namespace t3r::rt;
  Print("ThiefReshadowed portable check (%zu-bit pointers)\n", sizeof(void*) * 8);
  Check(ReserveGuestSpace(), "reserve the guest address space");

  GuestImage& im = Image();
  im.textLo = UINT32_MAX;
  for (unsigned i = 0; i < t3r_function_count; ++i) {
    im.textLo = std::min(im.textLo, t3r_functions[i].va);
    im.textHi = std::max(im.textHi, t3r_functions[i].va + 1);
  }
  InitDispatch();
  bool all = t3r_function_count > 0;
  for (unsigned i = 0; i < t3r_function_count; ++i) all &= Lookup(t3r_functions[i].va) == t3r_functions[i].fn;
  Print("      %u recompiled functions, %08X..%08X\n", t3r_function_count, im.textLo, im.textHi);
  Check(all, "dispatch finds every recompiled function");

  // Guest memory at the game's own addresses (the image's data section).
  constexpr uint32_t kVa = 0x10F00000u;
  Check(CommitGuest(kVa, 0x10000), "commit guest memory");
  Ctx c{};
  c.fcw = 0x027F;
  for (uint32_t i = 0; i < 64; ++i) W8(kVa + i, i);
  c.esi = kVa, c.edi = kVa + 0x100, c.ecx = 16;
  t3r_rep_movsd(&c);
  Check(std::memcmp(T3R_PTR(kVa), T3R_PTR(kVa + 0x100), 64) == 0 && c.ecx == 0 && c.edi == kVa + 0x140,
        "rep movsd through guest memory");
  WF64(kVa + 0x200, 2.5);
  Check(t3r_fist32(&c, RF64(kVa + 0x200)) == 2, "fist (round to nearest even)");
  t3r_write_f80(kVa + 0x300, -1234.5);
  Check(t3r_read_f80(kVa + 0x300) == -1234.5, "80-bit float store and load");

  // DXT round trip of a gradient.
  std::vector<uint8_t> bgra(64 * 64 * 4), dxt(64 * 64), back(64 * 64 * 4);
  for (int i = 0; i < 64 * 64; ++i) {
    bgra[i * 4 + 0] = static_cast<uint8_t>(i % 64 * 4);
    bgra[i * 4 + 1] = static_cast<uint8_t>(i / 64 * 4);
    bgra[i * 4 + 2] = 128;
    bgra[i * 4 + 3] = static_cast<uint8_t>(i % 64 * 4);
  }
  t3r::dxt::Compress(bgra.data(), 256, true, 64, 64, t3r::dxt::kDXT5, dxt.data(), 256);
  t3r::dxt::Decompress(dxt.data(), 256, t3r::dxt::kDXT5, 64, 64, true, back.data(), 256);
  int worst = 0;
  for (size_t i = 0; i < bgra.size(); ++i) worst = std::max(worst, std::abs(bgra[i] - back[i]));
  Print("      DXT5 largest channel error %d\n", worst);
  Check(worst <= 12, "DXT5 compress and decompress");

  Print("%s\n", g_failed ? "FAILED" : "all passed");
  return g_failed;
}

}  // namespace t3r

