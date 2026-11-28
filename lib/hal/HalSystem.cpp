#include "HalSystem.h"

#include <BoardConfig.h>
#include <esp_mac.h>
#include <esp_system.h>

#include <string>

#include "Arduino.h"
#include "HalStorage.h"
#include "Logging.h"
#include "esp_debug_helpers.h"
#include "esp_memory_utils.h"
#include "esp_private/esp_cpu_internal.h"
#include "esp_private/esp_system_attr.h"
#include "esp_private/panic_internal.h"
#include "freertos/task.h"
#if CONFIG_IDF_TARGET_ARCH_RISCV && CONFIG_ESP_SYSTEM_HW_STACK_GUARD && __has_include("esp_private/hw_stack_guard.h")
#define HAL_SYSTEM_HW_STACK_BOUNDS 1
#include "esp_private/hw_stack_guard.h"
#else
#define HAL_SYSTEM_HW_STACK_BOUNDS 0
#endif

// sdkconfig.h (via Arduino.h above) defines the CONFIG_* this gate reads.
#if defined(BOARD_HAS_PSRAM) && CONFIG_IDF_TARGET_ESP32S3 && CONFIG_SPIRAM_BOOT_INIT && !defined(SIMULATOR)
#define HAL_SYSTEM_LATE_PSRAM_INIT 1
#include "esp32-hal-psram.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#else
#define HAL_SYSTEM_LATE_PSRAM_INIT 0
#endif

#define MAX_PANIC_STACK_DEPTH 32

RTC_NOINIT_ATTR char panicMessage[256];
RTC_NOINIT_ATTR HalSystem::StackFrame panicStack[MAX_PANIC_STACK_DEPTH];
// The task that was running and, on the C3, the hardware stack guard's bounds
// for it: a stack overflow report then names the task and shows how far past
// its stack the SP went (CrossInk 2d15e4809d). Valid only with the magic set.
constexpr uint32_t PANIC_TASK_MAGIC = 0x5441534B;  // "TASK"
RTC_NOINIT_ATTR char panicTaskName[16];
RTC_NOINIT_ATTR uint32_t panicStackMin;
RTC_NOINIT_ATTR uint32_t panicStackMax;
RTC_NOINIT_ATTR uint32_t panicTaskCaptured;

extern "C" {

void __real_panic_abort(const char* message);
void __real_panic_print_backtrace(const void* frame, int core);

static DRAM_ATTR const char PANIC_REASON_UNKNOWN[] = "(unknown panic reason)";
void IRAM_ATTR __wrap_panic_abort(const char* message) {
  if (!message) message = PANIC_REASON_UNKNOWN;
  // IRAM-safe bounded copy (strncpy is not IRAM-safe in panic context)
  int i = 0;
  for (; i < (int)sizeof(panicMessage) - 1 && message[i]; i++) {
    panicMessage[i] = message[i];
  }
  panicMessage[i] = '\0';

  __real_panic_abort(message);
}

void IRAM_ATTR __wrap_panic_print_backtrace(const void* frame, int core) {
  if (!frame) {
    __real_panic_print_backtrace(frame, core);
    return;
  }
  for (size_t i = 0; i < MAX_PANIC_STACK_DEPTH; i++) {
    panicStack[i].sp = 0;
  }

  // The same panic-handler APIs IDF's own serial diagnostics use: no stack
  // watermark scan, no allocation, no scheduler lock in a panic.
  panicTaskName[0] = '\0';
  panicStackMin = panicStackMax = 0;
  if (core >= 0 && core < portNUM_PROCESSORS) {
#if HAL_SYSTEM_HW_STACK_BOUNDS
    esp_hw_stack_guard_get_bounds(core, &panicStackMin, &panicStackMax);
#endif
    const TaskHandle_t task = xTaskGetCurrentTaskHandleForCore(core);
    if (task && esp_ptr_in_dram(task)) {
      const char* name = pcTaskGetName(task);
      size_t i = 0;
      for (; name && i < sizeof(panicTaskName) - 1 && esp_ptr_in_dram(name + i) && name[i]; ++i) {
        panicTaskName[i] = name[i];
      }
      panicTaskName[i] = '\0';
    }
  }
  panicTaskCaptured = PANIC_TASK_MAGIC;

  // Copied from components/esp_system/port/arch/riscv/panic_arch.c.
  // The exception frame layout is architecture-specific: RISC-V (C3) names the
  // stack pointer `sp`, Xtensa (S3) passes it in register a1.
#if CONFIG_IDF_TARGET_ESP32S3
  uint32_t sp = (uint32_t)((XtExcFrame*)frame)->a1;
#else
  uint32_t sp = (uint32_t)((RvExcFrame*)frame)->sp;
#endif
  const int per_line = 8;
  int depth = 0;
  for (int x = 0; x < 1024; x += per_line * sizeof(uint32_t)) {
    uint32_t* spp = (uint32_t*)(sp + x);
    // panic_print_hex(sp + x);
    // panic_print_str(": ");
    panicStack[depth].sp = sp + x;
    for (int y = 0; y < per_line; y++) {
      // panic_print_str("0x");
      // panic_print_hex(spp[y]);
      // panic_print_str(y == per_line - 1 ? "\r\n" : " ");
      panicStack[depth].spp[y] = spp[y];
    }

    depth++;
    if (depth >= MAX_PANIC_STACK_DEPTH) {
      break;
    }
  }

  __real_panic_print_backtrace(frame, core);
}
}

