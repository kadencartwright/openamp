#include "dsp/resample.h"

#include <cmath>

namespace openamp {
namespace {
double besselI0(double x) {
  double sum = 1.0, term = 1.0;
  for (int k = 1; k < 50; ++k) {
    term *= (x / (2.0 * k)) * (x / (2.0 * k));
    sum += term;
    if (term < 1e-12 * sum) break;
  }
  return sum;
}
}  // namespace

std::vector<float> resampleOffline(const std::vector<float>& in, double srcRate, double dstRate) {
  if (in.empty() || srcRate == dstRate) return in;
  const double ratio = dstRate / srcRate;
  const std::size_t outLen = std::size_t(std::ceil(double(in.size()) * ratio));
  const double cutoff = 0.95 * std::min(1.0, ratio);  // relative to Nyquist of the slower rate
  const int halfTaps = 32;
  const double beta = 8.6;
  const double i0b = besselI0(beta);
  const double width = halfTaps / cutoff;  // in input samples
  std::vector<float> out(outLen, 0.f);
  for (std::size_t n = 0; n < outLen; ++n) {
    const double t = double(n) / ratio;  // position in input samples
    const long first = long(std::ceil(t - width));
    const long last = long(std::floor(t + width));
    double acc = 0.0;
    for (long k = first; k <= last; ++k) {
      if (k < 0 || std::size_t(k) >= in.size()) continue;
      const double x = t - double(k);
      const double r = x / width;
      if (std::fabs(r) >= 1.0) continue;
      const double w = besselI0(beta * std::sqrt(1.0 - r * r)) / i0b;
      const double arg = M_PI * x * cutoff;
      const double sinc = std::fabs(arg) < 1e-9 ? 1.0 : std::sin(arg) / arg;
      acc += double(in[std::size_t(k)]) * cutoff * sinc * w;
    }
    out[n] = float(acc);
  }
  return out;
}

}  // namespace openamp
