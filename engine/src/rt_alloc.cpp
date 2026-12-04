// Global operator new/delete replacement that counts heap allocations made by
// threads currently inside an RtScope (the audio callback). It never blocks and
// never changes allocation behaviour; it only makes violations observable.
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <new>

#include "rt.h"

namespace {
std::atomic<std::uint64_t> g_rtAllocs{0};
thread_local int t_rtDepth = 0;

inline void* allocate(std::size_t n) {
  if (t_rtDepth > 0) g_rtAllocs.fetch_add(1, std::memory_order_relaxed);
  if (n == 0) n = 1;
  void* p = std::malloc(n);
  if (!p) throw std::bad_alloc();
  return p;
}
inline void* allocateAligned(std::size_t n, std::align_val_t al) {
  if (t_rtDepth > 0) g_rtAllocs.fetch_add(1, std::memory_order_relaxed);
  const std::size_t a = static_cast<std::size_t>(al);
  const std::size_t sz = ((n + a - 1) / a) * a;
  void* p = std::aligned_alloc(a, sz ? sz : a);
  if (!p) throw std::bad_alloc();
  return p;
}
}  // namespace

namespace openamp::rtalloc {
std::uint64_t count() noexcept { return g_rtAllocs.load(std::memory_order_relaxed); }
void reset() noexcept { g_rtAllocs.store(0, std::memory_order_relaxed); }
bool inRtScope() noexcept { return t_rtDepth > 0; }
void enter() noexcept { ++t_rtDepth; }
void leave() noexcept { --t_rtDepth; }
}  // namespace openamp::rtalloc

void* operator new(std::size_t n) { return allocate(n); }
void* operator new[](std::size_t n) { return allocate(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
  try {
    return allocate(n);
  } catch (...) {
    return nullptr;
  }
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
  try {
    return allocate(n);
  } catch (...) {
    return nullptr;
  }
}
void* operator new(std::size_t n, std::align_val_t a) { return allocateAligned(n, a); }
void* operator new[](std::size_t n, std::align_val_t a) { return allocateAligned(n, a); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
