// SPDX-License-Identifier: MIT
// Notices that somebody speaks while the robot speaks. The loudspeaker's own signal
// comes back through the microphone, so an adaptive filter first learns that way and
// takes the echo out. What is left is then compared, in eight frequency bands, with
// what is usually left. A separately armed direct conversation may take
// an echo-reduced prefix. This detector never sends or recognizes speech.
#pragma once

#include "interruption_lead.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>
#include <utility>

namespace stackchan::standalone {

class TalkOver final {
 public:
  static constexpr std::size_t kBlock = 240;               // 10 ms at 24 kHz.
  static constexpr std::size_t kHop = kBlock / 2;          // The same at 12 kHz.
  static constexpr std::size_t kFrame = 256, kBins = kFrame / 2 + 1, kBands = 8;
  static constexpr std::size_t kParts = 6;                 // The filter covers 60 ms.
  // Band edges in bins of 46.9 Hz: 330 Hz to 5.2 kHz. The small loudspeaker plays
  // little below that, and voices have little above.
  static constexpr std::array<std::size_t, kBands + 1> kEdges{7, 11, 16, 22, 30, 42, 59, 81, 112};
  // Only these bins are filtered.
  static constexpr std::size_t kFirst = kEdges[0] - 1, kEnd = kEdges[kBands] + 1;

  struct Settings {
    float margin = 6.0F;      // Power ratio over the echo that is usually left: 8 dB.
    float room = 6.0F;        // Power ratio over the steady noise of the room.
    float share = 0.01F;      // At least this part of the usual rest.
    float tail = 0.85F;       // The echo dies away by 0.7 dB in 10 ms.
    float learn_up = 1.06F, learn_down = 0.985F;
    float step = 0.4F;        // Of the adaptive filter.
    unsigned bands = 2;       // Bands that must stand out.
    int enough = 30;          // Blocks of 10 ms, less the ones without a voice.
    unsigned warm_up = 100;   // Blocks with the loudspeaker sounding before the first verdict.
  };

  TalkOver() : TalkOver(Settings{}) {}
  explicit TalkOver(const Settings& settings) : settings_(settings), enough_(settings.enough) {
    for (std::size_t i = 0; i < kFrame; ++i)
      window_[i] = 0.5F - 0.5F * std::cos(2 * kPi * static_cast<float>(i) / static_cast<float>(kFrame));
    for (std::size_t i = 0; i < kFrame / 2; ++i) {
      const float angle = -2 * kPi * static_cast<float>(i) / static_cast<float>(kFrame);
      turn_[i] = {std::cos(angle), std::sin(angle)};
    }
    // A windowed low-pass filter at 5.4 kHz, before every second sample is dropped.
    float sum = 0;
    for (std::size_t i = 0; i < kTaps; ++i) {
      const float t = static_cast<float>(i) - (kTaps - 1) / 2.0F;
      const float x = kPi * 0.45F * t;
      taps_[i] = (std::fabs(x) < 1e-3F ? 1.0F : std::sin(x) / x) *
                 (0.54F + 0.46F * std::cos(2 * kPi * t / static_cast<float>(kTaps)));
      sum += taps_[i];
    }
    for (float& tap : taps_) tap /= sum;
    left_.fill(kStartLeft);
    lowest_.fill(kLoudest);
    before_.fill(kLoudest);
  }

  // A new answer. What was learned about the loudspeaker and the room stays.
  void begin() {
    clean_blocks_ = 0;
    for (auto* history : {&far_, &rest_}) history->fill(0);
    for (auto* history : {&mic_in_, &far_in_}) history->fill(0);
    for (auto& part : x_) part.fill({});
    power_.fill(0);
    tail_.fill(0);
    low_tail_.fill(0);
    evidence_ = most_ = 0;
    strong_frames_ = broad_frames_ = voice_frames_ = 0;
    voiced_peaks_ = low_frames_ = 0;
    partial_frames_ = separated_frames_ = 0;
    pitched_frames_ = supported_frames_ = vowel_frames_ = audible_frames_ = 0;
    bass_tail_ = 0;
    // What fitted the end of the last answer very closely may be some samples off now.
    // The filter would take its own echo for somebody else's voice and stop learning.
    for (std::size_t b = 0; b < kBands; ++b) left_[b] = std::max(left_[b], kFreshLeft[b]);
    most_rest_ = most_far_ = rest_power_ = far_power_ = loudest_ = 0;
    filled_ = 0;
    since_ = 0;
  }
  // The loudspeaker plays louder or softer from now on.
  void forget() { learned_ = 0; }
  // Nobody said anything after an interruption: be harder to interrupt. Or somebody did.
  void doubt() { enough_ = std::min(enough_ + kDoubtStep, settings_.enough + 3 * kDoubtStep); }
  void trust() { enough_ = settings_.enough; }

