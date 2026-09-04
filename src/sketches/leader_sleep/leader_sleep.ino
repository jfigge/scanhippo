/*
   leader_sleep.ino -- sleep-mode bench sketch, Arduino Nano ESP32

   A standalone rig for the two sleep states the leader will eventually need,
   with none of the CAN or BLE machinery in the way.  Ground a pin, watch the
   board go quiet, ground another, watch it come back -- and read the wake
   cause on the console so you know it slept for the reason you think it did.

     D7 low  ->  light sleep.  CPU stops, SRAM and every peripheral register
                 survive, and esp_light_sleep_start() returns to the next
                 statement.  The sketch picks up mid-loop with its variables
                 intact.
     D4 low  ->  deep sleep.  Everything outside the RTC domain is powered
                 down and the wake path is a reset: setup() runs again from
                 the top.  Only RTC_DATA_ATTR variables cross the gap.
     D3 low  ->  wake, from either state.

   All three are INPUT_PULLUP, so each one wants nothing but a switch or
   jumper to GND.  No external resistors.

   Why the two states are worth separating
   ---------------------------------------
   ESP32-S3 datasheet figures, same tables leader.ino quotes:

       80 MHz, WAITI (Table 5-9)      22.0  mA     the sketch's idle floor
       Light sleep   (Table 5-10)      240  uA     ~92x below that
       Deep sleep, RTC timer + RTC
         memory      (Table 5-10)        7  uA     ~3100x below that

   The price is on the other side of the ledger.  Light sleep resumes in about
   a millisecond with all state intact; deep sleep costs a full reset through
   the second-stage bootloader -- hundreds of milliseconds -- and it costs you
   your SRAM.  For a dongle that has to answer a phone promptly, light sleep
   is the one that pays for itself between BLE connection events; deep sleep
   is for the ignition-off case where nothing is expected to answer at all.

   The deep-sleep figure above is the SoC alone, and on a stock board you will
   not measure anything close to it: the carrier's DC-DC, USB bridge and
   indicator LEDs all keep drawing, and on a board designed for convenience
   rather than power they dominate the SoC by orders of magnitude.

   THE ASSEMBLED LEADER IS NO LONGER STOCK.  Its 3V3 solder jumper -- on the
   underside, between the on-board step-down converter and the 3V3 rail -- has
   been cut, and the board is fed regulated 3.3 V on the 3V3 pin from the
   supply in docs/can-monitor-power-schematics.md.  That was necessary rather
   than optional: that supply outputs 3.3 V, VIN wants 6-21 V, and driving 3V3
   while the on-board converter is still connected means back-feeding the
   output of an active buck.

   So the converter is out of the path and its quiescent current with it.  What
   is left on the board has not been measured, and is worth measuring before it
   is assumed away -- the power LED in particular, if it sits on the 3V3 rail
   rather than upstream of the jumper.  Measure in the 3.3 V lead; there is no
   longer a 5 V one.

   This sketch is still here to prove the firmware transitions, not to hit a
   current target -- but on the modified board the target is now reachable
   enough to be worth aiming at.

   Pin numbers, again
   ------------------
   Same trap leader.ino calls out.  The Nano ESP32 has two core mappings, and
   the Dn constants paper over the difference for pinMode/digitalRead only.
   The sleep API does not go through the pin remap -- esp_sleep_enable_ext0_
   wakeup(), gpio_wakeup_enable() and everything in driver/rtc_io.h take raw
   gpio_num_t.  Hand one of them a bare D3 under Arduino's core and you arm
   GPIO 3, which is A2, and the board sleeps forever.

   So every sleep call below goes through gpioOf(), and setup() prints what it
   resolved.  Read that line on the console rather than trusting this comment:

       D7 -> GPIO 10      D4 -> GPIO 7      D3 -> GPIO 6

   Console, 115200.  Note that sleeping breaks the USB CDC link both ways: the
   port drops when the peripheral loses its clock and re-enumerates on wake,
   so your terminal will need reopening after a deep sleep, and may need it
   after a light sleep.  Host USB traffic is also a known reason light sleep
   returns immediately -- if that happens the printed wake cause will not say
   GPIO, which is exactly the point of printing it.  Test on external power
   when you want a clean run.
*/

#include <Arduino.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include "leader_sleep_types.h"

#if !defined(ARDUINO_NANO_ESP32)
  #error "Select Tools > Board > Arduino Nano ESP32. The pin and sleep assumptions in this sketch are board-specific."
#endif

