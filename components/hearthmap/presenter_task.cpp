#include "presenter_task.h"

#include "esphome/core/hal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace esphome::hearthmap_panel {

// Recursive: the main loop may write the table (a revoke) while it holds the lock for a flush,
// should LVGL ever invalidate there; the same task taking it again must not deadlock.
BusMutex::BusMutex() : mutex_(xSemaphoreCreateRecursiveMutex()) {}

BusMutex::~BusMutex() {
  if (mutex_ != nullptr) vSemaphoreDelete(static_cast<SemaphoreHandle_t>(mutex_));
}

void BusMutex::lock() {
  if (mutex_ != nullptr)
    (void)xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY);
}

void BusMutex::unlock() {
  if (mutex_ != nullptr) (void)xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(mutex_));
}

PresenterTask::~PresenterTask() {
  if (task_ != nullptr) vTaskDelete(static_cast<TaskHandle_t>(task_));
}

bool PresenterTask::start(int core) {
  if (task_ != nullptr) return true;
  TaskHandle_t handle = nullptr;
  const BaseType_t ok = xTaskCreatePinnedToCore(&PresenterTask::body, "hm_present", kStackBytes,
                                                this, 2, &handle, static_cast<BaseType_t>(core));
  if (ok != pdPASS || handle == nullptr) return false;
  task_ = handle;
  core_ = core;
  return true;
}

std::uint32_t PresenterTask::stack_free() const {
  if (task_ == nullptr) return 0;
  // ESP-IDF's FreeRTOS counts stacks in bytes (StackType_t is uint8_t).
  return static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(static_cast<TaskHandle_t>(task_)) *
                                    sizeof(StackType_t));
}

void PresenterTask::go() {
  if (task_ != nullptr) xTaskNotifyGive(static_cast<TaskHandle_t>(task_));
}

void PresenterTask::body(void* self) {
  auto* t = static_cast<PresenterTask*>(self);
  (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // go()
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    t->player_->tick(millis());
    // After a tick that ran long the next ones come at once until the period catches up; they
    // find nothing new to push, since the clock, not the tick count, chooses the frames.
    vTaskDelayUntil(&last, pdMS_TO_TICKS(kTickMs));
  }
}

}  // namespace esphome::hearthmap_panel