  // How loud the person who asked was, at this microphone gain. Others who talk
  // farther away do not stop the robot.
  void expect(float level) { nearest_ = std::clamp(level * kNearly, kQuietest, kLoudVoice); }

  // The head turns, and its motors are as loud as a voice. Nothing counts meanwhile.
  void motors(bool turning) { motors_ = turning; }
  void attach(InterruptionLead& lead) { lead_ = &lead; }
  void cancel_lead() { if (lead_) lead_->discard(); }
  void clear_input() {
    const auto erase = [](auto& a) {
      wipe_audio_bytes({reinterpret_cast<uint8_t*>(a.data()), sizeof(a)});
    };
    erase(mic_in_);
    erase(rest_);
    erase(work_);
  }

  // One block of the microphone and of the loudspeaker's own signal at the same
  // time. True once somebody has talked over the robot long enough.
  bool hear(std::span<const int16_t, kBlock> mic, std::span<const int16_t, kBlock> speaker) {
    std::array<float, kHop> near;
    halve(mic_in_, mic, near);
    std::copy(far_.begin() + kHop, far_.end(), far_.begin());
    halve(far_in_, speaker, std::span<float, kHop>(far_.end() - kHop, kHop));
    remove_echo(near);
    if (lead_ && lead_->active())
      wipe_audio_bytes({reinterpret_cast<uint8_t*>(near.data()), sizeof(near)});
    if (filled_ < 2 * kFrame / kHop) {
      ++filled_;
      return false;
    }
    std::array<float, kBands> heard, played;
    const bool peaked = measure(heard, played);
    const bool sounding = *std::max_element(played.begin(), played.end()) > kSounding;
    const bool learning = learned_ < settings_.warm_up;
    if (sounding && learning) ++learned_;
    const float now = power(rest_);
    rest_power_ += (now - rest_power_) / 8;
    loudest_ = std::max(now, loudest_ * 0.88F); // Syllables are far apart.
    far_power_ += (power(far_) - far_power_) / 8;
    unsigned standing_out = 0, distinct = 0, partial = 0, separated = 0, audible = 0;
    bool upper = false, upper_hint = false;
    for (std::size_t b = 0; b < kBands; ++b) {
      tail_[b] = std::max(played[b], tail_[b] * settings_.tail);
      const float echo = left_[b] * tail_[b];
      if (sounding) usual_[b] += 0.01F * (echo - usual_[b]);
      const float noise = settings_.room * std::min(lowest_[b], before_[b]);
      // Prevent FFT leakage from counting as speech after digital silence.
      const float threshold = std::max(0.05F * nearest_ * nearest_,
                                       settings_.margin * echo + noise + settings_.share * usual_[b]);
      if (heard[b] > threshold) ++standing_out;
      // A second formant near the echo floor can support a vowel. It
      // cannot on its own count as voice or cause an interruption.
      if (heard[b] > std::max(0.05F * nearest_ * nearest_,
                              echo + noise + settings_.share * usual_[b])) ++audible;
      if (b && heard[b] > threshold) upper = true;
      if (b && heard[b] > 0.5F * threshold) upper_hint = true;
      if (heard[b] > 3.0F * threshold) ++distinct;
      if (heard[b] > 0.75F * threshold) ++partial;
      if (heard[b] > 2.0F * threshold) ++separated;
      lowest_[b] = std::min(lowest_[b], heard[b]);
      // Follow the usual rest, but another voice only slowly.
      if (played[b] > kSounding && tail_[b] <= played[b] * 1.01F) {
        const float ratio = heard[b] / played[b];
        const float up = learning ? 1.3F : ratio > settings_.margin * left_[b] ? 1.01F : settings_.learn_up;
        left_[b] = std::clamp(left_[b] * (ratio > left_[b] ? up : settings_.learn_down), kLeastLeft[b], 1e4F);
      }
      // The filter learns from the robot's own echo and hardly from other voices.
      trust_[b] = learning ? 1.0F : std::clamp((2 * echo + noise) / (heard[b] + 1.0F), 0.0F, 1.0F);
    }
    if (++window_blocks_ == kNoiseBlocks) { // The least sound of the last one to two seconds.
      window_blocks_ = 0;
      before_ = lowest_;
      lowest_.fill(kLoudest);
    }
    const bool voice = standing_out >= settings_.bands && loudest_ >= nearest_ * nearest_;
    // The first unanswered follow-up already raises the threshold. Keep the
    // near-voice cues until a second miss: a lost reply alone is not proof of echo.
    const bool settled = since_ >= kEarlyBlocks && enough_ <= settings_.enough + kDoubtStep;
    const bool strong = settled &&
                        standing_out >= settings_.bands + 2 && now >= 2.25F * nearest_ * nearest_;
    // A quieter talker may only clear the echo in short gaps between syllables.
    // Count that evidence faster only while the speaker is low relative to the
    // expected voice. Require energy in this block, not just a recent peak.
    const bool in_gap = settled &&
                        far_power_ < 36.0F * nearest_ * nearest_ && now >= nearest_ * nearest_;
    const int gain = in_gap ? 6 : strong ? 3 : standing_out > settings_.bands ? 2 : 1;
    if (motors_) evidence_ = 0;
    else evidence_ = voice ? evidence_ + gain : std::max(0, evidence_ - 1);
    if (learning || since_ < kFirstBlocks) evidence_ = 0;
    // A syllable may be visible in just one band between much shorter
    // broadband peaks. Keep 320 ms of decisions, never the microphone
    // signal. Require repeated multi-band support to reject a steady tone.
    // The small speaker rolls off below 300 Hz. A voiced fundamental
    // there can corroborate a single visible formant, but never suffice
    // alone. Track its echo separately, including the decay of each word.
    const auto [bass, soft_bass, separate_low] = bass_voice(learning);
    // A brief transient in a gap can otherwise score six points per
    // block and trip the ordinary path in just 50 ms. Count real blocks
    // here, not weighted points. Between consonants the existing voice
    // gate retains a decaying syllable peak for softer speakers.
    if (learning || motors_ || since_ < kFirstBlocks) {
      voice_frames_ = voiced_peaks_ = 0;
    } else {
      voice_frames_ = (voice_frames_ << 1) | unsigned(voice);
      // A rustle can clear every band for longer than the click guard.
      // Require a few concentrated peaks in the same 160 ms as the
      // candidate, allowing unvoiced consonants and gaps between them.
      const bool supported = peaked && (standing_out || partial >= settings_.bands || soft_bass);
      voiced_peaks_ = (voiced_peaks_ << 1) | unsigned(supported);
    }
    if (!settled || learning || motors_) {
      strong_frames_ = broad_frames_ = low_frames_ = 0;
      partial_frames_ = separated_frames_ = pitched_frames_ = supported_frames_ = 0;
      vowel_frames_ = audible_frames_ = 0;
    } else {
      const bool clear = (distinct || bass) && now >= nearest_ * nearest_;
      strong_frames_ = (strong_frames_ << 1) | unsigned(clear);
      broad_frames_ = (broad_frames_ << 1) | unsigned(clear && ((bass && upper) || distinct >= settings_.bands));
      // A quiet syllable can clear the echo in two bands for just the
      // vowel. Count its shoulders only when the same block still has
      // enough energy at the expected speaking distance.
      const bool nearby = now >= nearest_ * nearest_;
      low_frames_ = (low_frames_ << 1) | unsigned(nearby && separate_low);
      partial_frames_ = (partial_frames_ << 1) | unsigned(nearby && partial >= settings_.bands);
      // At loud speaker peaks (above -18 dBFS) a distorted echo can
      // clear two bands. If the residual is below a quarter of the
      // speaker RMS, require a low note to count it as a clear core.
      const bool masked = far_power_ >= 4096.F * 4096.F && far_power_ > 16.F * rest_power_;
      const bool core = nearby && (!masked || soft_bass) && separated >= settings_.bands;
      separated_frames_ = (separated_frames_ << 1) | unsigned(core);
      // A formant can be masked for part of a quiet vowel. Require
      // simultaneous low/high evidence, but not for the entire vowel.
      pitched_frames_ = (pitched_frames_ << 1) | unsigned(nearby && soft_bass);
      supported_frames_ = (supported_frames_ << 1) | unsigned(nearby && soft_bass && upper_hint);
      vowel_frames_ = (vowel_frames_ << 1) | unsigned(nearby && soft_bass && standing_out);
      audible_frames_ = (audible_frames_ << 1) | unsigned(nearby && audible >= settings_.bands);
    }
    const int extra = (enough_ - settings_.enough) / 2;
    const bool syllable = (std::popcount(strong_frames_) >= 14 &&
                           std::popcount(broad_frames_) >= 5 + extra) ||
                          (std::popcount(pitched_frames_) >= 12 + extra &&
                           std::popcount(supported_frames_) >= 6 + extra);
    // Require a clear core and at least 90 ms of support, and wait
    // at least 100 ms from onset. A short click cannot qualify alone.
    const bool quiet = (partial_frames_ >> 10) && std::popcount(partial_frames_) >= 9 &&
                       std::popcount(separated_frames_) >= 4 + (enough_ - settings_.enough) / 4;
    // A low note together with a clear speech band at least four times,
    // plus 100 ms of multi-band support. The first clear block must be
    // at least 100 ms old. Brief impacts and a pure hum cannot suffice.
    const bool vowel = (vowel_frames_ >> 10) && std::popcount(vowel_frames_) >= 4 + extra &&
                       std::popcount(audible_frames_) >= 10 + extra;
    // Two short vowels can share a 320 ms window without either
    // clearing both formants for long. Require a low peak distinct
    // from playback at least 100 ms ago and upper support again now.
    const auto low_peaks = low_frames_ & voiced_peaks_;
    const bool repeated = (voiced_peaks_ & 1U) && (standing_out || upper_hint) && (low_peaks >> 10) &&
                          std::popcount(low_peaks) >= 5 + extra && std::popcount(voiced_peaks_) >= 9 + extra &&
                          std::popcount(audible_frames_) >= 5 + extra &&
                          std::popcount(voice_frames_ | supported_frames_ | vowel_frames_) >= 3 + extra;
    const bool confirmed = syllable || quiet || vowel || repeated;
    if (confirmed) evidence_ = std::max(evidence_, enough_);
    if (evidence_ > most_) {
      most_ = evidence_;
      most_rest_ = rest_power_;
      most_far_ = far_power_;
    }
    // The first moments of an answer are the hardest to judge: the filter still
    // finds its place.
    // Ease out of start-up caution over 300 ms, rather than accepting a
    // residual from the first second on a sudden threshold change.
    constexpr unsigned settle = kEarlyBlocks + 2 * kEarlyCaution;
    if (since_ < settle) ++since_;
    const int caution = std::min(kEarlyCaution, static_cast<int>((settle-since_+1)/2));
    if (lead_ && lead_->active()) {
      if (motors_ || learning || since_ < kFirstBlocks) {
        lead_->discontinuity();
        clean_blocks_ = 0;
      } else if (clean_blocks_ < 3) ++clean_blocks_;
      // A cut may come from the masked vowel or quiet paths even if
      // the two ordinary speech bands never clear the full threshold.
      else keep_voice(voice || distinct || (soft_bass && (upper_hint || standing_out)) ||
                      (partial >= settings_.bands && now >= nearest_ * nearest_));
    }
    // Quieter speakers sometimes surface only in two separate gaps.
    // A current hit and another at least 100 ms earlier also rule out
    // a single short impulse without demanding nine consecutive hits.
    const bool sustained = std::popcount(voice_frames_) >= 9 || (voice && (voice_frames_ >> 10));
    return evidence_ >= enough_ + caution && std::popcount(voiced_peaks_ & 0xffffU) >= 3 &&
           (confirmed || sustained);
  }

