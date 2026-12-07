#include "engine.h"

#include <cstring>

#include "nodes/basic_nodes.h"

namespace openamp {

Engine::Engine(EngineConfig cfg) : cfg_(cfg), blockSize_(cfg.blockSize), graph_(*this) {
  if (cfg_.inputs < 1 || cfg_.inputs > kMaxChannels || cfg_.outputs < 1 || cfg_.outputs > kMaxChannels)
    throw std::invalid_argument("engine channel counts must be 1.." + std::to_string(kMaxChannels));
  muteGain_.prepare(cfg_.sampleRate, 20.f, 1.f);
}

Engine::~Engine() {
  delete pending_.exchange(nullptr);
  delete current_;
  retired_.drain();
}

void Engine::submit(std::unique_ptr<CompiledGraph> g) {
  pendingBlock_.store(g ? g->blockSize() : 0, std::memory_order_relaxed);  // hint only
  CompiledGraph* stale = pending_.exchange(g.release(), std::memory_order_acq_rel);
  delete stale;  // the audio thread never saw it
}

std::size_t Engine::collectGarbage() {
  const std::size_t n = retired_.drain();
  graph_.collectGarbage();
  return n;
}

// Takes the pending graph if it can run at host buffer size n. A graph that
// cannot is handed back (or retired if a newer one arrived meanwhile). The
// audio thread only dereferences a graph after owning it via exchange.
CompiledGraph* Engine::takePending(int n) noexcept {
  if (!pending_.load(std::memory_order_acquire)) return nullptr;
  CompiledGraph* g = pending_.exchange(nullptr, std::memory_order_acq_rel);
  if (!g) return nullptr;
  if (g->blockSize() > 0 && n % g->blockSize() == 0) return g;
  CompiledGraph* expected = nullptr;
  if (!pending_.compare_exchange_strong(expected, g, std::memory_order_acq_rel)) retired_.retire(g);
  return nullptr;
}

void Engine::process(const float* const* in, float* const* out, int n) noexcept {
  RtScope rt;
  ScopedNoDenormals nd;
  const std::uint64_t t0 = monotonicNanos();
  hostBlock_.store(n, std::memory_order_relaxed);
  if (tunerOn_.load(std::memory_order_relaxed)) {
    const int ch = tunerChannel_.load(std::memory_order_relaxed);
    if (ch >= 0 && ch < cfg_.inputs && in[ch]) tunerTap_.write(in[ch], n);
  }
  const float swapStep = 1.f / std::max(1.f, float(cfg_.sampleRate * cfg_.swapFadeMs * 0.001));

  // ---- graph handoff: only here, at a period boundary, and only to a graph
  // whose block divides this period, so every sub-block of the period runs
  // with the buffers of one graph.
  if (!current_) {
    if (CompiledGraph* g = takePending(n)) {
      current_ = g;
      liveGeneration_.store(g->generation());
      state_ = State::StartupMute;
      startupWait_ = std::int64_t(cfg_.sampleRate * cfg_.startupMuteMs * 0.001);
      fadeGain_ = 0.f;
    }
  } else if (current_->blockSize() <= 0 || n % current_->blockSize() != 0) {
    // Host changed its buffer size; output is silent until a fitting plan arrives.
    if (CompiledGraph* g = takePending(n)) {
      retired_.retire(current_);
      current_ = g;
      liveGeneration_.store(g->generation());
      swaps_.fetch_add(1, std::memory_order_relaxed);
      state_ = State::FadingIn;
      fadeGain_ = 0.f;
      fadeStep_ = swapStep;
    }
  } else if (state_ == State::FadingOut && fadeGain_ <= 0.f) {
    if (CompiledGraph* g = takePending(n)) {
      retired_.retire(current_);
      current_ = g;
      liveGeneration_.store(g->generation());
      swaps_.fetch_add(1, std::memory_order_relaxed);
    }
    state_ = State::FadingIn;
    fadeStep_ = swapStep;
  }

  const int block = current_ ? current_->blockSize() : 0;
  if (!current_ || block <= 0 || n % block != 0) {
    for (int c = 0; c < cfg_.outputs; ++c)
      if (out[c]) std::memset(out[c], 0, sizeof(float) * n);
    for (int c = 0; c < cfg_.inputs; ++c)
      if (in[c]) inputMeters[c].update(in[c], n);
    if (current_ || pending_.load(std::memory_order_acquire)) {
      // A plan exists but cannot serve this buffer size: ask for a rebuild.
      badBlocks_.fetch_add(1, std::memory_order_relaxed);
      requestedBlock_.store(n, std::memory_order_relaxed);
    }
    publicState_.store(current_ ? int(state_) : 0, std::memory_order_relaxed);
  } else {
    rtMidiPos_ = 0;
    for (int off = 0; off < n; off += block) runBlock(in, out, off, block);
  }
  rtMidiCount_ = 0;  // this period's MIDI is used (or dropped while no plan fits)

  const std::uint64_t dt = monotonicNanos() - t0;
  const double periodNs = 1e9 * double(n) / cfg_.sampleRate;
  const bool overran = double(dt) > periodNs;
  if (overran) misses_.fetch_add(1, std::memory_order_relaxed);
  if (current_) current_->endPeriod(overran);
  if (dt > dspNsMax_.load(std::memory_order_relaxed)) dspNsMax_.store(dt, std::memory_order_relaxed);
  dspNsSum_.fetch_add(dt, std::memory_order_relaxed);
  dspCount_.fetch_add(1, std::memory_order_relaxed);
  const double load = double(dt) / periodNs;
  const int bucket = load < 0.25 ? 0 : load < 0.5 ? 1 : load < 0.75 ? 2 : load < 0.9 ? 3 : load < 1.0 ? 4 : 5;
  hist_[bucket].fetch_add(1, std::memory_order_relaxed);
  callbacks_.fetch_add(1, std::memory_order_relaxed);
  frames_.fetch_add(std::uint64_t(n), std::memory_order_relaxed);
}

void Engine::runBlock(const float* const* in, float* const* out, int off, int n) noexcept {
  // current_ is non-null and its block size is n (checked by process()).
  if (state_ == State::Running && pending_.load(std::memory_order_acquire) != nullptr) {
    // Fade out only for a plan that will fit this host period (hint; a stale
    // value costs at most one extra fade). The swap itself happens at the
    // next period boundary in process(), once the fade has reached zero.
    const int pb = pendingBlock_.load(std::memory_order_relaxed);
    const int host = hostBlock_.load(std::memory_order_relaxed);
    if (pb > 0 && host % pb == 0) {
      state_ = State::FadingOut;
      fadeStep_ = -1.f / std::max(1.f, float(cfg_.sampleRate * cfg_.swapFadeMs * 0.001));
    }
  }

  for (int c = 0; c < cfg_.inputs; ++c)
    if (in[c]) inputMeters[c].update(in[c] + off, n);

  for (int c = 0; c < cfg_.inputs; ++c) {
    float* dst = current_->inputChannel(c);
    if (!dst) continue;
    if (in[c])
      std::memcpy(dst, in[c] + off, sizeof(float) * n);
    else
      std::memset(dst, 0, sizeof(float) * n);
  }
  // This sub-block's share of the period's MIDI, frames made block-relative.
  int nm = 0;
  while (rtMidiPos_ < rtMidiCount_ && rtMidi_[std::size_t(rtMidiPos_)].frame < std::uint32_t(off + n)) {
    MidiEvent e = rtMidi_[std::size_t(rtMidiPos_++)];
    e.frame = e.frame >= std::uint32_t(off) ? e.frame - std::uint32_t(off) : 0;
    rtBlockMidi_[std::size_t(nm++)] = e;
  }
  current_->process(n, rtBlockMidi_.data(), nm);

  if (state_ == State::StartupMute) {
    startupWait_ -= n;
    if (startupWait_ <= 0) {
      state_ = State::FadingIn;
      fadeStep_ = 1.f / std::max(1.f, float(cfg_.sampleRate * cfg_.startupFadeMs * 0.001));
    }
  }
  muteGain_.setTarget(masterMute.load(std::memory_order_relaxed) || tunerMute_.load(std::memory_order_relaxed) ? 0.f : 1.f);

  float g = fadeGain_;
  for (int c = 0; c < cfg_.outputs; ++c) {
    if (!out[c]) continue;
    const float* src = current_->outputChannel(c);
    float* dst = out[c] + off;
    if (!src) {
      std::memset(dst, 0, sizeof(float) * n);
      continue;
    }
    std::memcpy(dst, src, sizeof(float) * n);
  }
  for (int i = 0; i < n; ++i) {
    if (state_ == State::FadingIn || state_ == State::FadingOut) g = std::clamp(g + fadeStep_, 0.f, 1.f);
    const float m = muteGain_.next();
    const float gain = (state_ == State::StartupMute ? 0.f : g) * m;
    for (int c = 0; c < cfg_.outputs; ++c)
      if (out[c]) out[c][off + i] *= gain;
  }
  fadeGain_ = g;
  for (int c = 0; c < cfg_.outputs; ++c)
    if (out[c]) outputMeters[c].update(out[c] + off, n);

  if (state_ == State::FadingIn && fadeGain_ >= 1.f) state_ = State::Running;
  // FadingOut at zero gain stays silent until process() swaps at the next period.
  publicState_.store(int(state_), std::memory_order_relaxed);
}

Engine::Telemetry Engine::telemetry() noexcept {
  Telemetry t{};
  t.callbacks = callbacks_.load();
  t.frames = frames_.load();
  t.xruns = xruns_.load();
  t.deadlineMisses = misses_.load();
  t.rtAllocs = rtalloc::count();
  t.swaps = swaps_.load();
  t.badBlocks = badBlocks_.load();
  t.generation = liveGeneration_.load();
  t.sampleRate = cfg_.sampleRate;
  t.blockSize = blockSize_.load();
  t.hostBlock = hostBlock_.load();
  const std::uint64_t cnt = dspCount_.exchange(0), sum = dspNsSum_.exchange(0), mx = dspNsMax_.exchange(0);
  const int hb = t.hostBlock > 0 ? t.hostBlock : t.blockSize;
  t.periodUs = 1e6 * double(hb) / cfg_.sampleRate;
  t.dspAvgUs = cnt ? double(sum) / double(cnt) / 1000.0 : 0.0;
  t.dspMaxUs = double(mx) / 1000.0;
  t.loadAvgPct = t.periodUs > 0 ? 100.0 * t.dspAvgUs / t.periodUs : 0.0;
  t.loadMaxPct = t.periodUs > 0 ? 100.0 * t.dspMaxUs / t.periodUs : 0.0;
  for (int i = 0; i < 6; ++i) t.loadHistogram[i] = hist_[i].load();
  static const char* names[] = {"empty", "startup-mute", "fading-in", "running", "fading-out"};
  t.state = names[std::clamp(publicState_.load(), 0, 4)];
  return t;
}

json Engine::telemetryJson(bool includeMeters) {
  const Telemetry t = telemetry();
  json j{{"callbacks", t.callbacks},
         {"frames", t.frames},
         {"xruns", t.xruns},
         {"deadline_misses", t.deadlineMisses},
         {"rt_allocations", t.rtAllocs},
         {"graph_swaps", t.swaps},
         {"bad_block_sizes", t.badBlocks},
         {"generation", t.generation},
         {"sample_rate", t.sampleRate},
         {"block_size", t.blockSize},
         {"host_block", t.hostBlock},
         {"period_us", t.periodUs},
         {"dsp_avg_us", t.dspAvgUs},
         {"dsp_max_us", t.dspMaxUs},
         {"load_avg_pct", t.loadAvgPct},
         {"load_max_pct", t.loadMaxPct},
         {"load_histogram", t.loadHistogram},
         {"state", t.state},
         {"muted", masterMute.load()}};
  if (tunerOn()) j["tuner"] = tunerJson();
  if (includeMeters) {
    json in = json::array(), out = json::array();
    for (int c = 0; c < cfg_.inputs; ++c)
      in.push_back(json{{"peak", inputMeters[c].takePeak()}, {"clips", inputMeters[c].takeClips()}});
    for (int c = 0; c < cfg_.outputs; ++c)
      out.push_back(json{{"peak", outputMeters[c].takePeak()}, {"clips", outputMeters[c].takeClips()}});
    j["inputs"] = in;
    j["outputs"] = out;
    // Per-node output peaks, plus pre-safety-clip overs on the output node.
    json nodes = json::object();
    std::uint64_t nonFinite = 0;
    for (const auto& node : graph_.nodes()) {
      json peaks = json::array();
      for (int c = 0; c < node->numOutputs(); ++c) peaks.push_back(node->outMeters[c].takePeak());
      json entry{{"peaks", peaks}};
      {
        auto& d = node->dsp;
        const std::uint64_t calls = d.calls.exchange(0), sum = d.nsSum.exchange(0), mx = d.nsMax.exchange(0);
        entry["dsp_avg_us"] = calls ? double(sum) / double(calls) / 1000.0 : 0.0;
        entry["dsp_max_us"] = double(mx) / 1000.0;
        entry["dsp_peak_us"] = double(d.nsPeak.load()) / 1000.0;
        entry["overruns"] = d.overruns.load();
      }
      if (const float gr = node->takeGainReductionDb(); gr >= 0.f) entry["gr_db"] = gr;
      if (const auto nf = node->nonFinite.load(std::memory_order_relaxed)) {
        entry["non_finite"] = nf;
        nonFinite += nf;
      }
      if (auto* o = dynamic_cast<OutputNode*>(node.get())) {
        json overs = json::array();
        for (int c = 0; c < o->numInputs(); ++c) overs.push_back(o->preClip[c].takeClips());
        entry["overs"] = overs;
        j["output_overs"] = overs;
      }
      nodes[node->id()] = entry;
    }
    j["nodes"] = nodes;
    j["non_finite"] = nonFinite;
  }
  return j;
}

void Engine::setTuner(bool on, int channel, bool mute) noexcept {
  tunerChannel_.store(std::clamp(channel, 0, std::max(0, cfg_.inputs - 1)), std::memory_order_relaxed);
  if (on && !tunerOn_.load()) {
    // Only what is played from now on counts (the tap still holds the last
    // session's audio; the audio thread may be writing, so it isn't reset).
    tunerSince_.store(tunerTap_.written(), std::memory_order_relaxed);
    tunerResetPending_.store(true);
  }
  tunerMute_.store(on && mute, std::memory_order_relaxed);
  tunerOn_.store(on, std::memory_order_relaxed);
}

json Engine::tunerJson() {
  if (!tunerOn()) return nullptr;
  if (pitchRate_ != cfg_.sampleRate) {
    // Above 48 kHz the analysis runs on a decimated copy: guitar pitch needs no
    // more, and YIN's cost grows with the square of the rate.
    pitchDecim_ = std::max(1, int(std::lround(cfg_.sampleRate / 48000.0)));
    pitch_.prepare(cfg_.sampleRate / pitchDecim_);
    pitchBuf_.assign(std::size_t(pitch_.needed()), 0.f);
    tapBuf_.assign(pitchBuf_.size() * std::size_t(pitchDecim_), 0.f);
    pitchRate_ = cfg_.sampleRate;
    lastTuner_ = nullptr;
  }
  if (tunerResetPending_.exchange(false)) {
    smooth_.reset();
    lastTuner_ = nullptr;
  }
  // At most one analysis per 50 ms of new audio (telemetry asks ~30x a second;
  // this runs on the control thread, so it is kept to ~1-2 ms a go).
  const std::uint64_t frames = frames_.load(std::memory_order_relaxed);
  if (!lastTuner_.is_null() && frames - lastTunerFrames_ < std::uint64_t(cfg_.sampleRate * 0.05)) return lastTuner_;
  lastTunerFrames_ = frames;
  json t{{"channel", tunerChannel_.load()}, {"muting", tunerMute_.load()}};
  if (!tunerTap_.readLatest(tapBuf_.data(), int(tapBuf_.size()), tunerSince_.load(std::memory_order_relaxed))) {
    t["hz"] = 0.0;
    t["level_db"] = -120.0;
    return lastTuner_ = t;
  }
  for (std::size_t i = 0; i < pitchBuf_.size(); ++i) {  // box-filter decimation
    float acc = 0.f;
    for (int k = 0; k < pitchDecim_; ++k) acc += tapBuf_[i * std::size_t(pitchDecim_) + std::size_t(k)];
    pitchBuf_[i] = acc / float(pitchDecim_);
  }
  Pitch p = pitch_.detect(pitchBuf_.data(), int(pitchBuf_.size()));
  p.hz = smooth_.push(p.hz);
  t["hz"] = p.hz;
  t["clarity"] = p.clarity;
  t["level_db"] = p.levelDb;
  if (p.hz > 0.f) {
    const NoteReading r = nearestNote(p.hz);
    t["note"] = r.name;
    t["octave"] = r.octave;
    t["cents"] = r.cents;
  }
  return lastTuner_ = t;
}

}  // namespace openamp
