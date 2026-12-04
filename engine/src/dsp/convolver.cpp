#include "dsp/convolver.h"

#include <pffft/pffft.h>

#include <cstring>
#include <stdexcept>
#include <string>

namespace openamp {

PartitionedConvolver::~PartitionedConvolver() {
  if (setup_) pffft_destroy_setup(setup_);
}

void PartitionedConvolver::prepare(int blockSize, const float* ir, int irLength) {
  if (blockSize < 16) throw std::invalid_argument("convolver block size must be >= 16");
  const int fft = 2 * blockSize;
  if (!pffft_is_valid_size(fft, PFFFT_REAL))
    throw std::invalid_argument("convolver: unsupported block size " + std::to_string(blockSize));
  if (setup_) pffft_destroy_setup(setup_);
  setup_ = pffft_new_setup(fft, PFFFT_REAL);
  if (!setup_) throw std::runtime_error("pffft_new_setup failed");
  block_ = blockSize;
  fft_ = fft;
  parts_ = std::max(1, (irLength + blockSize - 1) / blockSize);
  kernel_.resize(std::size_t(parts_) * fft_);
  fdl_.resize(std::size_t(parts_) * fft_);
  input_.resize(fft_);
  accum_.resize(fft_);
  time_.resize(fft_);
  work_.resize(fft_);
  for (int p = 0; p < parts_; ++p) {
    time_.clear();
    const int off = p * blockSize;
    const int len = std::min(blockSize, irLength - off);
    if (len > 0) std::memcpy(time_.data(), ir + off, sizeof(float) * len);
    pffft_transform(setup_, time_.data(), kernel_.data() + std::size_t(p) * fft_, work_.data(), PFFFT_FORWARD);
  }
  reset();
}

void PartitionedConvolver::reset() noexcept {
  fdl_.clear();
  input_.clear();
  accum_.clear();
  time_.clear();
  pos_ = 0;
}

bool PartitionedConvolver::process(const float* in, float* out, int n) noexcept {
  if (n != block_ || !setup_) {
    std::memset(out, 0, sizeof(float) * std::max(0, n));
    return false;
  }
  float* x = input_.data();
  std::memmove(x, x + block_, sizeof(float) * block_);
  std::memcpy(x + block_, in, sizeof(float) * block_);
  float* slot = fdl_.data() + std::size_t(pos_) * fft_;
  pffft_transform(setup_, x, slot, work_.data(), PFFFT_FORWARD);

  std::memset(accum_.data(), 0, sizeof(float) * fft_);
  const float scale = 1.f / float(fft_);
  int idx = pos_;
  for (int p = 0; p < parts_; ++p) {
    pffft_zconvolve_accumulate(setup_, fdl_.data() + std::size_t(idx) * fft_, kernel_.data() + std::size_t(p) * fft_,
                               accum_.data(), scale);
    idx = idx == 0 ? parts_ - 1 : idx - 1;
  }
  pffft_transform(setup_, accum_.data(), time_.data(), work_.data(), PFFFT_BACKWARD);
  std::memcpy(out, time_.data() + block_, sizeof(float) * block_);
  pos_ = pos_ + 1 == parts_ ? 0 : pos_ + 1;
  return true;
}

}  // namespace openamp
