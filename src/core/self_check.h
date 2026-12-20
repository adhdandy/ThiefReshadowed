#pragma once
// What can run on a target without a platform host: the guest address space,
// the dispatch table over the whole recompiled game, the instruction helpers
// and the DXT codec. Run by t3r_portable_check and by the Android app.

namespace t3r {

// Runs every check, handing each report line (no newline) to sink.
// Returns the number of checks that failed.
int RunSelfCheck(void (*sink)(const char* line));

}  // namespace t3r
