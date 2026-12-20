#include "core/parallel.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace t3r {
namespace {

// One job at a time; the caller works on it too. Workers are started on
// first use and live as long as the process.
class Pool {
 public:
  Pool() {
    const unsigned n = std::max(1u, std::thread::hardware_concurrency()) - 1;
    for (unsigned i = 0; i < n; ++i) std::thread([this] { Work(); }).detach();
    workers_ = n;
  }

  void Run(size_t count, const std::function<void(size_t)>& fn) {
    std::lock_guard<std::mutex> one(jobLock_);
    {
      std::lock_guard<std::mutex> l(m_);
      fn_ = &fn;
      count_ = count;
      next_ = 0;
      busy_ = workers_;
      ++generation_;
    }
    cv_.notify_all();
    Drain(fn, count);
    std::unique_lock<std::mutex> l(m_);
    done_.wait(l, [this] { return busy_ == 0; });
    fn_ = nullptr;
  }

  unsigned Workers() const { return workers_; }

 private:
  void Drain(const std::function<void(size_t)>& fn, size_t count) {
    for (size_t i; (i = next_.fetch_add(1)) < count;) fn(i);
  }

  void Work() {
    uint64_t seen = 0;
    for (;;) {
      const std::function<void(size_t)>* fn;
      size_t count;
      {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [&] { return generation_ != seen; });
        seen = generation_;
        fn = fn_;
        count = count_;
      }
      Drain(*fn, count);
      std::lock_guard<std::mutex> l(m_);
      if (--busy_ == 0) done_.notify_one();
    }
  }

  std::mutex jobLock_, m_;
  std::condition_variable cv_, done_;
  const std::function<void(size_t)>* fn_ = nullptr;
  size_t count_ = 0;
  std::atomic<size_t> next_{0};
  unsigned busy_ = 0, workers_ = 0;
  uint64_t generation_ = 0;
};

}  // namespace

void ParallelFor(size_t count, const std::function<void(size_t)>& fn) {
  static Pool* pool = new Pool;  // never destroyed: workers outlive static destruction
  if (count < 2 || pool->Workers() == 0) {
    for (size_t i = 0; i < count; ++i) fn(i);
    return;
  }
  pool->Run(count, fn);
}

}  // namespace t3r
