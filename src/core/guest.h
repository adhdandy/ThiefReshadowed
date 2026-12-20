#pragma once
// Portable core of the guest runtime (no OS headers): the guest image's
// layout, guest address space, and dispatch from guest addresses to
// recompiled functions.
//
// Everything a platform host must provide is declared at the end of this
// file and in runtime/recomp.h ("host interface").
#include <cstddef>
#include <cstdint>

#include "runtime/recomp.h"

namespace t3r::rt {

struct GuestImage {
  uint32_t base = 0, size = 0;
  uint32_t textLo = 0, textHi = 0;
  uint32_t entry = 0;
  // TLS template
  uint32_t tlsStart = 0, tlsEnd = 0, tlsZeroFill = 0, tlsIndexVa = 0, tlsCallbacks = 0;
};

GuestImage& Image();

// The guest's 4 GB address space. On a 32-bit host guest addresses are host
// addresses and this does nothing. On a 64-bit host it reserves 4 GB (pages
// are committed as the host maps the image and allocates guest memory) and
// sets t3r_membase.
bool ReserveGuestSpace();
// Commits [va, va + size) of the guest space read/write (on a 32-bit host,
// host memory at that address).
bool CommitGuest(uint32_t va, size_t size);

// Builds the guest-address -> recompiled-function table (Image().textLo..
// textHi must be set).
void InitDispatch();
T3RFn Lookup(uint32_t va);
// The guest function whose recompiled code contains host address pc (0 if
// none), for the profiler.
uint32_t GuestFunctionForHost(uintptr_t pc);

// --- supplied by the platform host ---------------------------------------
// A call from guest code to an address that is not recompiled code: an
// import or a COM method of a host object. The guest stack (c->esp) holds the
// return address and then the arguments.
void NativeCall(Ctx* c, uint32_t target);

}  // namespace t3r::rt