  // Numbers for tuning: how close it came during this answer.
  int most() const { return most_; }
  int enough() const { return enough_; }
  // The levels just then: what was left in the microphone, and the loudspeaker's signal.
  float level() const { return std::sqrt(most_rest_); }
  float speaker_level() const { return std::sqrt(most_far_); }
  // What is left of each band against the loudspeaker's signal, as a power ratio.
  const std::array<float, kBands>& left() const { return left_; }

 private:
  struct Complex { float re = 0, im = 0; };
  using Spectrum = std::array<Complex, kBins>;
  // Reuse the analysis FFT after all detection decisions. Attenuate bins
  // explained by the reference and its decaying echo, then overlap-add.
  void keep_voice(bool voice) {
    static_assert(kHop == InterruptionLead::kHop);
    size_t band = 0;
    load([&](size_t k) {
      if (k < 2 || k >= kEdges.back()) return Complex{};
      const auto [r, f] = both(k);
      while (band + 1 < kBands && k >= kEdges[band + 1]) ++band;
      const float power = r.re * r.re + r.im * r.im;
      const bool low = k < kEdges.front();
      const float ratio = low ? bass_ratio_ : left_[band];
      // Invert the power normalizations in bass_voice() and measure().
      const float tail = low ? bass_tail_ * 1800.F : tail_[band] * (kFrame / 4.F);
      const float echo = ratio * 0.5F * (f.re * f.re + f.im * f.im + tail);
      const float gain = std::max(0.05F, power / (power + 2.5F * echo + 1.F));
      return Complex{r.re * gain, r.im * gain};
    }, [](size_t) { return Complex{}; });
    transform();
    lead_->append(voice, [&](size_t i, float& previous) {
      constexpr auto half = kFrame / 2;
      const auto at = i + half - kHop;
      const float value = (work_[at].re / kFrame + previous) / (window_[at] + window_[half + i]);
      previous = work_[half + i].re / kFrame;
      return value;
    });
  }
  using Signal = std::array<float, kFrame>;
  static constexpr std::size_t kTaps = 24;
  using Input = std::array<float, kTaps - 1 + kBlock>;
  static constexpr float kPi = 3.14159265F;
  static constexpr float kStartLeft = 0.01F, kLoudest = 1e12F;
  static constexpr float kSounding = 2000.0F; // Mean power of a band, in units of samples squared.
  static constexpr unsigned kNoiseBlocks = 100, kFirstBlocks = 40, kEarlyBlocks = 100;
  static constexpr int kEarlyCaution = 15, kDoubtStep = 8;
  static constexpr float kNearly = 0.55F, kQuietest = 60.0F, kLoudVoice = 1500.0F;
  // Power ratios, a little below what the robot usually reaches: the rest of the echo to
  // expect at the start of an answer, and the least to rely on at any time.
  static constexpr std::array<float, kBands> kFreshLeft{.0063F, .016F, .08F, .16F, .63F, .63F, .63F, 1.0F};
  static constexpr std::array<float, kBands> kLeastLeft{.0006F, .0016F, .008F, .016F, .063F, .063F, .063F, .16F};
  static constexpr float kFades = 1.0F - 1.0F / static_cast<float>(kParts);