namespace HalSystem {

void begin() {
#if HAL_SYSTEM_LATE_PSRAM_INIT
  // X4 Pro / X4C: an SD-card or OTA update replaces only the app and keeps the
  // installed bootloader. With an older bootloader the app's boot-time PSRAM
  // init can fail and, because this SDK sets CONFIG_SPIRAM_IGNORE_NOTFOUND,
  // the board boots with no PSRAM heap at all, so every PSRAM-gated feature
  // (vector fonts, plugins, big caches) silently degrades or OOMs. Retry the
  // init once here, early in setup() before anything sizes itself off PSRAM.
  // Costs nothing when PSRAM came up normally (one heap_caps query).
  if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
    const esp_err_t initResult = esp_psram_is_initialized() ? ESP_OK : esp_psram_init();
    if (initResult != ESP_OK) {
      LOG_ERR("HAL", "PSRAM initialization failed: %d", static_cast<int>(initResult));
    } else if (!psramInit() || !psramAddToHeap()) {
      LOG_ERR("HAL", "Could not add PSRAM to heap");
    } else {
      LOG_INF("HAL", "Initialized PSRAM for app-only firmware update");
    }
  }
#endif
  // This is mostly for the first boot, we need to initialize the panic info and logs to empty state
  // If we reboot from a panic state, we want to keep the panic info until we successfully dump it to the SD card, use
  // `clearPanic()` to clear it after dumping
  if (!isRebootFromPanic()) {
    clearPanic();
  } else {
    // Panic reboot: preserve logs and panic info, but clamp logHead in case the
    // panic occurred before begin() ever ran (e.g. in a static constructor).
    // If logHead was out of range, logMessages is also garbage — clear it so
    // getLastLogs() does not dump corrupt data into the crash report.
    if (sanitizeLogHead()) {
      clearLastLogs();
    }
  }
}

void checkPanic() {
  if (isRebootFromPanic()) {
    auto panicInfo = getPanicInfo(true);
    auto file = Storage.open("/crash_report.txt", O_WRITE | O_CREAT | O_TRUNC);
    if (file) {
      file.write(panicInfo.c_str(), panicInfo.size());
      file.close();
      LOG_INF("SYS", "Dumped panic info to SD card");
    } else {
      LOG_ERR("SYS", "Failed to open crash_report.txt for writing");
    }
  }
}

void clearPanic() {
  panicMessage[0] = '\0';
  panicTaskName[0] = '\0';
  panicStackMin = panicStackMax = 0;
  panicTaskCaptured = 0;
  for (size_t i = 0; i < MAX_PANIC_STACK_DEPTH; i++) {
    panicStack[i].sp = 0;
  }
  clearLastLogs();
}

