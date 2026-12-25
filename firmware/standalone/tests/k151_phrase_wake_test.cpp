// SPDX-License-Identifier: MIT
// SDK doubles only: order of the calls, refusals and release. No recognition here.
#include "k151_phrase_wake.hpp"
#include "robot_name.hpp"

#undef NDEBUG
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <mutex>
#include <psa/crypto.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace stackchan::standalone;

struct model_iface_data_t {};
namespace {
std::string_view scenario;
std::string calls; // m=models c=create a=alloc p=phrase u=update t=threshold x=clean f=free d=destroy r=release
std::vector<uint8_t> pack(2753755);
char name[] = "mn7_en", other[] = "mn6_en";
char* names[]{name};
srmodel_list_t models{};
model_iface_data_t model;
esp_mn_results_t results{};
esp_mn_state_t state = ESP_MN_STATE_DETECTING;
std::atomic_bool owner{true}, stop{false};
bool held = false;

// The recognizer's task: at once, held back like behind a slow step, or real.
enum class Work { at_once, held, thread } work = Work::at_once;
std::thread worker;
std::mutex work_mutex;
std::condition_variable work_due;
bool work_asked = false, work_over = false;
bool (*work_step)(void*) = nullptr;
void* work_context = nullptr;
void work_off() { while (work_step(work_context)) {} }

model_iface_data_t* create(const char* given, int window) {
  assert(std::strcmp(given, name) == 0 && window >= 3000);
  calls += 'c';
  return scenario == "no_memory" ? nullptr : &model;
}
int rate(model_iface_data_t*) { return scenario == "bad_rate" ? 8000 : 16000; }
int chunk(model_iface_data_t*) { return 512; }
int threshold(model_iface_data_t*, float value) {
  calls += 't';
  assert(value > 0 && value < 1);
  return -1; // As the library does: the logarithm of the threshold.
}
int detects = 0, heard = 0;
esp_mn_state_t detect(model_iface_data_t*, int16_t* pcm) {
  ++detects;
  heard = pcm[1];
  return state;
}
void destroy(model_iface_data_t*) { calls += 'd'; }
void clean(model_iface_data_t*) { calls += 'x'; }
esp_mn_results_t* get_results(model_iface_data_t*) { return &results; }
esp_mn_iface_t iface{};
} // namespace

bool K151WakeTask::start(Step step, void* context) {
  if (scenario == "no_task") return false;
  assert(!handle_);
  work_step = step;
  work_context = handle_ = context;
  if (scenario != "threads") return true;
  work = Work::thread;
  worker = std::thread([] {
    std::unique_lock<std::mutex> lock(work_mutex);
    while (!work_over) {
      work_due.wait(lock, [] { return work_asked || work_over; });
      work_asked = false;
      lock.unlock();
      work_off();
      lock.lock();
    }
  });
  return true;
}
void K151WakeTask::wake() {
  if (work == Work::at_once) work_off();
  if (work != Work::thread) return;
  const std::lock_guard<std::mutex> lock(work_mutex);
  work_asked = true;
  work_due.notify_one();
}
bool K151WakeTask::stop() {
  if (!handle_) return true;
  handle_ = nullptr;
  if (worker.joinable()) {
    { const std::lock_guard<std::mutex> lock(work_mutex); work_over = true; work_due.notify_one(); }
    worker.join();
  }
  return scenario != "stuck_task";
}

extern "C" {
bool esp_ptr_in_drom(const void*) { return scenario != "not_in_flash"; }
psa_status_t psa_crypto_init() { return PSA_SUCCESS; }
psa_status_t psa_hash_compute(psa_algorithm_t, const uint8_t* data, size_t size, uint8_t* out, size_t room,
                              size_t* made) {
  assert(data == pack.data() && size == pack.size() && room == 32);
  constexpr uint8_t good[]{0x76, 0x7f, 0x03, 0xc2, 0x78, 0x4e, 0x1c, 0x88, 0x3f, 0xc1, 0x2a,
                           0xa5, 0xdd, 0xf8, 0x89, 0x59, 0x25, 0x46, 0x13, 0xb5, 0x26, 0x2d,
                           0x5f, 0x04, 0xae, 0x00, 0x4f, 0x49, 0x31, 0x00, 0x41, 0xf8};
  std::memcpy(out, good, 32);
  if (scenario == "wrong_pack") out[31] ^= 1;
  if (scenario == "stop_while_checking") stop = true;
  *made = 32;
  return PSA_SUCCESS;
}
srmodel_list_t* get_static_srmodels() { return scenario == "in_use" ? &models : nullptr; }
srmodel_list_t* srmodel_load(const void* data) {
  assert(data == pack.data());
  calls += 'm';
  held = true;
  models.num = scenario == "one_model" ? 1 : 2;
  return &models;
}
void srmodel_host_deinit(srmodel_list_t* given) {
  assert(given == &models && held);
  held = false;
  calls += 'r';
}
char* esp_srmodel_filter(srmodel_list_t*, const char* kind, const char* language) {
  assert(std::strcmp(kind, "mn") == 0 && std::strcmp(language, "en") == 0);
  return scenario == "other_model" ? other : names[0];
}
int esp_srmodel_exists(srmodel_list_t*, char* wanted) {
  assert(std::strcmp(wanted, "fst") == 0);
  return scenario == "no_phrase_folder" ? -1 : 1;
}
esp_mn_iface_t* esp_mn_handle_from_name(char*) { return &iface; }
esp_err_t esp_mn_commands_alloc(const esp_mn_iface_t* given, model_iface_data_t* data) {
  assert(given == &iface && data == &model);
  calls += 'a';
  return ESP_OK;
}
esp_err_t esp_mn_commands_free() {
  calls += 'f';
  return ESP_OK;
}
esp_err_t esp_mn_commands_phoneme_add(int id, const char* label, const char* phonemes) {
  assert(id > 0 && *label && *phonemes && std::strlen(phonemes) < 16);
  if (calls.back() != 'p') calls += 'p';
  return scenario == "bad_phrase" && id == 2 ? ESP_FAIL : ESP_OK;
}
esp_mn_error_t* esp_mn_commands_update() {
  static esp_mn_error_t refused{};
  calls += 'u';
  return scenario == "refused_phrase" ? &refused : nullptr;
}
}

