#include "platform/memory.h"

#include <windows.h>

namespace t3r::platform {

void* Reserve(size_t size) { return VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS); }

bool Commit(void* p, size_t size) { return VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE) != nullptr; }

bool Decommit(void* p, size_t size) { return VirtualFree(p, size, MEM_DECOMMIT) != 0; }

void Release(void* p, size_t) { VirtualFree(p, 0, MEM_RELEASE); }

bool CommitAt(void* p, size_t size) {
  return VirtualAlloc(p, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == p || Commit(p, size);
}

size_t PageSize() {
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return si.dwPageSize;
}

}  // namespace t3r::platform
