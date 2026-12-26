// SPDX-License-Identifier: MIT
// Read a sector written by the Python installer and check every refusal.
#include "device_provision.hpp"
#include "owner_setup.hpp"
#include "question_capture.hpp"

#include <cassert>
#include <fstream>
#include <iterator>
#include <vector>

using namespace stackchan::standalone;

namespace {
std::array<uint8_t, 32> board{};
struct Port final : DeviceProvisionPort {
  std::vector<uint8_t> sector;
  ProvisionLoad load(RuntimeSecrets& secrets, DeviceSettings& settings) override {
    return provision::parse(sector, board, secrets, settings);
  }
};

void reseal(std::vector<uint8_t>& s) {
  const size_t body = 44U + s[8] + s[9] + s[10];
  std::vector<uint8_t> tail;
  put32(tail, crc32(std::span(s).first(body)));
  std::copy(tail.begin(), tail.end(), s.begin() + static_cast<long>(body));
}

void long_questions() {
  const std::vector<int16_t> loud(QuestionCapture::kFrame, 3000), quiet(QuestionCapture::kFrame);
  for (const bool enabled : {false, true}) {
    QuestionCapture c(QuestionCapture::kDefaultMinRms, QuestionCapture::allocate_host_pcm,
                      QuestionCapture::Start::after_quiet);
    c.answer_long_questions(enabled);
    for (int i = 0; i < 300; ++i) assert(c.push(quiet, false, false) != CaptureResult::rejected);
    auto result = CaptureResult::listening;
    size_t voiced = 0;
    while (result != CaptureResult::ready && result != CaptureResult::rejected && ++voiced < 500)
      result = c.push(loud, false, false);
    // 6 s of silence, then someone who does not stop talking.
    assert(result == (enabled ? CaptureResult::ready : CaptureResult::rejected));
    if (enabled) assert(voiced == 370 - QuestionCapture::kLeadSamples / QuestionCapture::kFrame &&
                        c.audio().size() == QuestionCapture::kLongQuestionSamples);
    if (enabled) assert(c.push(loud, true, false) == CaptureResult::rejected && c.audio().empty());
  }
}
} // namespace

int main(int argc, char** argv) {
  assert(argc == 2 || argc == 3);
  const auto model = argc == 3 ? SpeechModel::gemini_live : SpeechModel::realtime_mini;
  std::ifstream in(argv[1], std::ios::binary);
  const std::vector<uint8_t> good((std::istreambuf_iterator<char>(in)), {});
  assert(good.size() == provision::kSectorBytes);
  std::copy(good.begin() + 12, good.begin() + 44, board.begin());
  const std::atomic_bool on{true}, off{false};
  const auto load = [&](const std::vector<uint8_t>& sector, ProvisionLoad expected) {
    RuntimeSecrets secrets;
    OwnerSetupController setup(secrets, on, on, off);
    Port port;
    port.sector = sector;
    DeviceSettings settings{true, true, 6};
    assert(setup.restore_provisioned(port, settings, 1000) == expected);
    assert(setup.ready() == (expected == ProvisionLoad::loaded) && secrets.valid() == setup.ready());
    if (expected != ProvisionLoad::loaded) {
      assert(!settings.paid_voice && !settings.follow_up && settings.turns_per_minute == 2);
      assert((setup.phase() == OwnerSetupPhase::hold) == (expected == ProvisionLoad::absent));
      return;
    }
    assert(settings.paid_voice && settings.follow_up && settings.turns_per_minute == 6);
    const std::string_view name = "우리집 2.4G";
    assert(std::ranges::equal(secrets.ssid(), std::span(reinterpret_cast<const uint8_t*>(name.data()), name.size())));
    assert(secrets.passphrase() == "synthetic pass" && secrets.api_key() == "synthetic-test-key-0001");
    assert(secrets.speech_model() == model);
    assert(setup.tick(1'000'000'000)); // Ready settings do not expire while running.
    assert(setup.restore_provisioned(port, settings, 2000) == ProvisionLoad::damaged);
  };
  load(good, ProvisionLoad::loaded);
  load(std::vector<uint8_t>(4096, 0xff), ProvisionLoad::absent);
  load(std::vector<uint8_t>(4096, 0), ProvisionLoad::damaged);
  load({good.begin(), good.end() - 3800}, ProvisionLoad::damaged);
  const size_t used = 48U + good[8] + good[9] + good[10];
  for (size_t i = 0; i < used + 2; ++i) { // Every used byte and the erased tail are covered.
    auto bad = good;
    bad[i] ^= 1;
    load(bad, ProvisionLoad::damaged);
  }
  // Values that are wrong even with a valid checksum.
  const auto edit = [&](size_t at, uint8_t value) {
    auto bad = good;
    bad[at] = value;
    reseal(bad);
    load(bad, ProvisionLoad::damaged);
  };
  edit(4, 2);
  edit(5, 7);
  edit(6, 0);
  edit(6, 9);
  edit(7, 1);
  edit(7, 7);
  edit(11, 1);
  edit(12, static_cast<uint8_t>(good[12] ^ 1)); // Another board
  edit(44U + good[8], '\n');                     // Password control character

  RuntimeSecrets secrets;
  Port port;
  port.sector = good;
  DeviceSettings settings;
  OwnerSetupController no_owner(secrets, off, on, off), stopped(secrets, on, on, on);
  assert(no_owner.restore_provisioned(port, settings, 1) == ProvisionLoad::damaged);
  assert(stopped.restore_provisioned(port, settings, 1) == ProvisionLoad::damaged && !secrets.valid());
  long_questions();
}