std::string getPanicInfo(bool full) {
  if (!full) {
    return panicMessage;
  } else {
    std::string info;

    info += "CrossPoint version: " CROSSPOINT_VERSION;
    info += "\n\nPanic reason: " + std::string(panicMessage);

    auto toHex = [](uint32_t value) {
      char buffer[9];
      snprintf(buffer, sizeof(buffer), "%08X", value);
      return std::string(buffer);
    };
    if (panicTaskCaptured == PANIC_TASK_MAGIC) {
      info += "\n\nDetected in task: ";
      info += panicTaskName[0] ? panicTaskName : "(unavailable)";
      info += "\nStack bounds (hardware guard): ";
      if (panicStackMin < panicStackMax) {
        info += "0x" + toHex(panicStackMin) + " - 0x" + toHex(panicStackMax);
      } else {
        info += "(unavailable)";
      }
    }
    info += "\n\nLast logs:\n" + getLastLogs();
    info += "\n\nStack memory:\n";
    for (size_t i = 0; i < MAX_PANIC_STACK_DEPTH; i++) {
      if (panicStack[i].sp == 0) {
        break;
      }
      info += "0x" + toHex(panicStack[i].sp) + ": ";
      for (size_t j = 0; j < 8; j++) {
        info += "0x" + toHex(panicStack[i].spp[j]) + " ";
      }
      info += "\n";
    }

    return info;
  }
}

bool isRebootFromPanic() {
  const auto resetReason = esp_reset_reason();
  // Watchdog resets count as panics: the loop-task WDT (armed in setup())
  // panics when the main loop wedges, and its trace shows where it was stuck.
  return resetReason == ESP_RST_PANIC || resetReason == ESP_RST_CPU_LOCKUP || resetReason == ESP_RST_TASK_WDT ||
         resetReason == ESP_RST_INT_WDT;
}

namespace {
// Identifier tokens, not prose: they match the ESP-IDF enum names so a support
// report can be matched against the IDF docs. Deliberately untranslated.
const char* resetReasonName(const esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:
      return "POWERON";
    case ESP_RST_EXT:
      return "EXT";
    case ESP_RST_SW:
      return "SW";
    case ESP_RST_PANIC:
      return "PANIC";
    case ESP_RST_INT_WDT:
      return "INT_WDT";
    case ESP_RST_TASK_WDT:
      return "TASK_WDT";
    case ESP_RST_WDT:
      return "WDT";
    case ESP_RST_DEEPSLEEP:
      return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:
      return "BROWNOUT";
    case ESP_RST_SDIO:
      return "SDIO";
    case ESP_RST_USB:
      return "USB";
    case ESP_RST_JTAG:
      return "JTAG";
    case ESP_RST_EFUSE:
      return "EFUSE";
    case ESP_RST_PWR_GLITCH:
      return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP:
      return "CPU_LOCKUP";
    default:
      return "UNKNOWN";
  }
}

const char* displayControllerName(const BoardConfig::DisplayController controller) {
  switch (controller) {
    case BoardConfig::DisplayController::SSD1677:
      return "SSD1677";
    case BoardConfig::DisplayController::UC8253:
      return "UC8253";
    case BoardConfig::DisplayController::ED2208:
      return "ED2208";
    case BoardConfig::DisplayController::LgfxEpd:
      return "LGFX EPD";
    case BoardConfig::DisplayController::IT8951:
      return "IT8951";
    case BoardConfig::DisplayController::UC8279:
      return "UC8279";
    case BoardConfig::DisplayController::UC8179:
      return "UC8179";
    case BoardConfig::DisplayController::UC8279C:
      return "UC8279C";
    default:
      return "?";
  }
}
}  // namespace

DeviceInfo getDeviceInfo() {
  DeviceInfo info;
  const auto& board = BoardConfig::ACTIVE;
  info.boardName = board.name ? board.name : "";
  info.displayController = displayControllerName(board.displayController);
  info.displayWidth = board.displayWidth;
  info.displayHeight = board.displayHeight;

  info.chipModel = ESP.getChipModel();
  info.chipRevision = ESP.getChipRevision();
  info.cpuMHz = static_cast<uint16_t>(ESP.getCpuFreqMHz());
  info.flashBytes = ESP.getFlashChipSize();
  info.psramBytes = ESP.getPsramSize();  // 0 when the board has none
  info.uptimeSeconds = static_cast<uint32_t>(millis() / 1000UL);

  const esp_reset_reason_t reason = esp_reset_reason();
  info.resetReason = resetReasonName(reason);
  info.resetReasonCode = static_cast<uint8_t>(reason);

  // eFuse read: no WiFi/BLE init, no heap.
  info.macValid = esp_read_mac(info.mac, ESP_MAC_WIFI_STA) == ESP_OK;
  return info;
}

}  // namespace HalSystem
