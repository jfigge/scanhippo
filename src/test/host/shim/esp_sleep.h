/*
   shim/esp_sleep.h -- light sleep, modelled as a clock jump.

   The host cannot reproduce what sleeping costs or what it breaks, so this
   shim does not pretend to.  What it gives a test is the part that is
   checkable without hardware: that the firmware armed the wake sources it
   meant to, that entering sleep is reachable and how often, and that time
   passes across the call so the parked tick can be exercised.

   What it deliberately does NOT model is the interaction with the BLE
   controller.  That is the open question the bench has to answer, and a shim
   that returned success here would let a suite assert "the phone still
   connects" -- inventing the one answer nobody has yet.
*/
#ifndef HOST_ESP_SLEEP_H
#define HOST_ESP_SLEEP_H
#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"

typedef enum {
  ESP_SLEEP_WAKEUP_UNDEFINED,
  ESP_SLEEP_WAKEUP_ALL,
  ESP_SLEEP_WAKEUP_EXT0,
  ESP_SLEEP_WAKEUP_EXT1,
  ESP_SLEEP_WAKEUP_TIMER,
  ESP_SLEEP_WAKEUP_TOUCHPAD,
  ESP_SLEEP_WAKEUP_ULP,
  ESP_SLEEP_WAKEUP_GPIO,
  ESP_SLEEP_WAKEUP_UART,
  ESP_SLEEP_WAKEUP_WIFI,
  ESP_SLEEP_WAKEUP_COCPU,
  ESP_SLEEP_WAKEUP_COCPU_TRAP_TRIG,
  ESP_SLEEP_WAKEUP_BT,
} esp_sleep_source_t;

typedef esp_sleep_source_t esp_sleep_wakeup_cause_t;

struct SleepMock {
  uint32_t           lightSleeps  = 0;
  uint64_t           timerUs      = 0;
  esp_sleep_source_t cause        = ESP_SLEEP_WAKEUP_TIMER;
  bool               advanceClock = true;   // a test can pin the clock instead
};

extern SleepMock g_sleep;

// Declared, not defined here: Arduino.h owns the simulated clock, and this
// header must not depend on it (test_reset compiles without a sketch at all).
extern uint32_t g_millis;
extern uint32_t g_micros;

inline esp_err_t esp_sleep_enable_timer_wakeup(uint64_t time_in_us) {
  g_sleep.timerUs = time_in_us;
  return ESP_OK;
}

inline esp_err_t esp_sleep_enable_gpio_wakeup(void) { return ESP_OK; }

inline esp_err_t esp_sleep_disable_wakeup_source(esp_sleep_source_t source) {
  if (source == ESP_SLEEP_WAKEUP_TIMER) g_sleep.timerUs = 0;
  return ESP_OK;
}

inline esp_err_t esp_light_sleep_start(void) {
  g_sleep.lightSleeps++;
  if (g_sleep.advanceClock && g_sleep.timerUs) {
    uint32_t ms = (uint32_t)(g_sleep.timerUs / 1000ULL);
    g_millis += ms;
    g_micros += ms * 1000UL;
  }
  return ESP_OK;
}

inline esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause(void) { return g_sleep.cause; }

#endif
