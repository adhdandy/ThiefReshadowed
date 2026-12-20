#pragma once
// Virtual memory (one implementation per OS family: memory_win32.cpp,
// memory_posix.cpp).
#include <cstddef>

namespace t3r::platform {

// Reserves size bytes of address space, inaccessible; null on failure.
void* Reserve(size_t size);
// Makes [p, p + size) of a reservation readable and writable (zero-filled).
bool Commit(void* p, size_t size);
// Returns [p, p + size) of a reservation to reserved (contents dropped).
bool Decommit(void* p, size_t size);
void Release(void* p, size_t size);
// Makes [p, p + size) readable and writable at exactly that address, reserving
// it first if nothing is mapped there; false if it is taken.
bool CommitAt(void* p, size_t size);
size_t PageSize();

}  // namespace t3r::platform