  void halve(Input& in, std::span<const int16_t, kBlock> fresh, std::span<float, kHop> out) const {
    std::copy(in.end() - (kTaps - 1), in.end(), in.begin());
    std::transform(fresh.begin(), fresh.end(), in.begin() + (kTaps - 1), [](int16_t v) { return static_cast<float>(v); });
    for (std::size_t i = 0; i < kHop; ++i) {
      float sum = 0;
      for (std::size_t t = 0; t < kTaps; ++t) sum += taps_[t] * in[2 * i + t];
      out[i] = sum;
    }
  }

  void transform() {
    for (std::size_t i = 1, j = 0; i < kFrame; ++i) {
      std::size_t bit = kFrame >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j |= bit;
      if (i < j) std::swap(work_[i], work_[j]);
    }
    for (std::size_t half = 1; half < kFrame; half *= 2)
      for (std::size_t k = 0; k < half; ++k) {
        const Complex turn = turn_[k * (kFrame / 2 / half)];
        for (std::size_t a = k; a < kFrame; a += 2 * half) {
          Complex &low = work_[a], &high = work_[a + half];
          const float re = high.re * turn.re - high.im * turn.im, im = high.re * turn.im + high.im * turn.re;
          high = {low.re - re, low.im - im};
          low = {low.re + re, low.im + im};
        }
      }
  }
  // Two real signals share one transform: the spectra of the real and imaginary part.
  std::pair<Complex, Complex> both(std::size_t k) const {
    const Complex p = work_[k], q = work_[(kFrame - k) % kFrame];
    return {{(p.re + q.re) / 2, (p.im - q.im) / 2}, {(p.im + q.im) / 2, (q.re - p.re) / 2}};
  }
  // Loads two half spectra whose signals become the real and imaginary part. A
  // transform of the conjugate runs backwards.
  template <typename First, typename Second>
  void load(First&& first, Second&& second) {
    for (std::size_t k = 0; k < kBins; ++k) {
      const Complex a = first(k), b = second(k);
      work_[k] = {a.re - b.im, -(a.im + b.re)};
      if (k && k < kFrame / 2) work_[kFrame - k] = {a.re + b.im, a.im - b.re};
    }
  }

