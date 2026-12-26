// SPDX-License-Identifier: MIT
#include "k151_device_provision.hpp"

#include "audio_wipe.hpp"
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <memory>

namespace stackchan::standalone {

ProvisionLoad K151DeviceProvision::load(RuntimeSecrets& secrets, DeviceSettings& settings) {
  const auto* app = esp_ota_get_running_partition();
  if (!app || app->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_1 ||
      app->size < provision::kSectorBytes) return ProvisionLoad::damaged;
  const auto release = [](uint8_t* bytes) {
    wipe_audio_bytes({bytes, provision::kSectorBytes});
    heap_caps_free(bytes);
  };
  const std::unique_ptr<uint8_t, decltype(release)> sector(
      static_cast<uint8_t*>(heap_caps_malloc(provision::kSectorBytes,
                                              MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)), release);
  if (!sector) return ProvisionLoad::damaged;
  if (esp_partition_read(app, app->size - provision::kSectorBytes, sector.get(),
                         provision::kSectorBytes) != ESP_OK) return ProvisionLoad::damaged;
  return provision::parse({sector.get(), provision::kSectorBytes}, board_, secrets, settings);
}

} // namespace stackchan::standalone
