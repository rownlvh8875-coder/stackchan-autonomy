// SPDX-License-Identifier: MIT
#include "k151_camera.hpp"

#include "audio_wipe.hpp"
#include "gc0308_registers.hpp"
#include "jpeg_encoder.hpp"
#include "k151_board_bus.hpp"

#include <algorithm>
#include <cstdlib>
#include <esp_attr.h>
#include <esp_cam_ctlr.h>
#include <esp_cam_ctlr_dvp.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <iterator>
#include <span>
#include <utility>

namespace stackchan::standalone {
namespace {
using Step = LookTrace::Step;
constexpr unsigned kWidth = 640, kHeight = 480;
constexpr std::size_t kBytes = std::size_t{kWidth} * kHeight * 2;
constexpr uint16_t kAddress = 0x21;
constexpr uint8_t kChipId = 0x9b;
constexpr int kBusTimeoutMs = 50;
// At 16 pictures a second the exposure settles meanwhile.
constexpr unsigned kSettleFrames = 12;
constexpr unsigned kWaitMs = 2500;
constexpr unsigned kQuality = 60;
constexpr uint32_t kBlack = 18; // The sensor's darkest value is about 16.

// The sensor on the shared board bus. Its supply and reset belong to board_setup.hpp.
class Sensor {
 public:
  explicit Sensor(i2c_master_bus_handle_t bus) : bus_(bus) {}
  ~Sensor() {
    if (!device_) return;
    if (started_) (void)stream(false);
    (void)i2c_master_bus_rm_device(device_);
  }
  bool start() {
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = kAddress;
    config.scl_speed_hz = 100'000;
    uint8_t id = 0;
    if (i2c_master_bus_add_device(bus_, &config, &device_) != ESP_OK) return false;
    if (!write(0xfe, 0x00) || !read(0x00, id) || id != kChipId) return false;
    started_ = true;
    for (const auto& [reg, value] : gc0308::kVga16Yuyv)
      if (!write(reg, value)) return false;
    return stream(true);
  }

 private:
  bool write(uint8_t reg, uint8_t value) {
    const uint8_t command[]{reg, value};
    return i2c_master_transmit(device_, command, sizeof(command), kBusTimeoutMs) == ESP_OK;
  }
  bool read(uint8_t reg, uint8_t& value) {
    return i2c_master_transmit_receive(device_, &reg, 1, &value, 1, kBusTimeoutMs) == ESP_OK;
  }
  // Off: outputs released and the analog part asleep.
  bool stream(bool on) {
    uint8_t analog = 0;
    return write(0xfe, 0x00) && read(0x1a, analog) &&
           write(0x1a, static_cast<uint8_t>(on ? analog & ~1U : analog | 1U)) && write(0x25, on ? 0x0f : 0x00);
  }
  i2c_master_bus_handle_t bus_;
  i2c_master_dev_handle_t device_ = nullptr;
  bool started_ = false;
};

// Shared with the interrupt. The driver's own spare buffer takes every picture
// but the wanted one.
struct Shot {
  void* buffer = nullptr;
  SemaphoreHandle_t done = nullptr;
  std::atomic<unsigned> frames{0};
  std::atomic_bool given{false};
};
bool IRAM_ATTR next_buffer(esp_cam_ctlr_handle_t, esp_cam_ctlr_trans_t* trans, void* user) {
  auto& shot = *static_cast<Shot*>(user);
  if (shot.frames.fetch_add(1) >= kSettleFrames && !shot.given.exchange(true)) {
    trans->buffer = shot.buffer;
    trans->buflen = kBytes;
  }
  return false;
}
bool IRAM_ATTR picture_done(esp_cam_ctlr_handle_t, esp_cam_ctlr_trans_t* trans, void* user) {
  auto& shot = *static_cast<Shot*>(user);
  BaseType_t woken = pdFALSE;
  if (trans->buffer == shot.buffer) xSemaphoreGiveFromISR(shot.done, &woken);
  return woken == pdTRUE;
}

class Controller {
 public:
  ~Controller() {
    if (started_) (void)esp_cam_ctlr_stop(handle_);
    if (enabled_) (void)esp_cam_ctlr_disable(handle_);
    if (handle_) (void)esp_cam_ctlr_del(handle_);
    if (shot_.done) vSemaphoreDelete(shot_.done);
    if (shot_.buffer) {
      wipe_audio_bytes(picture());
      heap_caps_free(shot_.buffer);
    }
  }
  Step open() {
    esp_cam_ctlr_dvp_pin_config_t pins{};
    pins.data_width = CAM_CTLR_DATA_WIDTH_8;
    for (auto& pin : pins.data_io) pin = GPIO_NUM_NC;
    // CoreS3 schematic, as in M5Stack's camera example. The sensor has its own clock.
    constexpr gpio_num_t data[]{GPIO_NUM_39, GPIO_NUM_40, GPIO_NUM_41, GPIO_NUM_42,
                                GPIO_NUM_15, GPIO_NUM_16, GPIO_NUM_48, GPIO_NUM_47};
    std::copy(std::begin(data), std::end(data), std::begin(pins.data_io));
    pins.vsync_io = GPIO_NUM_46;
    pins.de_io = GPIO_NUM_38;
    pins.pclk_io = GPIO_NUM_45;
    pins.xclk_io = GPIO_NUM_NC;
    esp_cam_ctlr_dvp_config_t config{};
    config.clk_src = CAM_CLK_SRC_DEFAULT;
    config.h_res = kWidth;
    config.v_res = kHeight;
    config.input_data_color_type = config.output_data_color_type = CAM_CTLR_COLOR_YUV422_YUYV;
    config.cam_data_width = 8;
    config.dma_burst_size = 64;
    config.external_xtal = 1;
    config.pin = &pins;
    if (esp_cam_new_dvp_ctlr(&config, &handle_) != ESP_OK) return Step::controller;
    shot_.done = xSemaphoreCreateBinary();
    shot_.buffer = esp_cam_ctlr_alloc_buffer(handle_, kBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!shot_.done || !shot_.buffer) return Step::memory;
    esp_cam_ctlr_evt_cbs_t callbacks{};
    callbacks.on_get_new_trans = next_buffer;
    callbacks.on_trans_finished = picture_done;
    if (esp_cam_ctlr_register_event_callbacks(handle_, &callbacks, &shot_) != ESP_OK) return Step::controller;
    enabled_ = esp_cam_ctlr_enable(handle_) == ESP_OK;
    started_ = enabled_ && esp_cam_ctlr_start(handle_) == ESP_OK;
    return started_ ? Step::done : Step::controller;
  }
  bool wait(const std::atomic_bool& stop) {
    for (unsigned waited = 0; waited < kWaitMs && !stop.load(); waited += 20)
      if (xSemaphoreTake(shot_.done, pdMS_TO_TICKS(20)) == pdTRUE) return true;
    return false;
  }
  unsigned frames() const { return shot_.frames.load(); }
  std::span<uint8_t> picture() const { return {static_cast<uint8_t*>(shot_.buffer), kBytes}; }