  // Leaves what the filter could not explain at the end of rest_.
  void remove_echo(std::span<const float, kHop> near) {
    newest_ = (newest_ + kParts - 1) % kParts;
    for (std::size_t i = 0; i < kFrame; ++i) work_[i] = {far_[i], 0};
    transform();
    for (std::size_t k = kFirst; k < kEnd; ++k) {
      const Complex x = x_[newest_][k] = work_[k];
      power_[k] = kFades * power_[k] + x.re * x.re + x.im * x.im;
    }
    Spectrum guess{};
    for (std::size_t p = 0; p < kParts; ++p) {
      const auto& x = x_[(newest_ + p) % kParts];
      const auto& w = w_[p];
      for (std::size_t k = kFirst; k < kEnd; ++k) {
        guess[k].re += x[k].re * w[k].re - x[k].im * w[k].im;
        guess[k].im += x[k].re * w[k].im + x[k].im * w[k].re;
      }
    }
    load([&](std::size_t k) { return guess[k]; }, [](std::size_t) { return Complex{}; });
    transform();
    std::copy(rest_.begin() + kHop, rest_.end(), rest_.begin());
    auto* rest = rest_.data() + (kFrame - kHop);
    float before = 0, after = 0;
    for (std::size_t i = 0; i < kHop; ++i) {
      rest[i] = near[i] - work_[kFrame - kHop + i].re / static_cast<float>(kFrame);
      before += near[i] * near[i];
      after += rest[i] * rest[i];
    }
    if (!(after < 1e12F)) return start_over(near); // Never go on with a broken filter.
    const bool worse = after > 4 * before + 1000.0F;
    for (std::size_t i = 0; i < kFrame; ++i) work_[i] = {i < kFrame - kHop ? 0.0F : rest[i - (kFrame - kHop)], 0};
    transform();
    std::size_t band = 0;
    for (std::size_t k = kFirst; k < kEnd; ++k) {
      while (band + 1 < kBands && k >= kEdges[band + 1]) ++band;
      // Hardly from the last faint sound of a word, which the echo before it outlasts.
      usual_power_[k] += 0.005F * std::max(power_[k] - usual_power_[k], -0.1F * usual_power_[k]);
      const float step = settings_.step * trust_[band] / (power_[k] + 0.1F * usual_power_[k] + 1e6F);
      work_[k] = {work_[k].re * step, work_[k].im * step};
    }
    for (std::size_t p = 0; p < kParts; ++p) {
      const auto& part = x_[(newest_ + p) % kParts];
      auto& w = w_[p];
      for (std::size_t k = kFirst; k < kEnd; ++k) {
        const Complex x = part[k], e = work_[k];
        w[k].re += x.re * e.re + x.im * e.im;
        w[k].im += x.re * e.im - x.im * e.re;
      }
    }
    if (worse) {
      for (auto& part : w_)
        for (auto& weight : part) weight = {weight.re / 2, weight.im / 2};
      std::copy(near.begin(), near.end(), rest);
    }
    // Keep the parts from wrapping around, two of them at a time.
    auto &one = w_[tidy_], &two = w_[tidy_ + 1];
    tidy_ = (tidy_ + 2) % kParts;
    load([&](std::size_t k) { return one[k]; }, [&](std::size_t k) { return two[k]; });
    transform();
    for (std::size_t i = 0; i < kFrame; ++i)
      work_[i] = i < kHop ? Complex{work_[i].re / static_cast<float>(kFrame), -work_[i].im / static_cast<float>(kFrame)} : Complex{};
    transform();
    for (std::size_t k = kFirst; k < kEnd; ++k) std::tie(one[k], two[k]) = both(k);
  }
  void start_over(std::span<const float, kHop> near) {
    for (auto& part : w_) part.fill({});
    std::copy(near.begin(), near.end(), rest_.end() - kHop);
    learned_ = 0;
  }

