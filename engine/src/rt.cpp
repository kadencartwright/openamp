#include "rt.h"

#include <cstdlib>
#include <cstring>
#include <new>

#if defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#endif

namespace openamp {

ScopedNoDenormals::ScopedNoDenormals() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  saved_ = _mm_getcsr();
  _mm_setcsr(unsigned(saved_) | 0x8040);  // FTZ | DAZ
#elif defined(__aarch64__)
  std::uintptr_t fpcr;
  asm volatile("mrs %0, fpcr" : "=r"(fpcr));
  saved_ = fpcr;
  asm volatile("msr fpcr, %0" ::"r"(fpcr | (1ull << 24)));  // FZ
#endif
}

ScopedNoDenormals::~ScopedNoDenormals() {
#if defined(__x86_64__) || defined(__i386__)
  _mm_setcsr(unsigned(saved_));
#elif defined(__aarch64__)
  asm volatile("msr fpcr, %0" ::"r"(saved_));
#endif
}

void AlignedBuffer::resize(std::size_t n) {
  if (n == 0) {
    data_.reset();
    size_ = 0;
    return;
  }
  const std::size_t bytes = ((n * sizeof(float) + 63) / 64) * 64;
  void* p = std::aligned_alloc(64, bytes);
  if (!p) throw std::bad_alloc();
  std::memset(p, 0, bytes);
  data_.reset(static_cast<float*>(p));
  size_ = n;
}

void AlignedBuffer::Free::operator()(float* p) const noexcept { std::free(p); }

}  // namespace openamp
