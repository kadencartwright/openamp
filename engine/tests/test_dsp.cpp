#include "dsp/biquad.h"
#include "dsp/convolver.h"
#include "dsp/resample.h"
#include "helpers.h"

using namespace openamp;

static std::vector<float> directConvolve(const std::vector<float>& x, const std::vector<float>& h) {
  std::vector<float> y(x.size(), 0.f);
  for (std::size_t n = 0; n < x.size(); ++n) {
    double acc = 0;
    for (std::size_t k = 0; k < h.size() && k <= n; ++k) acc += double(h[k]) * x[n - k];
    y[n] = float(acc);
  }
  return y;
}

TEST_CASE("Partitioned convolver matches direct convolution with zero latency") {
  std::uint32_t r = 1;
  auto rnd = [&] { r = r * 1664525u + 1013904223u; return float(r >> 8) / float(1u << 24) - 0.5f; };
  for (int block : {16, 32, 48, 64, 128}) {
    for (int irLen : {1, 7, 64, 100, 1000, 2400}) {
      std::vector<float> h(irLen), x(block * 40);
      for (auto& v : h) v = rnd();
      for (auto& v : x) v = rnd();
      PartitionedConvolver conv;
      conv.prepare(block, h.data(), irLen);
      std::vector<float> y(x.size());
      for (std::size_t p = 0; p < x.size(); p += block) {
        RtScope rt;
        CHECK(conv.process(x.data() + p, y.data() + p, block));
      }
      const auto ref = directConvolve(x, h);
      float err = 0;
      for (std::size_t i = 0; i < y.size(); ++i) err = std::max(err, std::fabs(y[i] - ref[i]));
      CAPTURE(block);
      CAPTURE(irLen);
      CHECK(err < 1e-4f * std::max(1.f, std::sqrt(float(irLen))));
    }
  }
}

TEST_CASE("Convolver rejects mismatched block sizes by silencing") {
  std::vector<float> h(10, 0.1f), x(32, 1.f), y(32, 7.f);
  PartitionedConvolver conv;
  conv.prepare(64, h.data(), 10);
  CHECK_FALSE(conv.process(x.data(), y.data(), 32));
  CHECK(test::peak(y) == 0.f);
}

TEST_CASE("Offline resampler preserves a sine's amplitude and length ratio") {
  auto s = synthSine(44100, 1.0, 1000, 0.5f);
  auto r = resampleOffline(s, 44100, 48000);
  CHECK(std::abs(double(r.size()) - 48000.0) <= 1.0);
  const double amp = test::rms(r, 2000, r.size() - 2000) * std::sqrt(2.0);
  CHECK(amp == doctest::Approx(0.5).epsilon(0.01));
}

TEST_CASE("Biquad low-pass attenuates above cutoff") {
  Biquad b;
  b.c = BiquadCoeffs::make(BiquadCoeffs::Type::LowPass, 48000, 1000, 0.7071, 0);
  auto lo = synthSine(48000, 0.5, 100, 1.f), hi = synthSine(48000, 0.5, 10000, 1.f);
  for (auto& v : lo) v = b.tick(v);
  b.reset();
  for (auto& v : hi) v = b.tick(v);
  CHECK(test::rms(lo, 4800) > 0.69);
  CHECK(test::rms(hi, 4800) < 0.01);
}
