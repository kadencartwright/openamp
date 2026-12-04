// Uniformly partitioned overlap-save FFT convolution (zero added latency when the
// host block equals the partition size). Built on pffft (BSD-like licence).
#pragma once

#include <vector>

#include "rt.h"

struct PFFFT_Setup;

namespace openamp {

class PartitionedConvolver {
 public:
  PartitionedConvolver() = default;
  ~PartitionedConvolver();
  PartitionedConvolver(const PartitionedConvolver&) = delete;
  PartitionedConvolver& operator=(const PartitionedConvolver&) = delete;

  // non-RT. blockSize must be >= 16 and give a pffft-valid 2*blockSize.
  void prepare(int blockSize, const float* ir, int irLength);
  void reset() noexcept;

  // RT. n must equal blockSize (the engine guarantees fixed internal blocks);
  // otherwise the output is silenced and false is returned.
  bool process(const float* in, float* out, int n) noexcept;

  int blockSize() const noexcept { return block_; }
  int partitions() const noexcept { return parts_; }

 private:
  PFFFT_Setup* setup_ = nullptr;
  int block_ = 0, fft_ = 0, parts_ = 0, pos_ = 0;
  AlignedBuffer kernel_;  // parts_ * fft_
  AlignedBuffer fdl_;     // parts_ * fft_ (frequency-domain delay line)
  AlignedBuffer input_;   // fft_
  AlignedBuffer accum_;   // fft_
  AlignedBuffer time_;    // fft_
  AlignedBuffer work_;    // fft_
};

}  // namespace openamp
