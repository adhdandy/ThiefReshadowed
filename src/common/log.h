#pragma once
// The log file, t3r.log (portable).

namespace t3r::log {

// Opens (truncates) the log file. Safe to call more than once; later calls are ignored.
void Open(const wchar_t* path);
void Write(const char* fmt, ...);
void Close();

}  // namespace t3r::log

#define T3R_LOG(...) ::t3r::log::Write(__VA_ARGS__)