int main(int argc, char** argv) {
  assert(argc == 2);
  scenario = argv[1];
  iface.create = create;
  iface.get_samp_rate = rate;
  iface.get_samp_chunksize = chunk;
  iface.set_det_threshold = threshold;
  iface.detect = detect;
  iface.destroy = destroy;
  iface.clean = clean;
  iface.get_results = get_results;
  if (scenario == "short_pack") pack.pop_back();
  {
    K151PhraseWakePort port;
    const bool ok = port.prepare_embedded(owner, stop, pack);
    assert(ok == (scenario == "ok" || scenario == "threads" || scenario == "stuck_task") && port.ready() == ok);
    assert(!port.prepare_embedded(owner, stop, pack)); // One attempt.
    if (scenario == "stuck_task") {
      port.close(); // The step still uses the model.
      assert(calls == "mcaput" && held);
      return 0;
    }
    if (scenario == "threads") {
      // The owner hands over sound and starts over while steps are running.
      state = ESP_MN_STATE_DETECTED;
      results.num = 1;
      results.command_id[0] = 1;
      results.prob[0] = 1;
      std::vector<int16_t> pcm(512);
      int named = 0;
      for (int i = 0; i < 3000; ++i) {
        for (std::size_t k = 0; k < pcm.size(); k += 2) pcm[k] = int16_t(i % 200 < 100 ? 9000 : 0);
        const auto result = port.detect(pcm);
        assert(result != NativeWakeResult::error);
        if (result == NativeWakeResult::detected) { ++named; assert(port.reset()); }
        if (i % 50 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      assert(named > 10);
      return 0;
    }
    if (ok) {
      assert(calls == "mcaput" && port.format().chunk_samples == 512 && port.format().sample_rate_hz == 16000);
      std::vector<int16_t> pcm(512);
      const auto sound = [&](int mark, int size) { // A click of the given size, and a mark to follow.
        std::fill(pcm.begin(), pcm.end(), int16_t(0));
        pcm[1] = int16_t(mark);
        pcm[300] = int16_t(size);
        return std::span<int16_t>(pcm);
      };
      for (int i = 0; i < 39; ++i) assert(port.detect(sound(i, 0)) == NativeWakeResult::none);
      assert(detects == 39 && heard == 38 && calls == "mcaput");
      // Quiet for 1.3 s: start afresh once and rest.
      for (int i = 0; i < 100; ++i) assert(port.detect(sound(i, 0)) == NativeWakeResult::none);
      assert(detects == 39 && calls == "mcaputx");
      // A voice: the four chunks before it come first. A slow step loses nothing.
      work = Work::held;
      for (int i = 0; i < 8; ++i) {
        assert(port.detect(sound(1000 + i, 20000)) == NativeWakeResult::none);
        assert(detects == 39);
      }
      for (int i = 0; i < 12; ++i) {
        assert(work_step(work_context) && detects == 40 + i && heard == (i < 4 ? 96 + i : 996 + i));
      }
      assert(!work_step(work_context));
      work = Work::at_once;
      assert(port.reset() && calls == "mcaputxx");
      assert(port.detect(sound(7, 20000)) == NativeWakeResult::none && heard == 7); // Nothing old is left.
      calls = "mcaput";
      state = ESP_MN_STATE_TIMEOUT; // Starts over without a name.
      assert(port.detect(pcm) == NativeWakeResult::none && calls == "mcaputx");
      state = ESP_MN_STATE_DETECTED;
      assert(port.detect(pcm) == NativeWakeResult::none);
      results.num = 1;
      results.command_id[0] = 1;
      results.prob[0] = kNameSounds[0].least - 0.01F; // Similar, not the name.
      assert(port.detect(pcm) == NativeWakeResult::none);
      results.command_id[0] = int(kNameSounds.size()) + 1;
      results.prob[0] = 1;
      assert(port.detect(pcm) == NativeWakeResult::none);
      assert(NameScores::heard == 0 && NameScores::near == 2 && NameScores::last == 1000);
      calls = "mcaputxx";
      results.command_id[0] = 1;
      results.prob[0] = kNameSounds[0].least;
      assert(port.detect(pcm) == NativeWakeResult::detected && calls == "mcaputxxx");
      assert(port.reset() && calls == "mcaputxxxx");
      stop = true;
      assert(!port.reset() && !port.ready() && calls == "mcaputxxxxfdr");
      assert(port.detect(pcm) == NativeWakeResult::error && port.format() == NativeWakeFormat{});
    } else {
      std::vector<int16_t> pcm(512);
      assert(port.detect(pcm) == NativeWakeResult::error && !port.reset());
    }
  }
  assert(!held);
  if (scenario == "wrong_pack" || scenario == "short_pack" || scenario == "not_in_flash" ||
      scenario == "stop_while_checking" || scenario == "in_use") assert(calls.empty());
}
