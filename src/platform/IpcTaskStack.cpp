// Linker wrap for xTaskCreatePinnedToCore (platformio.ini [base] -Wl,--wrap).
//
// The prebuilt ESP32-S3 Arduino libraries give the two core-to-core IPC tasks
// ("ipc0"/"ipc1") only 1 KiB of stack (CONFIG_ESP_IPC_TASK_STACK_SIZE=1024).
// GPIO interrupt setup runs on those tasks and can overflow one during a silent
// restart after a sync, crashing at boot. Espressif's fix raises the stack to
// 2 KiB (esp32-arduino-lib-builder #386); applying the minimum here keeps the
// prebuilt libraries (and the X4 Pro's USB support) instead of rebuilding the
// core. Costs at most 2 KiB of internal RAM on the S3 boards, nothing on the C3.
// Ported from CrossInk 1990a78f2c (fixes CrossInk #938).
#include <BoardConfig.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstring>

extern "C" BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t taskCode, const char* name, uint32_t stackDepth,
                                                     void* parameters, UBaseType_t priority, TaskHandle_t* createdTask,
                                                     BaseType_t coreId);

extern "C" BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t taskCode, const char* name, uint32_t stackDepth,
                                                     void* parameters, UBaseType_t priority, TaskHandle_t* createdTask,
                                                     BaseType_t coreId) {
#if FREEINK_MCU_S3
  constexpr uint32_t MIN_IPC_STACK_BYTES = 2048;
  if (stackDepth < MIN_IPC_STACK_BYTES && name && (std::strcmp(name, "ipc0") == 0 || std::strcmp(name, "ipc1") == 0)) {
    stackDepth = MIN_IPC_STACK_BYTES;
  }
#endif
  return __real_xTaskCreatePinnedToCore(taskCode, name, stackDepth, parameters, priority, createdTask, coreId);
}