  static float power(const Signal& signal) {
    float sum = 0;
    for (std::size_t i = kFrame - kHop; i < kFrame; ++i) sum += signal[i] * signal[i];
    return sum / static_cast<float>(kHop);
  }
  bool measure(std::array<float, kBands>& heard, std::array<float, kBands>& played) {
    for (std::size_t i = 0; i < kFrame; ++i) work_[i] = {rest_[i] * window_[i], far_[i] * window_[i]};
    transform();
    float peak = 0, total = 0;
    for (std::size_t b = 0; b < kBands; ++b) {
      float rest = 0, far = 0;
      for (std::size_t k = kEdges[b]; k < kEdges[b + 1]; ++k) {
        const auto [r, f] = both(k);
        const float bin = r.re * r.re + r.im * r.im;
        rest += bin;
        peak = std::max(peak, bin);
        far += f.re * f.re + f.im * f.im;
      }
      const float scale = 4.0F / static_cast<float>((kEdges[b + 1] - kEdges[b]) * kFrame);
      heard[b] = rest * scale;
      played[b] = far * scale;
      total += rest;
    }
    return peak * (kEdges.back() - kEdges.front()) > 10.F * total;
  }

  // Measure the unfiltered bins below 300 Hz. Also check each low bin
  // up to the first speech band against its own decaying reference.
  // A quiet low note alone can never trigger a stop.
  std::tuple<bool, bool, bool> bass_voice(bool learning) {
    float heard = 0, played = 0;
    bool separate = false;
    // A Hann-windowed bin at the expected RMS has power N^2 / 8
    // times the mean square. Require at least an eighth of that.
    const float floor = (kFrame * kFrame / 64.F) * nearest_ * nearest_;
    for (size_t k = 2; k < kEdges.front(); ++k) {
      const auto [r, f] = both(k);
      const float residual = r.re * r.re + r.im * r.im, reference = f.re * f.re + f.im * f.im;
      low_tail_[k] = std::max(reference, 0.8F * low_tail_[k]);
      if (residual > 2.F * low_tail_[k] + floor) separate = true;
      if (k < kFirst) {
        heard += residual;
        played += reference;
      }
    }
    constexpr float scale = 2.0F / (0.375F * kFrame * kFrame);
    heard *= scale;
    played *= scale;
    bass_tail_ = std::max(played, bass_tail_ * 0.8F);
    const float expected = std::max(180.0F * 180.0F, nearest_ * nearest_);
    const bool above = heard > expected + 10 * bass_ratio_ * bass_tail_;
    const bool soft = heard > expected * 0.5F + 4 * bass_ratio_ * bass_tail_;
    if (played > 10000 && played >= bass_tail_) {
      const float up = learning ? 1.3F : above ? 1.01F : settings_.learn_up;
      bass_ratio_ = std::clamp(bass_ratio_ * (heard > bass_ratio_ * played ? up : settings_.learn_down),
                               0.0001F, 10.0F);
    }
    return {above, soft, separate};
  }

