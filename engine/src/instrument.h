// Shared by the instrument blocks: which MIDI an instrument answers to (its
// channel, key range and transpose, so instruments can be split across the
// keyboard or layered), and a small MIDI parser for native synths.
#pragma once
#include <array>
#include <cstdint>

#include "node.h"

namespace openamp {

// The zone params an instrument appends to its own: Channel (omni or 1-16),
// Lowest / Highest key and Transpose (semitones).
class MidiZone {
 public:
  static constexpr int kParams = 4;
  static void addParams(std::vector<ParamDesc>& ps);
  // `first` is the index of the first zone param in the node.
  explicit MidiZone(int first = -1) noexcept : first_(first) { held_.fill(-1); }
  void setFirstParam(int first) noexcept { first_ = first; }

  // Keeps what this instrument plays, moved by Transpose. A note-off always
  // reaches the key its note-on became (even if Transpose or the range changed
  // in between); note-offs for notes it never started are dropped. Program
  // changes and system messages are dropped; other channel messages pass.
  // Returns how many events were written to `out` (at most `cap`).
  int filter(const Node& n, const MidiEvent* in, int count, MidiEvent* out, int cap) noexcept;
  // Note-offs for everything still held, then Sustain off and All notes off on
  // every channel, at `frame` (up to 16 * 2 + held notes events).
  int releaseAll(MidiEvent* out, int cap, std::uint32_t frame = 0) noexcept;

 private:
  int first_;
  std::array<std::int8_t, 16 * 128> held_{};  // channel*128 + played key -> sounding key, or -1
};

}  // namespace openamp