 private:
  Shot shot_;
  esp_cam_ctlr_handle_t handle_ = nullptr;
  bool enabled_ = false, started_ = false;
};

// Every 16th pair of pixels is enough to tell a dark or broken picture.
void note_light(std::span<const uint8_t> yuyv) {
  uint64_t sum = 0, blue = 0, red = 0, differences = 0;
  uint32_t count = 0;
  int last = yuyv[0];
  for (std::size_t i = 0; i + 3 < yuyv.size(); i += 64, ++count) {
    sum += yuyv[i];
    blue += yuyv[i + 1];
    red += yuyv[i + 3];
    differences += static_cast<uint64_t>(std::abs(int{yuyv[i]} - std::exchange(last, int{yuyv[i]})));
  }
  LookTrace::bright = static_cast<uint32_t>(sum / count);
  LookTrace::spread = static_cast<uint32_t>(differences * 10 / count);
  LookTrace::blue = static_cast<uint32_t>(blue / count);
  LookTrace::red = static_cast<uint32_t>(red / count);
}

Step take(i2c_master_bus_handle_t bus, const std::atomic_bool& stop, std::vector<uint8_t>& jpeg) {
  Sensor sensor(bus);
  if (!sensor.start()) return Step::sensor;
  Controller controller; // Ends before the sensor's clock does.
  if (const auto step = controller.open(); step != Step::done) return step;
  const bool taken = controller.wait(stop);
  LookTrace::frames = controller.frames();
  if (!taken) return Step::frame;
  note_light(controller.picture());
  // Nothing at all to see, as in a dark room. Such a picture need not leave the robot.
  if (LookTrace::bright.load() <= kBlack && LookTrace::spread.load() == 0) return Step::dark;
  jpeg = encode_jpeg(controller.picture(), kWidth, kHeight, kQuality);
  return jpeg.empty() ? Step::encode : Step::done;
}
} // namespace

std::vector<uint8_t> k151_take_picture(i2c_master_bus_handle_t bus, const std::atomic_bool& stop) {
  std::vector<uint8_t> jpeg;
  if (stop.load() || !k151::is_registered_board_bus(bus)) return jpeg;
  const auto started = esp_timer_get_time();
  LookTrace::frames = LookTrace::bright = LookTrace::spread = LookTrace::blue = LookTrace::red = 0;
  const auto step = take(bus, stop, jpeg);
  LookTrace::bytes = static_cast<uint32_t>(jpeg.size());
  LookTrace::took_ms = static_cast<uint32_t>((esp_timer_get_time() - started) / 1000);
  LookTrace::step = static_cast<uint32_t>(step);
  ++LookTrace::attempts; // Two consecutive captures can take the same number of ms.
  return jpeg;
}

} // namespace stackchan::standalone