  Settings settings_;
  InterruptionLead* lead_ = nullptr;
  unsigned clean_blocks_ = 0;
  std::array<float, kTaps> taps_{};
  Input mic_in_{}, far_in_{};
  Signal far_{}, rest_{}, window_{};
  std::array<Complex, kFrame> work_{};
  std::array<Complex, kFrame / 2> turn_{};
  std::array<Spectrum, kParts> x_{}, w_{};
  std::array<float, kBins> power_{}, usual_power_{};
  std::array<float, kBands> left_{}, tail_{}, usual_{}, lowest_{}, before_{}, trust_{};
  float nearest_ = 170.0F;
  bool motors_ = false;
  float loudest_ = 0, rest_power_ = 0, far_power_ = 0, most_rest_ = 0, most_far_ = 0;
  int evidence_ = 0, most_ = 0, enough_ = 0;
  uint32_t strong_frames_ = 0, broad_frames_ = 0, voice_frames_ = 0;
  uint32_t voiced_peaks_ = 0, low_frames_ = 0;
  std::array<float, kEdges.front()> low_tail_{};
  uint32_t partial_frames_ = 0, separated_frames_ = 0;
  uint32_t pitched_frames_ = 0, supported_frames_ = 0;
  uint32_t vowel_frames_ = 0, audible_frames_ = 0;
  float bass_ratio_ = 0.01F, bass_tail_ = 0;
  unsigned learned_ = 0, window_blocks_ = 0, since_ = 0;
  std::size_t newest_ = 0, tidy_ = 0, filled_ = 0;
};

} // namespace stackchan::standalone