// ---------------------------------------------------------------- config

const uint8_t LIGHT_SLEEP_PIN = D7;   // falling edge -> light sleep
const uint8_t DEEP_SLEEP_PIN  = D4;   // falling edge -> deep sleep
const uint8_t WAKE_PIN        = D3;   // held low     -> wake

const unsigned long DEBOUNCE_MS   = 30;    // matches leader.ino
const unsigned long RELEASE_MS    = 5000;  // give up waiting for D3 to lift
const uint8_t       CPU_MHZ       = 80;    // 28.4 mA active / 22.0 mA WAITI

/*
   Status LED.  Lit while awake, dark while asleep -- which is the only
   feedback you get once the USB CDC link has dropped.

   The Nano ESP32's RGB LED is on the module rather than the header, so using
   it does not disturb anything wired to D2-D13.  LED_BUILTIN would: it is
   D13, which is also the SPI clock feeding the MCP2515 on the assembled
   leader.

   Deliberately not wrapped in `#if defined(LED_BLUE)`.  LED_BLUE is a
   `static constexpr uint8_t` on this core, not a macro, so the preprocessor
   cannot see it -- that test is silently false and would quietly fall through
   to a D13 fallback.  Same trap leader.ino documents for D7.  The #error
   above already guarantees this is a Nano ESP32, so the constant is there.

   The RGB LED is common-anode: LOW lights it.
*/
const uint8_t STATUS_LED = LED_BLUE;
const uint8_t LED_ON     = LOW;
const uint8_t LED_OFF    = HIGH;

// ------------------------------------------------------------ pin plumbing

/*
   Arduino pin number -> raw GPIO, for the sleep API.

   digitalPinToGPIONumber() is safe to call unconditionally.  The core gates it
   on `BOARD_HAS_PIN_REMAP && !BOARD_USES_HW_GPIO_NUMBERS` -- both halves, not
   just the first -- and supplies a pass-through macro in the other branch, so
   the name always resolves.  Verified against this core's own table
   (variants/arduino_nano_nora/io_pin_remap.cpp):

       remapped numbering   D3 = 3  -> GPIO 6    D4 = 4  -> GPIO 7    D7 = 7  -> GPIO 10
       Tools > Pin Numbering
         "By GPIO number"   D3 = 6  -> GPIO 6    D4 = 7  -> GPIO 7    D7 = 10 -> GPIO 10

   Both columns land on the same three pads, which is the whole point: the
   sketch keeps working if someone flips that menu.  All three are <= 21 and
   therefore RTC-capable on the S3, which is what ext0 needs from D3.
*/
static gpio_num_t gpioOf(uint8_t arduinoPin) {
  return (gpio_num_t)digitalPinToGPIONumber(arduinoPin);
}

static gpio_num_t gLight, gDeep, gWake;   // resolved once in setup()

static Trigger lightTrig = { LIGHT_SLEEP_PIN, HIGH, HIGH, 0, false };
static Trigger deepTrig  = { DEEP_SLEEP_PIN,  HIGH, HIGH, 0, false };

static bool fell(Trigger &t) {
  uint8_t now = digitalRead(t.pin);

  if (now != t.lastRead) {
    t.lastRead = now;
    t.tChange  = millis();
    return false;
  }
  if (now == t.stable || millis() - t.tChange < DEBOUNCE_MS) return false;

  t.stable = now;
  if (now == HIGH) { t.armed = true; return false; }

  if (!t.armed) return false;      // was grounded at boot; ignore until lifted
  t.armed = false;
  return true;
}

/*
   Both sleep states wake on a *level* on D3, not an edge -- that is all the
   hardware offers for a sleep source.  So entering sleep while D3 is still
   held down arms a condition that is already true, and the part wakes
   immediately with nothing to show for the trip.

   Wait for the release instead, and refuse to sleep if it never comes.  A
   stuck-low D3 is a wiring fault, and reporting it beats a sleep that looks
   like it did not happen.
*/
static bool waitForWakePinRelease() {
  unsigned long t0 = millis();

  while (digitalRead(WAKE_PIN) == LOW) {
    if (millis() - t0 > RELEASE_MS) return false;
    delay(5);
  }
  delay(DEBOUNCE_MS);
  return digitalRead(WAKE_PIN) == HIGH;
}

