#pragma once
// Runs fn(0) .. fn(count - 1) on all cores (portable; a small pool of
// standard threads). Returns when every call has. Calls must be independent.
#include <cstddef>
#include <functional>

namespace t3r {
void ParallelFor(size_t count, const std::function<void(size_t)>& fn);
}
