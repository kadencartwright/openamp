#include "instrument.h"

#include <algorithm>
#include <cmath>

namespace openamp {

void MidiZone::addParams(std::vector<ParamDesc>& ps) {
  std::vector<std::string> ch{"omni"};
  for (int c = 1; c <= 16; ++c) ch.push_back(std::to_string(c));
  ps.push_back(ParamDesc::choice("midi_channel", "MIDI channel", ch, 0));
  ps.push_back(ParamDesc::cont("key_low", "Lowest key", "note", 0.f, 127.f, 0.f));
  ps.push_back(ParamDesc::cont("key_high", "Highest key", "note", 0.f, 127.f, 127.f));
  ps.push_back(ParamDesc::cont("transpose", "Transpose", "st", -48.f, 48.f, 0.f));
}

int MidiZone::filter(const Node& n, const MidiEvent* in, int count, MidiEvent* out, int cap) noexcept {
  int chSel = 0, lo = 0, hi = 127, tr = 0;
  if (first_ >= 0) {
    chSel = int(std::lround(n.param(first_)));
    lo = int(std::lround(n.param(first_ + 1)));
    hi = int(std::lround(n.param(first_ + 2)));
    tr = int(std::lround(n.param(first_ + 3)));
  }
  int k = 0;
  for (int i = 0; i < count && k < cap; ++i) {
    MidiEvent e = in[i];
    if (e.size < 1) continue;
    const std::uint8_t status = e.data[0];
    if (status < 0x80 || status >= 0xF0) continue;  // running status / system: not ours
    const int type = status & 0xF0, ch = status & 0x0F;
    if (chSel > 0 && ch != chSel - 1) continue;
    std::int8_t* held = &held_[std::size_t(ch) * 128];
    if (type == 0x90 && e.size >= 3 && e.data[2] > 0) {
      const int key = e.data[1] & 0x7F;
      if (key < lo || key > hi) continue;
      const int sound = key + tr;
      if (sound < 0 || sound > 127) continue;
      if (held[key] >= 0) {  // retriggered without a note-off: end the old one first
        if (k + 1 >= cap) break;
        out[k++] = MidiEvent{e.frame, 3, {std::uint8_t(0x80 | ch), std::uint8_t(held[key]), 0}};
      }
      held[key] = std::int8_t(sound);
      e.data[1] = std::uint8_t(sound);
    } else if ((type == 0x80 || type == 0x90) && e.size >= 3) {
      const int key = e.data[1] & 0x7F;
      if (held[key] < 0) continue;
      e.data[1] = std::uint8_t(held[key]);
      held[key] = -1;
    } else if (type == 0xA0 && e.size >= 3) {
      const int key = e.data[1] & 0x7F;
      if (held[key] < 0) continue;
      e.data[1] = std::uint8_t(held[key]);
    } else if (type == 0xC0) {
      continue;
    } else if (type == 0xB0 && e.size >= 3 && (e.data[1] == 120 || e.data[1] == 123)) {
      std::fill(held, held + 128, std::int8_t(-1));
    }
    out[k++] = e;
  }
  return k;
}

int MidiZone::releaseAll(MidiEvent* out, int cap, std::uint32_t frame) noexcept {
  int k = 0;
  for (int ch = 0; ch < 16; ++ch) {
    std::int8_t* held = &held_[std::size_t(ch) * 128];
    for (int key = 0; key < 128; ++key) {
      if (held[key] < 0) continue;
      if (k < cap) out[k++] = MidiEvent{frame, 3, {std::uint8_t(0x80 | ch), std::uint8_t(held[key]), 0}};
      held[key] = -1;
    }
    // Sustain off and All notes off too: sustained notes have no key held.
    if (k + 2 <= cap) {
      out[k++] = MidiEvent{frame, 3, {std::uint8_t(0xB0 | ch), 64, 0}};
      out[k++] = MidiEvent{frame, 3, {std::uint8_t(0xB0 | ch), 123, 0}};
    }
  }
  return k;
}

}  // namespace openamp