static const char *causeName(esp_sleep_wakeup_cause_t c) {
  switch (c) {
    case ESP_SLEEP_WAKEUP_EXT0:     return "EXT0 (D3 low, deep sleep path)";
    case ESP_SLEEP_WAKEUP_EXT1:     return "EXT1";
    case ESP_SLEEP_WAKEUP_GPIO:     return "GPIO (D3 low, light sleep path)";
    case ESP_SLEEP_WAKEUP_TIMER:    return "timer";
    case ESP_SLEEP_WAKEUP_UART:     return "UART";
    case ESP_SLEEP_WAKEUP_ULP:      return "ULP";
    case ESP_SLEEP_WAKEUP_UNDEFINED:return "not a sleep wake (power-on or reset)";
    default:                        return "other";
  }
}

// ------------------------------------------------------------- sleep states

/*
   Light sleep.

   Digital pad configuration -- including the internal pull-ups -- is retained
   across light sleep, so D3 stays pulled high on its own and there is nothing
   to do in the RTC domain.  gpio_wakeup_enable() plus esp_sleep_enable_gpio_
   wakeup() is the light-sleep path, and it works on any GPIO rather than only
   the RTC-capable ones.

   Level-triggered is the only choice the silicon gives for a sleep source;
   GPIO_INTR_LOW_LEVEL is what "D3 low wakes it" compiles down to.
*/
static void enterLightSleep() {
  if (!waitForWakePinRelease()) {
    Serial.println(F("light sleep: refused -- D3 is still low, would wake instantly"));
    return;
  }

  Serial.println(F("light sleep: entering, ground D3 to wake"));
  Serial.flush();
  digitalWrite(STATUS_LED, LED_OFF);

  gpio_wakeup_enable(gWake, GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();

  esp_light_sleep_start();          // returns here on wake, state intact

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();

  gpio_wakeup_disable(gWake);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);

  digitalWrite(STATUS_LED, LED_ON);
  Serial.print(F("light sleep: resumed, cause = "));
  Serial.println(causeName(cause));
}

/*
   Deep sleep.  Does not return -- the wake path is a reset.

   Three things have to be set up before the lights go out:

     1. The digital-domain pull-up on D3 dies with the digital domain, so the
        pin would float and the wake level would be noise.  rtc_gpio_pullup_en()
        re-establishes it in the RTC domain, which stays powered.  ext0 forces
        ESP_PD_DOMAIN_RTC_PERIPH on for us, so the pull-up survives -- that is
        also why ext0 does not reach the bare 7 uA figure.  See the weaknesses
        note at the foot of this file.

     2. ext0 is the single-pin wake source and needs an RTC-capable GPIO.  On
        the ESP32-S3 that is GPIO 0-21, so D3 (GPIO 6) qualifies -- but the
        check is cheap and the failure mode is a board that never wakes, so
        it is made explicitly rather than assumed.

     3. D7 and D4 have no job once we are asleep.  rtc_gpio_isolate() takes
        each pad off every internal circuit so a jumper still sitting on one
        of them cannot sink current through a pull-up all night.
*/
static void enterDeepSleep() {
  if (!rtc_gpio_is_valid_gpio(gWake)) {
    Serial.print(F("deep sleep: refused -- GPIO "));
    Serial.print((int)gWake);
    Serial.println(F(" is not an RTC pin, ext0 cannot wake it"));
    return;
  }
  if (!waitForWakePinRelease()) {
    Serial.println(F("deep sleep: refused -- D3 is still low, would wake instantly"));
    return;
  }

  Serial.println(F("deep sleep: entering, ground D3 to wake (board will reset)"));
  Serial.flush();
  delay(50);                        // let the USB CDC drain before it dies
  digitalWrite(STATUS_LED, LED_OFF);

  rtc_gpio_pullup_en(gWake);
  rtc_gpio_pulldown_dis(gWake);
  esp_sleep_enable_ext0_wakeup(gWake, 0);   // 0 = wake on low

  rtc_gpio_isolate(gLight);
  rtc_gpio_isolate(gDeep);

  esp_deep_sleep_start();
  // not reached
}

// -------------------------------------------------------------------- boot

/*
   Survives deep sleep because it lives in RTC slow memory (8 KB on the S3)
   rather than SRAM.  It is here to make the distinction visible: light sleep
   leaves this alone because it never resets, deep sleep increments it every
   time, and an ordinary variable would read zero after both.
*/
RTC_DATA_ATTR uint32_t deepWakeCount = 0;

