// Linker wrap for esp_wifi_start (platformio.ini [base] -Wl,--wrap).
//
// Applies the WiFi transmit power setting after every successful radio start:
// WiFi.begin()/softAP() and every reconnect go through esp_wifi_start(), and
// ESP-IDF resets the ceiling on some stop/start cycles, so a single call at
// boot would not stick. The first run records the radio's own ceiling so the
// "Default" choice can restore it after a lower one; a preference can only
// lower the board/radio ceiling, never raise it. A board profile's
// wifiMaxTxPower (BoardConfig.h) caps every choice, "Default" included: the
// EEGO A4 needs its stock 15 dBm limit or association times out while scans
// still work. Adapted from CrossInk
// 2c0d70567e (HalWifi.cpp). Not built for the simulator (build_src_filter).
#include <BoardConfig.h>
#include <Logging.h>
#include <esp_wifi.h>

#include <algorithm>

#include "CrossPointSettings.h"

namespace {
// quarter-dBm the radio reported before this firmware touched it; -1 = not yet read.
int8_t defaultTransmitPower = -1;

// The configured ceiling in quarter-dBm, capped by the board profile; 0 = leave
// the driver's default.
uint8_t requestedTransmitPower() {
  const uint8_t index = SETTINGS.wifiTransmitPower;
  const uint8_t user =
      index < CrossPointSettings::WIFI_TX_POWER_COUNT ? CrossPointSettings::WIFI_TX_POWER_LEVELS[index] : 0;
  const uint8_t board = BoardConfig::ACTIVE.wifiMaxTxPower;
  if (board == 0) return user;
  if (user == 0) return board;
  return std::min(user, board);
}
}  // namespace

extern "C" esp_err_t __real_esp_wifi_start();

extern "C" esp_err_t __wrap_esp_wifi_start() {
  const esp_err_t started = __real_esp_wifi_start();
  if (started != ESP_OK) return started;

  const uint8_t requested = requestedTransmitPower();
  // Untouched default: no extra driver calls on the common path.
  if (requested == 0 && defaultTransmitPower < 0) return ESP_OK;

  if (defaultTransmitPower < 0) {
    int8_t current = 0;
    const esp_err_t read = esp_wifi_get_max_tx_power(&current);
    // Valid range per esp_wifi_set_max_tx_power(): [8, 84] quarter-dBm.
    if (read != ESP_OK || current < 8 || current > 84) {
      LOG_ERR("WIFI", "Could not read the transmit power ceiling (%d, %d); leaving it alone", (int)read, (int)current);
      return ESP_OK;  // the radio is up; a missing limit is not a failed start
    }
    defaultTransmitPower = current;
  }

  const int8_t limit =
      requested == 0 ? defaultTransmitPower : std::min(defaultTransmitPower, static_cast<int8_t>(requested));
  const esp_err_t applied = esp_wifi_set_max_tx_power(limit);
  if (applied != ESP_OK) {
    LOG_ERR("WIFI", "Could not apply transmit power limit %d: %d", (int)limit, (int)applied);
    return ESP_OK;
  }
  LOG_INF("WIFI", "Transmit power limit: %d quarter-dBm%s", (int)limit, requested == 0 ? " (radio default)" : "");
  return ESP_OK;
}
