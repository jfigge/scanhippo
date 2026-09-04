/*
   shim/driver/gpio.h -- just enough of the IDF GPIO API for the pin types and
   the light-sleep wake source.

   gpio_num_t is the point.  Every IDF call takes a RAW GPIO number and does
   NOT go through the Nano ESP32's Arduino pin remap -- the trap leader_sleep.ino
   documents at length, and the reason gpioOf() exists.  Hand D9 straight to one
   of these and you arm GPIO 9, which on the assembled leader is the red LED.

   So the wake pin is recorded here, raw, for a test to assert on.  Arduino.h
   carries the real remap table, which means a suite can check that what the
   firmware armed is the pad the wire is actually on rather than the pin number
   it was written with.
*/
#ifndef HOST_DRIVER_GPIO_H
#define HOST_DRIVER_GPIO_H
#include <stdint.h>
#include "../esp_err.h"

typedef int gpio_num_t;
#define GPIO_NUM_NC ((gpio_num_t)-1)

typedef enum {
  GPIO_INTR_DISABLE = 0,
  GPIO_INTR_POSEDGE,
  GPIO_INTR_NEGEDGE,
  GPIO_INTR_ANYEDGE,
  GPIO_INTR_LOW_LEVEL,
  GPIO_INTR_HIGH_LEVEL,
} gpio_int_type_t;

struct GpioMock {
  bool            wakeEnabled = false;
  gpio_num_t      wakePin     = GPIO_NUM_NC;   // raw GPIO, not an Arduino pin
  gpio_int_type_t wakeLevel   = GPIO_INTR_DISABLE;
};

extern GpioMock g_gpio;

inline esp_err_t gpio_wakeup_enable(gpio_num_t pin, gpio_int_type_t level) {
  g_gpio.wakeEnabled = true;
  g_gpio.wakePin     = pin;
  g_gpio.wakeLevel   = level;
  return ESP_OK;
}

inline esp_err_t gpio_wakeup_disable(gpio_num_t pin) {
  (void)pin;
  g_gpio.wakeEnabled = false;
  return ESP_OK;
}

#endif