void setup() {
  gLight = gpioOf(LIGHT_SLEEP_PIN);
  gDeep  = gpioOf(DEEP_SLEEP_PIN);
  gWake  = gpioOf(WAKE_PIN);

  /*
     rtc_gpio_isolate() enables the pad hold as part of its job, and the RTC
     domain is not reset by a deep-sleep wake -- so on the second and every
     later boot D7 and D4 arrive still held and pinMode() would have no
     effect.  Releasing the hold and handing the pads back to the digital GPIO
     matrix is a no-op on a cold boot and the difference between working and
     not on a warm one.
  */
  for (gpio_num_t g : { gLight, gDeep, gWake }) {
    if (rtc_gpio_is_valid_gpio(g)) {
      rtc_gpio_hold_dis(g);
      rtc_gpio_deinit(g);
    }
  }

  pinMode(LIGHT_SLEEP_PIN, INPUT_PULLUP);
  pinMode(DEEP_SLEEP_PIN,  INPUT_PULLUP);
  pinMode(WAKE_PIN,        INPUT_PULLUP);

  pinMode(STATUS_LED, OUTPUT);
  digitalWrite(STATUS_LED, LED_ON);

  setCpuFrequencyMhz(CPU_MHZ);

  Serial.begin(115200);
  while (!Serial && millis() < 3000) delay(10);   // USB re-enumerates on wake

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  if (cause == ESP_SLEEP_WAKEUP_EXT0) deepWakeCount++;

  Serial.println();
  Serial.println(F("leader_sleep -- Nano ESP32 sleep bench"));
  Serial.print(F("  boot cause      : "));
  Serial.println(causeName(cause));
  Serial.print(F("  deep-sleep wakes: "));
  Serial.println(deepWakeCount);
  Serial.print(F("  CPU             : "));
  Serial.print(getCpuFrequencyMhz());
  Serial.println(F(" MHz"));

  // Print what the sleep API will actually be handed, not what the header says.
  Serial.print(F("  D7 light sleep  : GPIO ")); Serial.println((int)gLight);
  Serial.print(F("  D4 deep sleep   : GPIO ")); Serial.println((int)gDeep);
  Serial.print(F("  D3 wake         : GPIO ")); Serial.println((int)gWake);

  Serial.println(F("  all three INPUT_PULLUP -- short to GND to trigger"));
  Serial.println(F("awake"));
}

void loop() {
  if (fell(lightTrig)) enterLightSleep();
  if (fell(deepTrig))  enterDeepSleep();

  /*
     delay() is vTaskDelay on this core, so the idle task actually reaches
     WAITI here -- 22.0 mA instead of 28.4 -- rather than spinning on
     digitalRead().  2 ms is well inside the 30 ms debounce window, so it
     costs nothing in responsiveness.
  */
  delay(2);
}

/*
   Weaknesses, as built
   --------------------
   1. ext0 keeps the RTC peripheral domain powered so the internal pull-up on
      D3 survives, and that domain's quiescent draw sits on top of the 7 uA
      datasheet floor.  The drop-in fix, when the current actually matters:
      fit an external 100k pull-up on D3, switch to

          esp_sleep_enable_ext1_wakeup(1ULL << gWake, ESP_EXT1_WAKEUP_ANY_LOW);

      and let RTC_PERIPH power down.  100k against a 7 uA budget is 33 uA at
      3.3 V while the switch is closed and zero while it is open, which is the
      right trade only because the switch is closed for milliseconds.  It is
      not done here because this sketch is meant to run on a bare board with
      nothing but jumper wires.

   2. There is no timer wake on either state.  If D3 is never grounded the
      board sleeps until it is power-cycled, and in deep sleep that is a board
      that looks dead.  Add esp_sleep_enable_timer_wakeup() alongside the pin
      source for anything that ships -- wake sources are OR'd, so it costs one
      line and gives you a heartbeat that proves the part is alive.

   3. The edge-plus-arming rule means a trigger held low across a deep sleep
      does not fire again on the next boot until it is lifted, because `armed`
      lives in SRAM and starts false. That is the intended behaviour for a
      jumper, but if these pins ever become real signals rather than a bench
      switch, decide deliberately whether a level that is still asserted after
      a wake should mean "sleep again" -- and if so, move `armed` to
      RTC_DATA_ATTR so the pre-sleep state survives with it.

   4. Nothing here coexists with BLE yet. The leader's automatic light sleep
      is managed by the controller between connection events; a manual
      esp_light_sleep_start() underneath a live BLE link will drop the link
      unless the sleep is short enough to fall inside the connection interval.
      Fold this into leader.ino through esp_pm_configure(), not by calling
      esp_light_sleep_start() from its loop.
*/
