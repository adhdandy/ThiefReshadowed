// t3r_portable_check: built for targets without a platform host. Links the
// whole recompiled game with the portable core and runs the self-check
// (self_check.h) on the target.

#include <cstdio>

#include "core/self_check.h"

int main() {
  return t3r::RunSelfCheck([](const char* line) { std::printf("%s\n", line), std::fflush(stdout); }) ? 1 : 0;
}
