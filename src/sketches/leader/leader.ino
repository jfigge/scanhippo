/*
   leader.ino -- OBD-II tester, Arduino Nano ESP32

   The step up from the button demo: every command is now a transaction with
   a reply and a deadline, not a frame fired into the dark.  The old buttons
   still toggle the follower LEDs, but they do it through service 08 and
   report whether the node actually acknowledged -- so an unplugged follower
   now reads as "no response" instead of looking identical to success.

   Three things here are the real groundwork for the phone app:

     1. Eight independent reassembly channels, one per possible ECU.  A
        broadcast on 0x7DF can put two segmented replies on the wire at the
        same time; one shared buffer would splice them into nonsense.
     2. Hardware acceptance filters, so this survives a real bus.  See the
        arithmetic in setup().
     3. All output goes through `io`, a Print*.  Swapping Serial for a BLE
        characteristic is a one-line change, because nothing below this
        comment knows which one it is talking to.

   THE NODE BOOTS PASSIVE.  The controller is installed in TWAI listen-only
   mode on every power-up, with the transceiver's S pin asserted alongside it,
   and stays there until somebody asks for `mode write` -- which is never
   remembered, so the next boot is passive again.  Nothing is
   transmitted in that state: no frames, no ACK bits, no error frames.  See
   BusMode.h for why the state has nowhere to be saved to, rather than merely
   not being saved.

   Serial console, 115200 -- type `help`.

   Wiring
     CAN Pal  VIN -> 3V3, GND -> GND        (Adafruit 5708, TJA1051T/3)
              RX  -> D9,  TX  -> D10, S -> D11
              CANH/CANL to the bus; on-board termination switch ON at the two
              ends of the run and OFF at anything in the middle
     Buttons  D3 -> button -> GND,  D4 -> button -> GND  (internal pull-ups)
     LEDs     D5 -> 220R -> green anode -> GND    confirmation
              D6 -> 220R -> red   anode -> GND    errors
     Accessory D8 -> the car's accessory sense, ACTIVE LOW (see below), or a
              button to GND on the bench -- the two read identically
     Recovery D7 -> jumper -> GND, held 3 s, erases every BLE bond
              (internal pull-up; leave it open in normal use)

   Note on levels: the ESP32-S3 pins are not 5V tolerant, and with this module
   they do not have to be.  The CAN Pal takes 3.3 V in, runs its own charge
   pump to make the 5 V the transceiver wants, and holds V_IO at 3.3 V so RXD
   comes back at 3.3 V.  Nothing on the header drives 5 V into a GPIO.

   Note on the accessory line: the sense circuit in
   docs/can-monitor-power-schematics.md is inverted by its MOSFET, so
   digitalRead(ACC_PIN) == LOW means the line is LIVE.  A bench button to GND
   with INPUT_PULLUP reads the same way, which is what makes the parked
   behaviour testable without a car.
*/

/*
   No <SPI.h> and no <mcp_can.h>.

   The controller is now the ESP32-S3's own TWAI peripheral, so the second
   protocol controller, its crystal and its interrupt line are gone from the
   board and its driver is gone from here.  CanObd.h is not included either:
   it is the MCP2515 umbrella and everything in it is register arithmetic for
   a part this sketch no longer has.  The two driver-neutral halves it used to
   bring in are named directly instead.
*/
/*
   BUS BIT RATE -- set before TwaiBus.h, because that is where it is consumed.

   500 kbit/s is the OBD-II powertrain rate and the right default.  It is here,
   above the includes and not with the other config below, for one reason: it
   is the first thing to change when the leader can transmit but nothing
   answers.

   Worth knowing what that failure looks like now.  Every node on this bench
   used to be an MCP2515 configured with MCP_CRYSTAL = MCP_8MHZ, and the
   crystal constant only has to be *consistent* between MCP2515 nodes -- if the
   modules actually carry 16 MHz crystals, all of them run at 250 kbit/s, agree
   with each other perfectly, and nobody ever finds out.  The leader is now on
   a TWAI controller running a genuinely measured 500.000 kbit/s, so if the
   followers were quietly at half that, they have stopped being reachable and
   the symptom is exactly this: the leader transmits, nothing acknowledges, the
   error counters climb to error-passive and then bus-off.

   So: if `can` shows TEC climbing with no reply, try 250 kbit/s here.  If that
   works, the bug is MCP_CRYSTAL in the follower sketches, not this line.
*/
#ifndef TWAI_BITRATE_CONFIG
#define TWAI_BITRATE_CONFIG TWAI_TIMING_CONFIG_500KBITS
// #define TWAI_BITRATE_CONFIG TWAI_TIMING_CONFIG_250KBITS   // crystal test
// #define TWAI_BITRATE_CONFIG TWAI_TIMING_CONFIG_125KBITS   // body/fob bus
#endif

#include <driver/gpio.h>
#include <esp_sleep.h>
#include <Obd2.h>
#include <IsoTp.h>
#include <TwaiBus.h>
#include <Obd2Pids.h>
#include <BleConsole.h>
#include <CanFrame.h>
#include <BusMode.h>
#include <Sniffer.h>
#include <ResetTrigger.h>
#include <BleAccess.h>
#include "leader_types.h"

/*
   Every pin number, every sleep call and the TWAI peripheral itself are
   specific to this board.  leader_sleep.ino has carried this guard from the
   start; this sketch went without one for far longer than it should have,
   and the failure it prevents -- a build for another target that resolves the
   same Dn constants to different pads -- is silent.
*/
#if !defined(ARDUINO_NANO_ESP32) && !defined(HOST_ARDUINO_H)
  #error "Select Tools > Board > Arduino Nano ESP32."
#endif

// ---------------------------------------------------------------- config

/*
   Pin names, not pin numbers.

   The Nano ESP32 has two mappings.  Arduino's own core builds this variant with
   BOARD_HAS_PIN_REMAP, where a bare 10 means D10.  Espressif's core uses raw
   GPIO numbers, where D10 is GPIO 21 and a bare 10 is GPIO 10 -- the pin
   labelled D7 on the header.  A sketch written with bare integers therefore
   compiles cleanly under either core and silently drives different pins.

   The Dn constants are defined correctly by both, so use those and the sketch
   stops caring which core built it.
*/
const uint8_t CAN_RX_PIN    = D9;    // TJA1051 RXD  -> GPIO 18
const uint8_t CAN_TX_PIN    = D10;   // TJA1051 TXD  -> GPIO 21
const int8_t  CAN_S_PIN     = D11;   // TJA1051 S    -> GPIO 38, HIGH = silent
const uint8_t BTN_ECU0_PIN  = D3;
const uint8_t BTN_ECU1_PIN  = D4;
const uint8_t LED_OK_PIN    = D5;    // green -- something was acknowledged
const uint8_t LED_ERR_PIN   = D6;    // red   -- a fault, dark 5 s after the last one
/*
   Accessory sense, ACTIVE LOW -- and an int8_t with -1 meaning "not fitted",
   the same shape and for the same reason as BOND_RESET_PIN below.

   The escape hatch is not decoration.  The pin has a pull-up, so an unwired D8
   reads HIGH, which means "the car is off", which parks the node about a
   second after boot -- correct in a car, and on a bench it looks exactly like
   a leader that has stopped working.  Set this to -1 on a rig that has no
   accessory line and the node simply never parks.
*/
const int8_t  ACC_PIN       = D8;    // accessory sense, ACTIVE LOW; -1 = none

/*
   D9/D10 are Arduino pin numbers 9 and 10 and raw GPIO 18 and 21, and the
   difference is not cosmetic.  Every twai_*, esp_sleep_* and driver/gpio.h
   call takes a raw gpio_num_t and does NOT go through this board's pin remap,
   so handing one of them D9 configures GPIO 9 -- which is LED_ERR_PIN.  The
   symptom is a controller that never receives while the red LED flickers.

   TwaiBus::gpioOf() does the conversion and begin() prints what it resolved.
   Read that line on the console; do not trust this comment.
*/

/*
   BLE recovery.  With the accessory line live, ground this pin for five seconds
   and every bond is erased, the whitelist is cleared and the board goes back to
   accepting pairing.

   THIS IS THE WAY BACK IN, not a backstop.  The fob and ignition sequence in
   ResetTrigger.h was meant to carry that load, but it depends on frame ids
   nobody has captured yet -- and the installed module has a button that is
   reachable without a trim tool, which the fob route was only ever a way of
   avoiding.  The trigger stays wired and deaf; this is what a user is told to
   press.

   TWO CONDITIONS, NOT ONE.  The accessory line must be live as well, which is
   enforced in BleAccess::_pollResetPin() rather than here.  A bond wipe is
   irreversible from the board's side -- the phones keep their copies -- so it
   should take somebody sitting in the car with the ignition on, not somebody
   standing next to a parked one.

   That it is not a sleep wake source follows from the same rule: the button can
   do nothing while the node is parked, so waking on it would spend current to
   reach a branch that returns immediately.  It also keeps the hold honest.  A
   parked node runs poll() for about nine per cent of each tick, and while the
   hold is measured with millis() deltas that do survive a light sleep, a
   *release* falling inside one is invisible -- two brief taps five seconds
   apart would read as one five-second hold.  Requiring the accessory line means
   the measurement only ever runs on a node that is awake continuously.

   An int8_t passed to begin(), not a #define tested with #if.  Dn is a
   `static constexpr uint8_t` on this core rather than a macro, so the
   preprocessor cannot see it -- and worse, D7 is GPIO 7 under Arduino's core
   and GPIO 10 under Espressif's.  A #define here would compile clean on both
   and drive a different pin on one.  -1 means no pin is fitted.
*/
const int8_t  BOND_RESET_PIN = D7;

const unsigned long DEBOUNCE_MS = 30;
const uint32_t      MONITOR_MS  = 500;      // between polls in monitor mode
const uint32_t      LED_ERR_MS  = 5000;     // red goes dark this long after a fault

const char BLE_NAME[] = "scanhippo";

/*
   Power.

   The budget is 20-30 mA for the whole node, and the CPU clock is by far the
   largest lever the firmware controls.  From the ESP32-S3 datasheet, Table 5-9,
   single core running with peripheral clocks disabled:

       240 MHz   51.2 mA          80 MHz   28.4 mA          40 MHz   16.2 mA
       240 WAITI 32.9 mA          80 WAITI 22.0 mA          40 WAITI 13.2 mA

   So dropping 240 -> 80 MHz saves about 23 mA on its own, and letting the idle
   task reach WAITI instead of spinning saves another 6.  Neither costs anything
   this application notices: a 500 ms poll loop and a 500 kbit/s bus do not need
   240 MHz.

   LOOP_IDLE_MS is what buys the WAITI figure.  delay() on this core is
   vTaskDelay, so the loop actually yields rather than spinning -- but only
   between transactions.  During one the loop must stay hot: the TWAI receive
   queue is five frames deep, which at 500 kbit/s is roughly 1.1 ms of
   back-to-back traffic, so a 2 ms nap mid-transfer would still lose
   consecutive frames.  Deeper than the MCP2515's two buffers, not deep enough
   to sleep through.
*/
#define CPU_MHZ_DEFAULT 80
#define LOOP_IDLE_MS     2

/*
   Light sleep while parked -- the biggest lever left, and not the one this
   comment used to describe.

   Between wake events the CPU drops to 240 uA (Table 5-10) instead of the
   22.0 mA it burns sitting in WAITI at 80 MHz.  That is the saving worth
   having, and with the accessory line off there is nothing for the CPU to do
   between ticks anyway.

   WHAT DOES NOT WORK, AND WHY IT IS WORTH WRITING DOWN.  The obvious route is
   esp_pm_configure() with light_sleep_enable -- the governor then sleeps
   between events on its own, coordinating with the radio.  It is not available
   here.  From this core's own sdkconfig
   (packages/arduino/hardware/esp32/2.0.18-arduino.5/tools/sdk/esp32s3/sdkconfig):

       # CONFIG_PM_ENABLE is not set              line 1147
       # CONFIG_BT_CTRL_MODEM_SLEEP is not set    line  467

   and CONFIG_FREERTOS_USE_TICKLESS_IDLE is absent entirely.  So
   esp_pm_configure() returns ESP_ERR_NOT_SUPPORTED, and the BLE controller is
   built with no sleep mode of its own -- it never releases its clock and
   nothing coordinates it with a manual esp_light_sleep_start().

   THE OPEN QUESTION.  Sleeping with Bluedroid advertising is therefore
   expected to interrupt advertising and drop a live connection.  Expected, not
   measured: this is the one thing in the sketch that cannot be settled without
   hardware, and it is deliberately not asserted either way.  Park the node,
   try to connect from a bonded phone, and if it fails there are two fallbacks
   that fit the same state machine -- treat the tick as an advertising window
   and only sleep while nothing is connected, or bracket the sleep with a BLE
   teardown and re-init.  Measure before choosing; both cost something.

   Off by default for that reason.  `park` on the console reports what it is
   doing either way.
*/
#define ENABLE_LIGHT_SLEEP 1

/*
   Parked and live.

   The accessory line says whether the car has power.  Live is the normal
   state: the bus is usable and the mode is whatever was asked for.  Parked is
   what happens when the line goes away -- the node forces itself passive and
   sleeps between ticks, waking on the line coming back.

   WHAT PARKING DOES NOT DO, in this revision: it does not power the
   transceiver down.  The TJA1051T/3 has two states, Normal and Silent, and
   Silent only disables its transmitter -- the receiver stays powered and I_CC
   barely moves.  There is no standby mode and no wake-on-bus-activity in this
   part.  Light sleep removes the CPU's ~22 mA; it cannot touch that.

   THIS COMMENT USED TO CLAIM THE TRANSCEIVER WAS THE FLOOR, at 8-10 mA from
   3V3 through the charge pump, and that the sketch could not get under it.
   That was reasoned from the datasheet and it is wrong.  Lifting the CAN Pal's
   supply on the bench changed the parked draw negligibly: the ~20 mA floor is
   the carrier board, not the part this paragraph spent its length on.

   Where it actually goes has not been split yet, and the two candidates are
   both on the board rather than in this sketch.  The ESP32-S3's USB-Serial/JTAG
   PHY stays powered through light sleep and a connected host keeps it busy, so
   any figure measured over USB includes it -- see the note in leader_sleep.ino
   about testing on external power.  And the power LED, if it sits on the 3V3
   rail rather than upstream of the cut jumper, is a permanent draw the mod did
   not remove.  Measure with USB unplugged before believing any of this.

   Getting under a floor that really is hardware needs hardware: a high-side
   load switch on the module's supply (D2 is free and RTC-capable), or a
   transceiver that can actually sleep -- SN65HVD230 with its 370 uA standby,
   or a TJA1042T/3, which is pin-compatible with what is fitted and has a real
   standby with bus wake-up.  Those remain the right moves for the transceiver,
   they are simply no longer the first one.  Written down here because the
   alternative is someone spending a
   week tuning firmware against a hardware floor.

   ACC_ACTIVE_LOW is not a preference.  The sense circuit in
   docs/can-monitor-power-schematics.md inverts through its MOSFET, and a bench
   button to GND under INPUT_PULLUP reads the same way, so one sketch serves
   both.
*/
#define ACC_ACTIVE_LOW      1
#define ACC_DEBOUNCE_MS     1000   // sustained, not a switch bounce: cranking
                                   // drops the accessory line briefly and the
                                   // node should not park for that
#define PARK_TICK_MS        5000   // how often a parked node wakes to look

/*
   The park window -- how long the radio is up after each tick.

   Phone-as-key is the whole purpose: the owner is stood next to the car with
   the app open, and the node has to notice.  So each tick brings the entire BLE
   stack up from nothing, advertises, and either finds somebody or tears it all
   down again.  Nothing is carried across a sleep -- see the radio lifecycle in
   BleAccess.h for why that is a requirement rather than tidiness.

   500 ms is ample only because of PARK_ADV_MIN/MAX below.  It is not obviously
   enough, and the arithmetic is worth writing down because the obvious reading
   is wrong.  A connection costs *two* advertisements, not one: the phone
   discovers on the first, and its controller only sends CONNECT_IND in response
   to a later ADV_IND from the same address.  At the 100 ms interval this node
   advertises on when the car is awake, that is 100-200 ms between discovery and
   link-up -- so the last fifth of the window would be a dead zone where a phone
   can see us but cannot reach us before the radio goes away.

   Dropping the interval fixes that far more cheaply than a longer window.  At
   20-30 ms there are roughly twenty advertising events in the window instead of
   five, the dead zone shrinks to about 50 ms, and the radio cost of the extra
   events is tens of microamps against the 22 mA the CPU burns being awake at
   all.  A 1000 ms window at 100 ms buys the same discovery reliability for
   about 1.7 mA -- some fifty times the price.

   Measured budget, for whoever changes these numbers: roughly 10 mA asleep
   (the TJA1051 has no standby and that floor is hardware, not firmware) and
   ~32 mA awake, giving about 12 mA average at 500/5500.
*/
#define PARK_WINDOW_MS      500

// Advertising interval while parked, in 0.625 ms units.  32 = 20 ms, 48 = 30 ms
// -- the spec floor for connectable undirected advertising is 20 ms, and the
// window is short enough that there is no reason to sit above it.
#define PARK_ADV_MIN        32
#define PARK_ADV_MAX        48

// And while the car is on.  160 * 0.625 = 100 ms, which is the rate this node
// has always advertised at: the phone is not waiting on a window here, so the
// extra events the park interval buys are current spent on nothing.
#define LIVE_ADV_MIN        160
#define LIVE_ADV_MAX        160


#if defined(ARDUINO_ARCH_ESP32) && ENABLE_LIGHT_SLEEP
#include <esp_pm.h>
#endif

#if defined(ARDUINO_ARCH_ESP32)
  #define CPU_FREQ_MHZ()   getCpuFrequencyMhz()
  #define SET_CPU_FREQ(m)  setCpuFrequencyMhz(m)
  #define FREE_HEAP()      ESP.getFreeHeap()
  #define MIN_FREE_HEAP()  ESP.getMinFreeHeap()
  #define RESET_REASON()   bootReasonName()
#else
  #define CPU_FREQ_MHZ()   0
  #define SET_CPU_FREQ(m)  ((void)(m))
  // The host has no heap worth watching and no BLE stack cycling on it, so
  // `park` reports zeroes rather than the suite carrying an ESP shim for two
  // numbers that only mean anything on the board.
  #define FREE_HEAP()      0UL
  #define MIN_FREE_HEAP()  0UL
  #define RESET_REASON()   "host"
#endif

/*
   Why the board last started, in one word.

   `sleeps` reads zero on a node that has never parked and on a node that
   parked, crashed inside the radio teardown and came back -- and those two
   look identical from the console, because a reboot resets the counter that
   would have told them apart.  The whole park cycle now destroys and rebuilds
   the BLE stack every five seconds, so "did it panic and restart" is a
   question worth being able to answer without a serial capture running.

   PANIC or one of the watchdogs here means the cycle is faulting; SW usually
   means a reflash; POWERON means the supply.  Anything but POWERON or SW after
   a session of parking is the answer to a heap figure that keeps looking new.
*/
#if defined(ARDUINO_ARCH_ESP32)
static const char *bootReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_SW:       return "software (reflash or restart)";
    case ESP_RST_PANIC:    return "PANIC -- the firmware crashed";
    case ESP_RST_INT_WDT:  return "INTERRUPT WATCHDOG";
    case ESP_RST_TASK_WDT: return "TASK WATCHDOG";
    case ESP_RST_WDT:      return "WATCHDOG";
    case ESP_RST_BROWNOUT: return "BROWNOUT -- the supply sagged";
    case ESP_RST_DEEPSLEEP:return "deep sleep wake";
    case ESP_RST_EXT:      return "external reset pin";
    default:               return "unknown";
  }
}
#endif

static void configurePowerManagement() {
#if defined(ARDUINO_ARCH_ESP32) && ENABLE_LIGHT_SLEEP
  // min and max are both pinned at 80 MHz on purpose.  Letting the governor
  // drop below 80 would take the APB clock with it, detuning the radio and the
  // SPI clock together -- the same reason `power 40` is refused.  Light sleep
  // still engages between events; it powers the CPU down rather than slowing it.
  // The config struct was renamed when the core moved to ESP-IDF 5.
  #if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_pm_config_t pm = {
  #else
  esp_pm_config_esp32s3_t pm = {
  #endif
      .max_freq_mhz       = CPU_MHZ_DEFAULT,
      .min_freq_mhz       = CPU_MHZ_DEFAULT,
      .light_sleep_enable = true,
  };
  esp_pm_configure(&pm);
#endif
}

// PIDs monitor mode sweeps.  Six is the J1979 ceiling for one request, and
// asking for them together costs one transaction instead of five.
const uint8_t MONITOR_PIDS[] = { 0x0C, 0x0D, 0x05, 0x11, 0x42 };
const uint8_t MONITOR_PID_COUNT = sizeof(MONITOR_PIDS) / sizeof(MONITOR_PIDS[0]);

// ---------------------------------------------------------------- state

/*
   The controller.  Named CAN rather than TWAI because that is what it is, and
   because every call site below reads the same as it did on the MCP2515 --
   which is the point of TwaiBus.h existing at all.
*/
TwaiBus      CAN;
IsoTpRx<128> ch[OBD_ECU_COUNT];

BleConsole   ble;
BleAccessNvs bleNvs;
BleAccess    bleAccess;

/*
   Listen-only or write, and the frame sniffer that only makes sense in the
   first of those.

   Both are plain members with no store behind them, which is the whole
   argument for the bus mode: see BusMode.h.  The node boots passive, every
   boot, because that is what a default-constructed BusMode is -- not because
   anything here remembered to ask for it.
*/
BusMode      busMode;
Sniffer<>    sniffer;

/*
   The two-stage "forget every phone" trigger.

   Templated on the NVS wrapper rather than handed an interface: the armed flag
   has to cross a power cut, and the store is the only part of this that cannot
   be exercised on the host.  See ResetTrigger.h.
*/
ResetTrigger<BleAccessNvs> trigger;

/*
   Everything the leader says goes to both pipes at once.  Keeping USB alive
   while the phone is connected is worth far more during bring-up than the
   microamps it costs: when the app misbehaves you can watch the same session
   from the serial monitor and tell immediately which side is wrong.
*/
class ConsoleTee : public Print {
public:
  using Print::write;
  size_t write(uint8_t c) override {
    Serial.write(c);
    ble.write(c);
    return 1;
  }
  size_t write(const uint8_t *b, size_t n) override {
    Serial.write(b, n);
    ble.write(b, n);
    return n;
  }
};

ConsoleTee consoleTee;
Print *io = &consoleTee;

uint32_t canLastUsed = 0;

/*
   Parked/live, and the two LEDs.

   `parked` is the decision, taken in one place in loop() and nowhere else --
   the same rule BleAccess follows for its own policy, and for the same reason:
   a state this consequential taken from a callback is a state nobody can
   reconstruct from a console log.

   accLiveSince/accOffSince are the debounce.  Cranking drops the accessory
   line for a few hundred milliseconds and a node that parked on that would
   put itself to sleep exactly as the engine started.

   ledOkUntil is a deadline rather than a delay: the green pulse has to not
   block, because the loop it lives in is servicing a 500 kbit/s bus.
   ledErrUntil is the same idiom, five seconds wide.

   The red light used to latch until `clear`, on the argument that a fault
   light which clears itself is a fault light nobody sees.  What answers that
   now is the split between the light and the record: ledErrUntil is the light
   and it is transient, ledErrWhy/Count/At are the record and they are not.
   Miss the light and `can` still tells you what happened, how many times and
   how long ago -- which is more than the latch ever said.
*/
bool     parked        = false;
uint32_t accChangedAt  = 0;
bool     accLastRead   = false;       // true = live
uint32_t ledOkUntil    = 0;
uint32_t ledErrUntil   = 0;           // 0 = dark; a deadline while lit
const char *ledErrWhy  = nullptr;     // the last fault, kept after the light goes out
uint32_t ledErrCount   = 0;           // how many since the last `can clear`
uint32_t ledErrAt      = 0;           // when the last one fired
uint32_t sleeps        = 0;

char    line[64];
uint8_t lineLen = 0;

bool     monitorOn   = false;
uint32_t tNextPoll   = 0;
uint8_t  monitorEcu  = 0;

// A single outstanding request, which is how OBD-II is meant to be driven.
struct {
  bool     active     = false;
  bool     functional = false;
  uint8_t  ecu        = 0;          // meaningful when !functional
  uint8_t  svc        = 0;
  uint32_t deadline   = 0;
  uint8_t  responders = 0;
  bool     quiet      = false;      // monitor mode suppresses the chatter
} txn;

bool ecuSeen[OBD_ECU_COUNT] = { false };

Button btn0 = { BTN_ECU0_PIN, HIGH, HIGH, 0 };
Button btn1 = { BTN_ECU1_PIN, HIGH, HIGH, 0 };

/*
   Lamp state, per ECU.

   Nothing here moves when a request is sent.  A request that is never answered
   has changed nothing, and believing otherwise leaves the leader's model of the
   bus quietly wrong -- which is the same failure the old fire-and-forget button
   had, just moved up a layer.  `confirmed` advances only on a service 08
   acknowledgement; `pending` holds what is in flight and is dropped if the ECU
   refuses or says nothing at all.

   Unknown is a real state rather than a stand-in for off.  At power-up the
   leader has had no acknowledgement from anyone, so it genuinely does not know
   what the followers' LEDs are doing, and printing "off" would be a guess
   presented as fact.  The first successful transaction resolves it.
*/
LampState lampConfirmed[OBD_ECU_COUNT];   // what the ECU has told us it is
LampState lampPending[OBD_ECU_COUNT];     // in flight; LampUnknown = nothing
// ---------------------------------------------------------------- output

/*
   The two indicators, declared here because the response path uses them well
   before the controller section defines them.  Same forward-declaration shape
   canBringUp() has used all along.
*/
static void ledOk();
static void ledErr(const char *why);

static void outln(const char *s = "") { io->print(s); io->print("\r\n"); }

static void outf(const char *fmt, ...) {
  char b[128];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  io->print(b);
}

// ---------------------------------------------------------------- decoding

static const char *nrcName(uint8_t nrc) {
  switch (nrc) {
    case OBD_NRC_SERVICE_NOT_SUPPORTED:     return "service not supported";
    case OBD_NRC_SUBFUNCTION_NOT_SUPPORTED: return "sub-function not supported";
    case OBD_NRC_BUSY_REPEAT_REQUEST:       return "busy, repeat request";
    case OBD_NRC_CONDITIONS_NOT_CORRECT:    return "conditions not correct";
    case OBD_NRC_REQUEST_OUT_OF_RANGE:      return "request out of range";
    case OBD_NRC_RESPONSE_PENDING:          return "response pending";
    default:                                return "unknown";
  }
}

// How many bytes follow the PID echo in a service 01 response.  Needed to
// walk a multi-PID reply; returning 0 means "cannot walk past this one".
static uint8_t pidPayloadLen(uint8_t pid) {
  if (pid == 0x00 || pid == 0x20 || pid == 0x40 || pid == 0x60 || pid == 0x01) return 4;
  const ObdPidInfo *i = obdPidLookup(pid);
  return i ? i->bytes : 0;
}

static void printSupportedMap(uint8_t base, uint32_t map) {
  outf("    PIDs %02X-%02X supported:", base + 1, base + 0x20);
  for (uint8_t k = 1; k <= 32; k++) {
    if (map & (1UL << (32 - k))) outf(" %02X", base + k);
  }
  outln();
}

/*
   State changes that a response implies.  Deliberately separate from
   printResponse: printing is suppressed in monitor mode, and a state commit
   must never depend on whether anyone was listening.
*/
static void applyResponse(uint8_t ecu, const uint8_t *d, uint16_t n) {
  if (ecu >= OBD_ECU_COUNT || n < 1) return;

  /*
     The green LED is driven from here rather than from the print path, for the
     same reason the state commit is: printing is suppressed in monitor mode,
     and a light that only works when someone is watching the console is worse
     than no light.  It means "an ECU answered", not "we sent something" --
     the same distinction lampConfirmed draws.
  */
  if (d[0] == OBD_NEGATIVE_RESPONSE) ledErr("an ECU refused a request");
  else                               ledOk();

  if (n >= 3 && d[0] == OBD_POSITIVE(OBD_SVC_CONTROL) && d[1] == OBD_TID_INDICATOR_LAMP) {
    // Commit what the ECU reports, not what we asked for.  If it did something
    // other than what was requested, its own echo is the authority.
    lampConfirmed[ecu] = d[2] ? LampOn : LampOff;
    lampPending[ecu]   = LampUnknown;
    return;
  }

  if (n >= 2 && d[0] == OBD_NEGATIVE_RESPONSE && d[1] == OBD_SVC_CONTROL) {
    lampPending[ecu] = LampUnknown;        // refused -- belief stays put
  }
}

static void printResponse(uint8_t ecu, const uint8_t *d, uint16_t n) {
  outf("  [ECU %u / 0x%03lX] ", ecu, (unsigned long)OBD_RSP_ID(ecu));

  if (n == 0) { outln("empty"); return; }

  switch (d[0]) {
    case OBD_NEGATIVE_RESPONSE:
      if (n >= 3) outf("negative: service %02X, %s (0x%02X)\r\n", d[1], nrcName(d[2]), d[2]);
      else        outln("negative, malformed");
      return;

    case OBD_POSITIVE(OBD_SVC_CURRENT_DATA): {
      outln("live data");
      uint16_t i = 1;
      while (i < n) {
        uint8_t pid = d[i++];
        uint8_t plen = pidPayloadLen(pid);
        if (plen == 0 || i + plen > n) {
          outf("    PID %02X: %u undecoded bytes\r\n", pid, (unsigned)(n - i));
          return;
        }
        if (pid == 0x00 || pid == 0x20 || pid == 0x40 || pid == 0x60) {
          uint32_t map = ((uint32_t)d[i] << 24) | ((uint32_t)d[i+1] << 16) |
                         ((uint32_t)d[i+2] << 8) | d[i+3];
          printSupportedMap(pid, map);
        } else if (pid == 0x01) {
          uint8_t a = d[i];
          outf("    MIL %s, %u stored fault(s)\r\n", (a & 0x80) ? "ON" : "off", a & 0x7F);
        } else {
          float v;
          const ObdPidInfo *info = obdPidLookup(pid);
          if (obdPidScale(pid, d + i, plen, &v) && info) {
            outf("    %-18s %8.2f %s\r\n", info->name, v, info->unit);
          } else {
            outf("    PID %02X: raw\r\n", pid);
          }
        }
        i += plen;
      }
      return;
    }

    case OBD_POSITIVE(OBD_SVC_STORED_DTC): {
      if (n < 2) { outln("DTC response malformed"); return; }
      uint8_t count = d[1];
      outf("%u stored fault(s)\r\n", count);
      char s[6];
      for (uint8_t k = 0; k < count && (uint16_t)(3 + k * 2) < n; k++) {
        uint16_t dtc = ((uint16_t)d[2 + k * 2] << 8) | d[3 + k * 2];
        obdDtcFormat(dtc, s);
        outf("    %s\r\n", s);
      }
      return;
    }

    case OBD_POSITIVE(OBD_SVC_CLEAR_DTC):
      outln("faults cleared");
      return;

    case OBD_POSITIVE(OBD_SVC_CONTROL):
      if (n >= 3 && d[1] == OBD_TID_INDICATOR_LAMP) outf("lamp %s (acknowledged)\r\n", d[2] ? "ON" : "off");
      else if (n >= 3 && d[1] == OBD_TID_SIM_TRAFFIC) outf("simulated traffic %s (acknowledged)\r\n", d[2] ? "ON" : "off");
      else outln("control acknowledged");
      return;

    case OBD_POSITIVE(OBD_SVC_VEHICLE_INFO): {
      if (n < 2) { outln("info response malformed"); return; }
      if (d[1] == OBD_INFO_SUPPORTED_PIDS && n >= 6) {
        uint32_t map = ((uint32_t)d[2] << 24) | ((uint32_t)d[3] << 16) |
                       ((uint32_t)d[4] << 8) | d[5];
        outln("mode 09 support");
        printSupportedMap(0x00, map);
      } else if (n > 3) {
        char t[32];
        uint16_t len = n - 3;
        if (len > sizeof(t) - 1) len = sizeof(t) - 1;
        memcpy(t, d + 3, len);
        t[len] = '\0';
        outf("%s = \"%s\"\r\n", d[1] == OBD_INFO_VIN ? "VIN" : "ECU name", t);
      } else {
        outln("info response empty");
      }
      return;
    }

    default:
      outf("service %02X, %u bytes\r\n", d[0], (unsigned)n);
      return;
  }
}

// ---------------------------------------------------------------- requests

// ------------------------------------------------------- LEDs and the line

static void canBringUp();          // (re-)installs the controller

/*
   Green, on a deadline.

   Called from the paths that represent an acknowledgement -- an ECU answered,
   a lamp change was echoed back, a mode change was taken.  Not from the paths
   that merely sent something: a request that is never answered has confirmed
   nothing, which is the same distinction lampConfirmed draws.
*/
static void ledOk() {
  digitalWrite(LED_OK_PIN, HIGH);
  ledOkUntil = millis() + 120;
}

/*
   Red, on a deadline -- and a record that outlives it.

   Five seconds after the last fault the light goes out.  What it does not take
   with it is what caused it: ledErrWhy/Count/At survive until `can clear`, so
   the bus-off that happened while you were looking at the followers is still
   there to be read.  That is the half of the old latch worth keeping.

   Every call re-lights and re-prints.  There is deliberately no "only if it
   was dark" guard -- that guard is what used to make a second fault invisible,
   and on a bus that stays bad the deadline keeps being pushed out, which is
   exactly right: the light means "a fault within the last five seconds".
*/
static void ledErr(const char *why) {
  digitalWrite(LED_ERR_PIN, HIGH);
  ledErrAt    = millis();
  ledErrUntil = ledErrAt + LED_ERR_MS;
  if (!ledErrUntil) ledErrUntil = 1;      // 0 is the "dark" sentinel
  ledErrWhy   = why;
  ledErrCount++;
  outf("  fault: %s\r\n", why);
}

static void ledService() {
  if (ledOkUntil && (int32_t)(millis() - ledOkUntil) >= 0) {
    digitalWrite(LED_OK_PIN, LOW);
    ledOkUntil = 0;
  }
  if (ledErrUntil && (int32_t)(millis() - ledErrUntil) >= 0) {
    digitalWrite(LED_ERR_PIN, LOW);
    ledErrUntil = 0;
  }
}

// Both dark.  Called before sleeping: at 2-5 mA each these cost an order of
// magnitude more than the sleeping CPU, so leaving one lit would make the
// whole exercise pointless.
//
// Both deadlines are disarmed with the pins, so the state and the hardware
// agree.  Under the old latch they did not: this darkened the pin and left the
// flag set, and the guard in ledErr() then refused to light it again for the
// rest of the power cycle -- a node that parked once could not show a fault.
// The record is untouched on purpose; a park is not an acknowledgement.
static void ledsOff() {
  digitalWrite(LED_OK_PIN, LOW);
  digitalWrite(LED_ERR_PIN, LOW);
  ledOkUntil  = 0;
  ledErrUntil = 0;
}

/*
   Is the car's accessory line live?

   Inverted by the sense circuit's MOSFET -- see the wiring note at the top --
   so LOW means live.  A bench button to GND under INPUT_PULLUP reads the same,
   which is the only reason this is testable without a car.
*/
static bool accessoryLive() {
  if (ACC_PIN < 0) return true;          // not fitted: the node never parks
#if ACC_ACTIVE_LOW
  return digitalRead((uint8_t)ACC_PIN) == LOW;
#else
  return digitalRead((uint8_t)ACC_PIN) == HIGH;
#endif
}

// Marks the bus as wanted now.  Nothing to wake any more -- the transceiver is
// always powered in this revision -- but a live node should not then decide it
// has been idle, and `can` reports the figure.
static void canTouch() {
  canLastUsed = millis();
}

/*
   Acceptance filters and bus mode, still together, but the reason has changed.

   Sniffing needs the filters open and diagnostics needs them shut, so this is
   the one place that decides which.  What is gone is the ordering trap: on the
   MCP2515 the mode had to be re-asserted *after* the filter writes, because
   begin() left the chip in loopback and init_Mask/init_Filt walked it through
   configuration mode and back.  On TWAI there is no window to get wrong --
   mode and filter are both fixed at twai_driver_install() time and there is no
   runtime setter for either, so a change to one is a reinstall carrying both.

   TwaiBus makes each setter idempotent, so the re-assertion below is free when
   nothing moved and a single reinstall when something did.
*/
static void canApplyFilters() {
  if (!CAN.setAcceptAll(sniffer.enabled())) {
    ledErr("the controller refused the acceptance filter");
    outln("filter change refused -- the node is staying as it was");
    return;
  }

  if (!busMode.apply(CAN)) {
    ledErr("the controller refused the bus mode");
    outln("bus mode refused -- the node is staying passive");
  }
}

/*
   The only place the bus mode moves, whether the request came from the console
   or from a phone.  Both paths land here so the app can never be driving a
   code path the bench has not already covered.
*/
static bool applyBusMode(BusMode::Mode want) {
  canTouch();

  const bool ok = busMode.set(CAN, want);
  if (ok) ledOk();
  else    ledErr("the controller refused the bus mode");

  // A passive node cannot poll, so a mode change stops the poller rather than
  // leaving it to refuse a request twice a second for the rest of the session.
  if (busMode.listenOnly() && monitorOn) {
    monitorOn = false;
    outln("  monitor stopped -- polling is a transmission");
  }

  // Flow control is a transmission too.  See the note on IsoTpRx::silent.
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) ch[i].silent = busMode.listenOnly();

  bleAccess.reportBusMode((uint8_t)busMode.mode());

  outf("bus mode %s%s\r\n", BusMode::name(busMode.mode()),
       ok ? "" : "  -- the controller refused the change");
  return ok;
}

static bool sendRequest(bool functional, uint8_t ecu, const uint8_t *payload,
                        uint8_t len, bool quiet = false) {
  if (txn.active) { if (!quiet) outln("busy: a request is already outstanding"); return false; }
  if (len == 0 || len > 7) return false;      // an OBD request is always one frame

  /*
     The software half of the listen-only guarantee.  The controller is the
     enforcement -- twai_transmit() refuses the call outright with
     ESP_ERR_NOT_SUPPORTED and would not drive the bus whatever this function
     did -- but a request that simply disappeared would reach the app as a
     timeout, which reads as a wiring fault rather than as a setting.

     Printed even when `quiet` is set.  Everything else quiet suppresses is
     routine monitor chatter; a refusal never is, and the one thing the app
     must never do is fail silently here.
  */
  if (!busMode.allowTransmit()) {
    ledErr("a transmit was refused -- the bus is in listen-only mode");
    outln("refused: the bus is in listen-only mode -- nothing was transmitted");
    outln("  `mode write` allows it, until the next reboot");
    return false;
  }

  canTouch();

  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) ch[i].reset();

  uint32_t id = functional ? OBD_ID_FUNCTIONAL : OBD_REQ_ID(ecu);
  uint8_t  f[8];
  f[0] = (uint8_t)(ISOTP_PCI_SF | len);
  memcpy(f + 1, payload, len);

  if (!isotpSendRaw(CAN, id, f, len + 1)) {
    /*
       With no other node powered up there is nobody to ACK the frame.  The
       controller reports it rather than pretending -- and note this is not the
       listen-only path, which was refused above: twai_transmit() returns
       ESP_ERR_NOT_SUPPORTED there and never reaches this call at all.
    */
    ledErr("a transmission did not reach the bus");
    if (!quiet) outln("TX failed -- is another node powered and terminated?");
    return false;
  }

  txn.active     = true;
  txn.functional = functional;
  txn.ecu        = ecu;
  txn.svc        = payload[0];
  txn.responders = 0;
  txn.quiet      = quiet;
  txn.deadline   = millis() + OBD_P2_MS;
  return true;
}

static bool anyAssembling() {
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++)
    if (ch[i].status() == IsoTpRx<128>::Assembling) return true;
  return false;
}

static void finishTransaction() {
  // Anything still in flight when the deadline passes was never acknowledged,
  // so it changed nothing.  Discard it and say so -- silently reverting would
  // leave the operator thinking the press had worked.
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
    if (lampPending[i] != LampUnknown) {
      if (!txn.quiet) {
        outf("  ECU %u lamp NOT changed -- no acknowledgement, still %s\r\n",
             i, lampName(lampConfirmed[i]));
      }
      lampPending[i] = LampUnknown;
    }
  }

  if (txn.responders == 0 && !txn.quiet) {
    if (txn.functional) outln("  no ECU answered within P2 (50 ms)");
    else                outf("  ECU %u did not answer within P2 (50 ms)\r\n", txn.ecu);
  }
  txn.active = false;
}

/*
   The only place a lamp change is issued.  Marks the change pending only if the
   frame actually reached the bus; the confirmed state is not touched here at
   all -- that happens in applyResponse(), when the ECU answers.
*/
static bool requestLamp(uint8_t ecu, LampState want) {
  if (ecu >= OBD_ECU_COUNT) { outln("ecu must be 0-7"); return false; }
  if (lampPending[ecu] != LampUnknown) {
    outf("ECU %u already has a lamp change in flight\r\n", ecu);
    return false;
  }

  uint8_t req[3] = { OBD_SVC_CONTROL, OBD_TID_INDICATOR_LAMP,
                     (uint8_t)(want == LampOn ? 1 : 0) };
  outf("ECU %u lamp: requesting %s, confirmed state is %s\r\n",
       ecu, lampName(want), lampName(lampConfirmed[ecu]));

  if (!sendRequest(false, ecu, req, 3)) return false;
  lampPending[ecu] = want;
  return true;
}

/*
   Start or stop the bench vehicle simulator's traffic generator on one node.

   Physically addressed, like the lamp: this is aimed at a specific ECU, and a
   functional broadcast would ask every module on the bus to do something only
   one of them can.  follower1 is the node that carries the generator; anything
   else answers `subfunction not supported`, which is the useful reply because
   it distinguishes "that node cannot" from "nothing is listening".

   No confirmed/pending pair here, unlike the lamp.  That machinery exists
   because a physical button has to toggle from the state last acknowledged
   rather than the state last asked for; this command has no button, and
   finishTransaction() already reports a request nothing answered.
*/
static bool requestSim(uint8_t ecu, bool on) {
  if (ecu >= OBD_ECU_COUNT) { outln("ecu must be 0-7"); return false; }

  uint8_t req[3] = { OBD_SVC_CONTROL, OBD_TID_SIM_TRAFFIC, (uint8_t)(on ? 1 : 0) };
  outf("ECU %u simulated traffic: requesting %s\r\n", ecu, on ? "ON" : "off");

  return sendRequest(false, ecu, req, 3);
}

// ---------------------------------------------------------------- console

static void cmdLampState() {
  outln("lamp state -- only ever advanced by an acknowledgement");
  bool any = false;
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
    if (!ecuSeen[i] && lampConfirmed[i] == LampUnknown) continue;
    if (lampPending[i] != LampUnknown) {
      outf("  ECU %u  %-7s  (change in flight)\r\n", i, lampName(lampConfirmed[i]));
    } else {
      outf("  ECU %u  %s\r\n", i, lampName(lampConfirmed[i]));
    }
    any = true;
  }
  if (!any) outln("  no ECUs seen yet -- run `scan`");
}

/*
   The controller, from the outside.

   This replaces `rail`, which controlled a supply switch that no longer
   exists.  What it prints instead is the thing bring-up actually needs: which
   pads the peripheral ended up on.  D9 and D10 are Arduino pin numbers 9 and
   10 and GPIO 18 and 21, the IDF calls take the latter, and every time that
   has been got wrong in this project the symptom looked like a wiring fault.
   Read the GPIO numbers here against the board and the question is settled in
   one line.
*/
static void cmdCan(const char *arg) {
  if (arg && !strcmp(arg, "clear")) {
    ledErrUntil = 0;
    ledErrWhy   = nullptr;
    ledErrCount = 0;
    digitalWrite(LED_ERR_PIN, LOW);
    outln("fault record cleared");
  }

  outf("CAN %s\r\n", CAN.installed() ? "installed" : "NOT INSTALLED");
  outf("  pins          D%u RX -> GPIO %d, D%u TX -> GPIO %d, D%d S -> GPIO %d\r\n",
       (unsigned)CAN_RX_PIN, (int)CAN.rxGpio(),
       (unsigned)CAN_TX_PIN, (int)CAN.txGpio(),
       (int)CAN_S_PIN, (int)TwaiBus::gpioOf((uint8_t)CAN_S_PIN));
  outf("  bit rate      %lu kbit/s, %lu tq/bit, sample point %u%%\r\n",
       (unsigned long)CAN.bitrateKbps(), (unsigned long)CAN.tqPerBit(),
       (unsigned)CAN.samplePointPercent());
  outf("  mode          %s\r\n", busMode.name(busMode.mode()));
  outf("  transceiver   %s (TJA1051 S pin)\r\n", CAN.isSilent() ? "silent" : "normal");
  outf("  filter        %s\r\n",
       CAN.acceptAll() ? "open -- every id (sniffing)" : "0x7E8-0x7EF only");
  outf("  installs      %lu\r\n", (unsigned long)CAN.installs());

  twai_status_info_t st;
  if (CAN.status(st)) {
    static const char *stateName[] = { "stopped", "running", "BUS-OFF", "recovering" };
    outf("  state         %s\r\n", stateName[st.state <= 3 ? st.state : 0]);
    outf("  errors        TEC %lu, REC %lu, tx failed %lu, rx missed %lu\r\n",
         (unsigned long)st.tx_error_counter, (unsigned long)st.rx_error_counter,
         (unsigned long)st.tx_failed_count,  (unsigned long)st.rx_missed_count);
  }
  if (!ledErrWhy) {
    outln("  fault light   clear");
  } else {
    outf("  fault light   %s -- last: %s\r\n",
         ledErrUntil ? "LIT" : "dark", ledErrWhy);
    outf("                %lu occurrence(s), %lu s ago -- `can clear` to reset\r\n",
         (unsigned long)ledErrCount,
         (unsigned long)((millis() - ledErrAt) / 1000));
  }
  outf("  idle          %lu s since the last request\r\n",
       (unsigned long)((millis() - canLastUsed) / 1000));
}

/*
   Parked or live, and what the accessory line says.

   Worth its own command because the state machine it reports is the one part
   of this sketch that cannot be fully proven on the host: whether a bonded
   phone can still reach a parked node is a bench measurement, not an
   assertion.  See ENABLE_LIGHT_SLEEP.
*/
static void cmdPark() {
  /*
     Three states, not two.

     This line used to be `parked ? "Car off" : "Accessories on"`, which read
     the parked flag and reported it as a statement about the car.  Those were
     the same thing right up until phone-as-key: a node held awake by a phone
     while the ignition is off is now the normal case rather than a curiosity,
     and it was printing "Accessories on" directly above a line reading
     "accessory D8 = off".

     Two adjacent lines contradicting each other on the one command written to
     explain this state machine is worse than saying nothing, and the state it
     was lying about is the one the whole park window exists to reach.
  */
  if (parked) {
    outln("Car off");
  } else if (accessoryLive()) {
    outln("Accessories on");
  } else if (ble.connected() || bleAccess.peerCount() > 0) {
    // The state the park window exists to reach, and the one the old line
    // reported as "Accessories on".
    outln("Car off -- a phone is holding the node awake");
  } else if ((uint32_t)(millis() - accChangedAt) < ACC_DEBOUNCE_MS) {
    // Cranking drops the line for a few hundred milliseconds, so this is also
    // what an engine start looks like from here for one second.
    outln("Car off -- debouncing, parking shortly");
  } else {
    outln("Car off -- work in flight, parking when it finishes");
  }
  if (ACC_PIN < 0) {
    outln("  accessory     not fitted (ACC_PIN is -1) -- this node never parks");
  } else {
    // "on"/"off", matching the state line above rather than the schematic's
    // electrical "live" -- the console is read by whoever is in the car, and
    // two words for one condition on adjacent lines is how it gets misread.
    outf("  accessory     D%d = %s (%s)\r\n", (int)ACC_PIN,
         accessoryLive() ? "on" : "off",
         ACC_ACTIVE_LOW ? "active low" : "active high");
  }
  outf("  bus mode      %s%s\r\n", BusMode::name(busMode.mode()),
       (parked && busMode.writeEnabled()) ? " -- asked for after parking, so honoured" : "");
  outf("  debounce      %lu ms sustained before parking\r\n", (unsigned long)ACC_DEBOUNCE_MS);
  outf("  tick          %lu ms\r\n", (unsigned long)PARK_TICK_MS);
  outf("  window        %lu ms with the radio up after each tick\r\n",
       (unsigned long)PARK_WINDOW_MS);

  /*
     The duty cycle, worked out rather than left to the reader.

     This is the number that explains "it takes several tries to connect": a
     phone making short connection attempts catches the node roughly this often,
     so at 9 per cent it is three to six attempts and at 20 per cent it is one
     or two.  Printed as a percentage because that is the form the complaint
     arrives in.
  */
  {
    const uint32_t period = PARK_TICK_MS + PARK_WINDOW_MS;
    outf("  on air        %lu%% of each tick -- a phone catches it about that often\r\n",
         (unsigned long)((PARK_WINDOW_MS * 100UL) / (period ? period : 1)));
  }
  outf("  light sleep   %s\r\n",
       ENABLE_LIGHT_SLEEP ? "on" : "off -- compiled out, see ENABLE_LIGHT_SLEEP");
  outf("  sleeps        %lu\r\n", (unsigned long)sleeps);
  outf("  BLE           %s\r\n", ble.connected() ? "connected -- holds the node awake"
                                                  : "advertising");
  outf("  peers         %u on links, %u authenticated\r\n",
       bleAccess.peerCount(), bleAccess.authenticatedPeerCount());

  /*
     The heap, and why a park command prints it.

     Every tick tears the whole BLE stack down and builds it again.  The
     built-in Bluedroid wrapper could not do that -- BLEServer and BLEService
     have no destructors, so each rebuild leaked about 3.5 KB and the node died
     in roughly four minutes -- which is the entire reason this firmware is on
     NimBLE.  NimBLE's destructor chain is complete, but "complete" is a claim
     read out of its source, not a measurement taken on this board.

     So the watermark is the test.  Park the node, leave it for an hour, and if
     the low-water figure is still tracking the free figure the cycle is clean.
     If it is walking downwards, the port has a leak of its own and the number
     of sleeps above says how fast.
  */
  outf("  heap          %lu free, %lu low-water over %lu sleeps\r\n",
       (unsigned long)FREE_HEAP(),
       (unsigned long)MIN_FREE_HEAP(),
       (unsigned long)sleeps);

  /*
     Uptime and boot reason, printed next to the heap because they are what
     make it readable.  A low-water figure equal to free over zero sleeps means
     one of two very different things -- nothing has parked yet, or something
     parked and restarted -- and these two lines are the difference.
  */
  outf("  uptime        %lu s, last boot: %s\r\n",
       (unsigned long)(millis() / 1000UL), RESET_REASON());

  outln("  the transceiver stays powered while parked: the TJA1051 has no standby");
}

/*
   The console side of the access module.

   `bonds` is the only way to see what the radio is doing from a bench, and
   `whitelist` is the only way to see whether lockdown will actually work --
   an entry filed under the wrong address type looks identical to a correct one
   from everywhere except here.
*/
static void cmdBonds(const char *a1, const char *a2) {
  if (a1 && !strcmp(a1, "forget")) {
    if (!a2) { outln("usage: bonds forget <index>   (see `bonds`)"); return; }
    uint8_t idx = (uint8_t)atoi(a2);
    if (bleAccess.forgetPeer(idx)) outf("bond %u forgotten\r\n", idx);
    else                           outf("no bond at index %u\r\n", idx);
    return;
  }
  if (a1 && !strcmp(a1, "erase")) {
    // Deliberately not reachable from the phone: the control characteristic
    // exposes forget-one, not forget-all.  A central that has been compromised
    // should not be able to lock the owner out of their own board.
    bleAccess.eraseAllBonds("`bonds erase` from the console");
    return;
  }
  if (a1) { outln("usage: bonds | bonds forget <n> | bonds erase"); return; }
  bleAccess.report(*io);
}

/*
   The bus mode, from the console.

   `mode` alone reports; `mode listen` and `mode write` move it.  There is
   deliberately no `mode save`: see BusMode.h for why the state has nowhere to
   be saved to.
*/
static void cmdMode(const char *arg) {
  if (arg) {
    if      (!strcmp(arg, "listen") || !strcmp(arg, "listen-only")) applyBusMode(BusMode::ListenOnly);
    else if (!strcmp(arg, "write"))                                 applyBusMode(BusMode::Write);
    else outln("usage: mode | mode listen | mode write");
    return;
  }

  outf("bus mode %s\r\n", BusMode::name(busMode.mode()));
  if (busMode.listenOnly()) {
    outln("  the controller is in TWAI listen-only mode: it drives nothing at all");
    outln("  no transmitted frames, no ACK bits, no error frames");
    outln("  and the TJA1051's S pin is high, so its transmitter is off too");
  } else {
    outln("  the node is a full participant on the bus and can transmit");
  }
  outf("  refused        %lu transmit attempt(s) while passive\r\n",
       (unsigned long)busMode.refused());
  outln("  listen-only is the boot default and write is never remembered:");
  outln("  a reboot, a brown-out or an ignition cycle all come back passive");
}

/*
   The sniffer, from the console.

   Turning it on opens the acceptance filters, which is the one thing in this
   sketch that deliberately gives up the protection canBringUp() exists to
   provide -- so it says so, every time, rather than only in a header.
*/
static void cmdSniff(const char *arg) {
  if (arg && (!strcmp(arg, "on") || !strcmp(arg, "off"))) {
    const bool on = !strcmp(arg, "on");
    sniffer.enable(on);
    canTouch();
    canApplyFilters();

    if (on) {
      // The app clears its grid on this line.  Sent before the first frame, so
      // a session can never start by drawing rows from the previous one.
      outln(SNIFF_RESET_LINE);
      outln("sniff on -- every id on the bus, reported when its bytes move");
      outln("  acceptance filters are WIDE OPEN: frames will be dropped on a");
      outln("  busy bus, which a sniffer survives and a transaction does not");
    } else {
      outln("sniff off -- filters back to 0x7E8-0x7EF");
    }
    return;
  }
  if (arg) { outln("usage: sniff | sniff on | sniff off"); return; }
  sniffer.report(*io);
}

static void cmdPower(const char *arg) {
  if (arg) {
    uint32_t mhz = (uint32_t)atoi(arg);
    /*
       40 MHz is the cheapest row in the datasheet table at 16.2 mA, and it is
       still not available -- but the reason has changed since the SPI bus went
       away, and the new one is worse.

       At or above 80 MHz the APB bus stays at 80 MHz; below that it follows the
       CPU.  The APB clock is what the TWAI peripheral divides down to make its
       time quantum, and the timing constant assumes 80 MHz: brp 8 gives a
       10 MHz tq and 20 tq per bit, so 500.000 kbit/s.  Halve the APB and the
       node is transmitting at 250 kbit/s onto a 500 kbit/s bus -- not a
       degraded link, a node that has silently left the network while still
       driving it.  The radio's floor is 80 MHz as well.
    */
    if (mhz != 80 && mhz != 160 && mhz != 240) {
      outln("power: 80, 160 or 240 MHz (below 80 the APB clock follows the CPU,");
      outln("       which would halve the CAN bit rate and detune the radio)");
      return;
    }
    SET_CPU_FREQ(mhz);
    outf("CPU now %u MHz\r\n", (unsigned)CPU_FREQ_MHZ());
    return;
  }

  outln("power");
  outf("  CPU           %u MHz\r\n", (unsigned)CPU_FREQ_MHZ());
  outf("  idle yield    %u ms, between transactions only\r\n", (unsigned)LOOP_IDLE_MS);
  outf("  BLE           %s\r\n", ble.connected() ? "connected" : "advertising, 100 ms interval");
  outln("  BLE TX power  -12 dBm");
  outf("  BLE bonds     %u of %u, pairing %s\r\n",
       bleAccess.bondCount(), bleAccess.maxBonds(),
       bleAccess.pairingOpen() ? "open" : "closed");
  outf("  light sleep   %s\r\n", ENABLE_LIGHT_SLEEP ? "on" : "off (see ENABLE_LIGHT_SLEEP)");
  outf("  state         %s\r\n", parked ? "Car off" : "Accessories on");
  outln("  transceiver   ~8-10 mA, always on: the TJA1051 has no standby mode");
  outln("  the 3V3 jumper is cut: the board is fed 3.3 V on the 3V3 pin, so the");
  outln("  whole node's current is in that one lead -- `power 240` then `power 80`");
}

static void cmdHelp() {
  outln("commands");
  outln("  scan          discover ECUs on the bus (0x7DF, service 01 PID 00)");
  outln("  pids <n>      walk the supported-PID chain on ECU n");
  outln("  live [n]      one sweep of the monitored PIDs");
  outln("  mon           toggle continuous polling");
  outln("  dtc           read stored faults from every ECU");
  outln("  clear         erase stored faults (service 04)");
  outln("  vin           read the VIN (service 09 PID 02)");
  outln("  name          read ECU names (service 09 PID 0A)");
  outln("  lamp          show the tracked lamp state for every ECU seen");
  outln("  lamp <n> <0|1>  set the LED on ECU n; state moves only on the ack");
  outln("  sim <n> <0|1>   start or stop the simulated bus traffic on ECU n");
  outln("  raw <hex>...  send arbitrary request bytes, e.g. raw 01 0C");
  outln("  mode          report the bus mode; listen-only is the boot default");
  outln("  mode listen|write   passive, or allowed to transmit (never saved)");
  outln("  sniff         report the frame sniffer");
  outln("  sniff on|off  stream every id on the bus, reported when its bytes move");
  outln("  power         report the power configuration");
  outln("  power <mhz>   set the CPU clock: 80, 160 or 240");
  outln("  can           controller state, resolved GPIOs, error counters");
  outln("  can clear     clear the fault record and the red light");
  outln("  park          accessory line, car-off/parked state, and sleep");
  outln("  bonds         BLE bonding, pairing, lockdown and console ownership");
  outln("  bonds forget <n>  drop one bonded phone by index");
  outln("  bonds erase   drop them all -- the console-side recovery");
  outln("  whitelist     what the controller was actually told to allow");
  outln("  help");
}

static void cmdScan() {
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) ecuSeen[i] = false;
  uint8_t req[2] = { OBD_SVC_CURRENT_DATA, 0x00 };
  outln("scanning...");
  sendRequest(true, 0, req, 2);
}

static void handleLine(char *s) {
  while (*s == ' ') s++;
  if (*s == '\0') return;

  // Tokenise once up front.  Pulling arguments out with further strtok() calls
  // inside a branch does not work: the earlier calls have already walked the
  // string, so the branch sees the end of it.
  char   *tok[8] = { NULL };
  uint8_t ntok   = 0;
  for (char *t = strtok(s, " "); t && ntok < 8; t = strtok(NULL, " ")) tok[ntok++] = t;
  if (ntok == 0) return;

  const char *cmd = tok[0];
  const char *a1  = (ntok > 1) ? tok[1] : NULL;
  const char *a2  = (ntok > 2) ? tok[2] : NULL;

  if (!strcmp(cmd, "help"))  { cmdHelp(); return; }
  if (!strcmp(cmd, "scan"))  { cmdScan(); return; }
  if (!strcmp(cmd, "power")) { cmdPower(a1); return; }
  if (!strcmp(cmd, "can"))   { cmdCan(a1);   return; }
  if (!strcmp(cmd, "park"))  { cmdPark();    return; }
  if (!strcmp(cmd, "mode"))  { cmdMode(a1);  return; }
  if (!strcmp(cmd, "sniff")) { cmdSniff(a1); return; }
  if (!strcmp(cmd, "bonds")) { cmdBonds(a1, a2); return; }
  if (!strcmp(cmd, "whitelist")) { bleAccess.reportWhitelist(*io); return; }

  if (!strcmp(cmd, "mon")) {
    // Refused up front rather than left to fail twice a second.  Turning it
    // *off* is always allowed, whatever the mode.
    if (!monitorOn && busMode.listenOnly()) {
      outln("refused: monitor polls the bus, and the bus is listen-only");
      outln("  `mode write` first, or use `sniff on` to watch it passively");
      return;
    }
    monitorOn = !monitorOn;
    tNextPoll = millis();
    outf("monitor %s\r\n", monitorOn ? "on" : "off");
    return;
  }

  if (!strcmp(cmd, "live")) {
    uint8_t req[1 + 6];
    req[0] = OBD_SVC_CURRENT_DATA;
    uint8_t n = MONITOR_PID_COUNT > 6 ? 6 : MONITOR_PID_COUNT;
    memcpy(req + 1, MONITOR_PIDS, n);
    if (a1) sendRequest(false, (uint8_t)atoi(a1), req, n + 1);
    else    sendRequest(true, 0, req, n + 1);
    return;
  }

  if (!strcmp(cmd, "pids")) {
    uint8_t ecu = a1 ? (uint8_t)atoi(a1) : 0;
    uint8_t req[4] = { OBD_SVC_CURRENT_DATA, 0x00, 0x20, 0x40 };
    sendRequest(false, ecu, req, 4);
    return;
  }

  if (!strcmp(cmd, "dtc")) {
    uint8_t req[1] = { OBD_SVC_STORED_DTC };
    sendRequest(true, 0, req, 1);
    return;
  }

  if (!strcmp(cmd, "clear")) {
    uint8_t req[1] = { OBD_SVC_CLEAR_DTC };
    outln("clearing stored faults on every ECU");
    sendRequest(true, 0, req, 1);
    return;
  }

  if (!strcmp(cmd, "vin")) {
    uint8_t req[2] = { OBD_SVC_VEHICLE_INFO, OBD_INFO_VIN };
    outln("only the module that owns the VIN will answer");
    sendRequest(true, 0, req, 2);
    return;
  }

  if (!strcmp(cmd, "name")) {
    uint8_t req[2] = { OBD_SVC_VEHICLE_INFO, OBD_INFO_ECU_NAME };
    sendRequest(true, 0, req, 2);
    return;
  }

  if (!strcmp(cmd, "lamp")) {
    if (!a1) { cmdLampState(); return; }
    if (!a2) { outln("usage: lamp <ecu> <0|1>, or `lamp` alone to show state"); return; }
    requestLamp((uint8_t)atoi(a1), atoi(a2) ? LampOn : LampOff);
    return;
  }

  if (!strcmp(cmd, "sim")) {
    if (!a1 || !a2) { outln("usage: sim <ecu> <0|1>"); return; }
    requestSim((uint8_t)atoi(a1), atoi(a2) != 0);
    return;
  }

  if (!strcmp(cmd, "raw")) {
    uint8_t req[7];
    uint8_t n = 0;
    for (uint8_t i = 1; i < ntok && n < 7; i++) {
      req[n++] = (uint8_t)strtoul(tok[i], NULL, 16);
    }
    if (n == 0) { outln("usage: raw 01 0C"); return; }
    sendRequest(true, 0, req, n);
    return;
  }

  outln("unknown command -- try `help`");
}

static void feedChar(char c) {
  if (c == '\r') return;
  if (c == '\n') {
    line[lineLen] = '\0';
    handleLine(line);
    lineLen = 0;
  } else if (lineLen < sizeof(line) - 1) {
    line[lineLen++] = c;
  }
}

// One parser, two pipes.  A command typed in the serial monitor and one sent
// from the phone take exactly the same path, so the app can never be exercising
// firmware the bench has not already covered.
static void pollConsole() {
  while (Serial.available()) feedChar((char)Serial.read());
  while (ble.available())    feedChar((char)ble.read());
}

// ---------------------------------------------------------------- buttons

static bool wasPressed(Button &b) {
  uint8_t reading = digitalRead(b.pin);
  if (reading != b.lastRead) { b.lastRead = reading; b.tChange = millis(); }
  if ((millis() - b.tChange) > DEBOUNCE_MS && reading != b.stable) {
    b.stable = reading;
    return (b.stable == LOW);
  }
  return false;
}

static void toggleLamp(uint8_t ecu) {
  if (txn.active) return;                 // let the outstanding request finish
  // Toggle from what has been confirmed, never from what was last asked for.
  // Unknown counts as off here, so the first press after boot turns the lamp on.
  requestLamp(ecu, (lampConfirmed[ecu] == LampOn) ? LampOff : LampOn);
}

// ---------------------------------------------------------------- setup

/*
   Bring the controller up.

   One call rather than the old begin()/filter/mode sequence, because on TWAI
   those are one operation: twai_driver_install() takes the mode and the filter
   together and there is no way to set either afterwards.

   The filter accepts 0x7E8..0x7EF, the OBD response range, and that is still
   survival rather than tidiness.  A standard frame carrying 8 data bytes is
   111 bits, about 130 with worst-case stuffing, so a saturated 500 kbit/s bus
   delivers a frame roughly every 222-260 us.  A car's powertrain bus at half
   load is a few thousand frames a second against a five-deep receive queue.
   Filtered, this node sees only the frames addressed to it.  Unfiltered -- as
   `sniff on` deliberately makes it -- it will drop frames, which is why the
   sniffer counts what it missed rather than pretending it saw everything.
*/
static void canBringUp() {
  if (!CAN.begin(CAN_RX_PIN, CAN_TX_PIN, CAN_S_PIN,
                 busMode.listenOnly(), sniffer.enabled(), io)) {
    ledErr("the TWAI driver would not install");
    outln("CAN init failed -- check the module's 3V3, GND, RX/TX and S wiring");
    return;
  }

  // Anything half-reassembled when the controller was reconfigured is gone.
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) ch[i].reset();
}

void setup() {
  Serial.begin(115200);
  delay(300);

  // Before anything else: the clock this runs at is the single biggest term in
  // the current budget, and nothing here needs the default 240 MHz.
  SET_CPU_FREQ(CPU_MHZ_DEFAULT);
  configurePowerManagement();

  pinMode(BTN_ECU0_PIN, INPUT_PULLUP);
  pinMode(BTN_ECU1_PIN, INPUT_PULLUP);

  // The accessory line reads the same whether it is the sense circuit's
  // open-drain output or a bench button to GND, because the pull-up supplies
  // the idle level in both cases.
  if (ACC_PIN >= 0) pinMode((uint8_t)ACC_PIN, INPUT_PULLUP);

  pinMode(LED_OK_PIN,  OUTPUT);
  pinMode(LED_ERR_PIN, OUTPUT);
  ledsOff();

  // One reassembly channel per ECU.  Flow control goes to that ECU's own
  // physical request address, not to 0x7DF -- a broadcast FC would be taken
  // by every node on the bus.  Binding is once; the reset inside canBringUp()
  // is what runs again after each power cycle.
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
    ch[i].begin(OBD_RSP_ID(i), OBD_REQ_ID(i));
  }

  /*
     The controller comes up passive, because busMode is passive and
     canBringUp() takes its mode from it rather than from a constant.  The
     transceiver's S pin follows, so the node is silent twice over before a
     single frame can be sent.
  */
  canBringUp();

  accLastRead  = accessoryLive();
  accChangedAt = millis();

  /*
     BleAccess owns the BLE stack and brings the console up as a passenger.
     One module has to: BLEDevice::createServer() is not idempotent, the
     server's callbacks slot holds one object, and advertising now follows a
     bond count that only this module knows.
  */
  bleAccess.begin(BLE_NAME, bleNvs, ble, BOND_RESET_PIN);
  trigger.begin(bleNvs);

  /*
     TODO -- the trigger is still wired but deaf, though for one fewer reason
     than before.

     Replacing the front end was supposed to unblock this, and it half did.
     What is left:

       1. The acceptance filter accepts 0x7E8-0x7EF only -- OBD *response* ids,
          which appear on the wire solely because this node asked.  Nothing a
          key fob sends gets through.  `sniff on` opens the filter completely,
          so this one is now a choice rather than a wall.
       2. GONE.  The rail policy that dropped the CAN half 60 s after the last
          request -- exactly the parked state stage 1 had to listen in -- does
          not exist any more.  The transceiver is powered whenever the board
          is, and a parked node still has a working receiver.
       3. Body-bus traffic on this car is 125 kbit/s (docs/vehicle-detals.txt)
          and this controller is initialised at 500.  Still a different bus,
          still not a filter setting -- but now a one-constant change
          (TWAI_BITRATE_CONFIG) against a controller that no longer needs a
          matching crystal, rather than a second front end.

     So setArmFrame/setCancelFrame/setIgnitionFrame are deliberately still not
     called: an unbound matcher is inert by construction rather than merely
     unlikely to fire, which is the only safe state for a placeholder that
     erases bonds.  Capturing the ids is now a `sniff on` at 125 kbit/s away.
  */

  // Publish the boot state before anything can ask about it.  The mirror is
  // already listen-only by construction; saying so explicitly means the one
  // line that has to agree with the silicon is written next to the silicon
  // being configured, rather than inferred from a default two files away.
  bleAccess.reportBusMode((uint8_t)busMode.mode());

  // The accessory line likewise, from the reading already taken above.  A phone
  // that connects before the line has moved once would otherwise be told "off"
  // by a mirror that had never been written -- right by accident on a parked
  // car and wrong on a running one.
  bleAccess.reportAccessory(accLastRead ? 1 : 0);
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) ch[i].silent = busMode.listenOnly();

  outln();
  outln("OBD-II tester ready -- 500 kbit/s, 11-bit addressing");
  outf("BLE advertising as \"%s\" (Nordic UART service)\r\n", BLE_NAME);
  outf("BLE bonds %u of %u, pairing %s\r\n",
       bleAccess.bondCount(), bleAccess.maxBonds(),
       bleAccess.pairingOpen() ? "open" : "closed");
  outf("CPU %u MHz\r\n", (unsigned)CPU_FREQ_MHZ());
  cmdHelp();
  outln();

  /*
     No opening scan any more, and its absence is the feature.

     A scan is a transmission, and this node boots passive -- so the line that
     used to run here would now be refused every time, training whoever reads
     the console to skip the one message that says the bus is protected.  A
     tool that starts by talking to a car it has just been plugged into is
     also the wrong default on its own merits.

     `mode write` then `scan` is two words, and now means something.
  */
  cmdMode(NULL);

  /*
     The one thing most likely to waste an evening.  An unwired accessory line
     reads "off" through its pull-up, the node parks a second later and forces
     itself passive, and every symptom after that -- nothing transmitted, the
     transceiver's S pin high, `mode write` apparently ignored -- points at the
     CAN wiring rather than at a pin nobody connected.
  */
  if (ACC_PIN >= 0 && !accessoryLive()) {
    outln();
    outf("NOTE: accessory line D%d reads OFF -- this node will park in %lu ms\r\n",
         (int)ACC_PIN, (unsigned long)ACC_DEBOUNCE_MS);
    outln("  parking forces listen-only, so nothing will reach the bus.");
    outln("  Ground D8 (or hold the accessory button) to work on the bench,");
    outln("  or set ACC_PIN to -1 if this rig has no accessory line at all.");
  }

  outln("`mode write` then `scan` to talk to the bus; `sniff on` to watch it");
}

// ---------------------------------------------------------------- loop

void loop() {
  /*
     Drain the controller first.  At 500 kbit/s frames arrive faster than a
     print statement completes, and the receive queue is five deep -- better
     than the MCP2515's two, and still about 1.1 ms of back-to-back traffic.

     No INT pin to poll any more, and no guard against reading one that is not
     powered: receive() reports an empty queue directly.  It is non-blocking by
     construction (twai_receive with a zero timeout), which is the thing to
     preserve here -- the default would block, and a leader that blocked on a
     quiet bus would stop servicing its console, its BLE link and its buttons.
  */
  CanFrame frame;
  while (CAN.receive(frame)) {
    // Before the transport, because ch[i].feed() breaks out of the loop the
    // moment a channel claims the frame, and both of these have to see every
    // one.  Both are pure by contract -- no flash, no printing -- so they cost
    // a few comparisons here rather than the 10-20 ms an NVS commit would cost.
    trigger.feed(frame);
    sniffer.feed(frame);

    for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
      if (ch[i].feed(CAN, frame.id, frame.data, frame.dlc)) break;
    }
  }

  /*
     Then the controller's own complaints.

     This is new, and it is the reason the red LED can mean anything.  The
     MCP2515 had no equivalent worth polling; TWAI latches bus-off, error-
     passive, arbitration and queue-overrun conditions and hands them over on
     request.

     Bus-off is the one that earns the recovery call.  A node in write mode on
     a bench where nothing else is powered gets no acknowledgement for anything
     it sends, its transmit error counter climbs to 255, and the controller
     takes itself off the bus permanently until asked to come back.  Without
     this it looks exactly like a broken wire.
  */
  {
    const uint32_t a = CAN.alerts();
    if (a & TWAI_ALERT_BUS_OFF) {
      ledErr("bus-off -- nothing acknowledged what this node sent");
      CAN.recover();
    }
    if (a & TWAI_ALERT_ERR_PASS)      ledErr("error-passive -- the error counters climbed");
    if (a & TWAI_ALERT_TX_FAILED)     ledErr("a transmission failed");
    if (a & TWAI_ALERT_RX_QUEUE_FULL) ledErr("receive queue overran -- frames were lost");
    if (a & TWAI_ALERT_BUS_RECOVERED) outln("  bus recovered");
  }

  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
    ch[i].poll();

    if (ch[i].ready()) {
      const uint8_t *d = ch[i].data();
      uint16_t       n = ch[i].length();

      // 0x78 means "still working" -- the deadline widens from P2 to P2*
      // rather than the request being treated as answered.
      if (n >= 3 && d[0] == OBD_NEGATIVE_RESPONSE && d[2] == OBD_NRC_RESPONSE_PENDING) {
        if (txn.active) txn.deadline = millis() + OBD_P2_STAR_MS;
        if (!txn.quiet) outf("  [ECU %u] response pending, waiting up to P2* (5 s)\r\n", i);
      } else {
        ecuSeen[i] = true;
        if (txn.active) txn.responders++;
        applyResponse(i, d, n);          // state first, whether or not we print
        if (!txn.quiet || d[0] == OBD_NEGATIVE_RESPONSE) printResponse(i, d, n);
      }
      ch[i].consume();
    }

    if (ch[i].status() == IsoTpRx<128>::Aborted) {
      if (!txn.quiet) outf("  [ECU %u] transfer aborted (sequence error or N_Cr timeout)\r\n", i);
      ch[i].reset();
    }
  }

  if (txn.active && (int32_t)(millis() - txn.deadline) >= 0 && !anyAssembling()) {
    // A physical request has one possible answer; a functional one is left to
    // run the full window so every ECU that wants to speak gets the chance.
    finishTransaction();
  }

  if (wasPressed(btn0)) toggleLamp(0);
  if (wasPressed(btn1)) toggleLamp(1);

  pollConsole();

  /*
     The cool half of the trigger.  Everything that writes flash or prints
     happens here rather than in feed(), and bleAccess.poll() is where every
     advertising and lockdown decision is made -- never in a BLE callback, where
     the server's own connection counter is off by one in both directions and a
     flash erase would stall the radio.
  */
  switch (trigger.poll()) {
    case ResetTrigger<BleAccessNvs>::Armed:
      outln("BLE reset ARMED -- it will run on the next ignition-on");
      outln("  five lock presses with the ignition off cancels it");
      bleAccess.setArmedFlag(true);
      break;
    case ResetTrigger<BleAccessNvs>::Cancelled:
      outln("BLE reset cancelled -- bonds untouched");
      bleAccess.setArmedFlag(false);
      break;
    case ResetTrigger<BleAccessNvs>::Reset:
      outln("BLE reset EXECUTING -- erasing every bond");
      bleAccess.eraseAllBonds("armed fob sequence, ignition on");
      bleAccess.setArmedFlag(false);
      break;
    default:
      break;
  }

  bleAccess.poll();

  /*
     A bus mode asked for over BLE, applied here.

     BleAccess deliberately does not do this itself: the mode is an SPI
     transaction against a controller this file owns, and running it on the BLE
     task inside a GATT callback is the same mistake as committing NVS there.
     The result goes back the way every other refusal does -- through the state
     characteristic's result code -- because a write is ACKed before the
     firmware has looked at it and no ATT error is reachable.
  */
  uint8_t wantMode;
  if (bleAccess.takeBusModeRequest(wantMode)) {
    const bool ok = applyBusMode(wantMode ? BusMode::Write : BusMode::ListenOnly);
    bleAccess.setCommandResult(ok ? BLE_ACCESS_OK : BLE_ACCESS_ERR_MODE_REFUSED);
  }

  // After the console reader, so a `sniff off` typed this pass takes effect
  // before another line goes out, and after bleAccess.poll() so a mode change
  // cannot land between a frame and the line reporting it.
  sniffer.poll(*io);

  if (monitorOn && !txn.active && (int32_t)(millis() - tNextPoll) >= 0) {
    tNextPoll = millis() + MONITOR_MS;
    uint8_t req[1 + 6];
    req[0] = OBD_SVC_CURRENT_DATA;
    uint8_t n = MONITOR_PID_COUNT > 6 ? 6 : MONITOR_PID_COUNT;
    memcpy(req + 1, MONITOR_PIDS, n);
    outf("-- poll ECU %u --\r\n", monitorEcu);
    sendRequest(false, monitorEcu, req, n + 1);

    // Alternate between the ECUs that actually answered the scan.
    for (uint8_t k = 1; k <= OBD_ECU_COUNT; k++) {
      uint8_t cand = (uint8_t)((monitorEcu + k) % OBD_ECU_COUNT);
      if (ecuSeen[cand]) { monitorEcu = cand; break; }
    }
  }

  ledService();

  /*
     Parked or live.

     One decision, taken here and nowhere else -- the same rule BleAccess
     follows for its own policy, and for the same reason: a state this
     consequential taken inside a callback is a state nobody can reconstruct
     from a console log afterwards.

     Three things gate it, and each is there for a specific failure:

       - the accessory line, debounced over a full second.  Cranking drops it
         for a few hundred milliseconds, and a node that parked on that would
         go to sleep exactly as the engine started.
       - nothing in flight.  Parking mid-transaction would strand a
         half-reassembled ISO-TP transfer and report it as a timeout.
       - nobody connected.  A phone in the middle of a session holds the node
         awake; the alternative is a console that dies mid-command.
  */
  {
    const bool live = accessoryLive();
    if (live != accLastRead) {
      accLastRead  = live;
      accChangedAt = millis();
    }

    const bool settled = (uint32_t)(millis() - accChangedAt) >= ACC_DEBOUNCE_MS;
    const bool busy    = txn.active || anyAssembling() || monitorOn;

    /*
       The app gets the debounced line, not the raw pin.

       Deliberately inside the `settled` gate rather than next to the read
       above.  Cranking drops the accessory line for a few hundred
       milliseconds, and an indicator that blinks off every time the engine
       starts is exactly the failure ACC_DEBOUNCE_MS was added to prevent --
       reporting the raw pin would put that failure back on the phone after
       going to the trouble of keeping it off the node.

       It is also the same value parking decides on, which is the point: two
       readers of one debounce, rather than a second one to keep in step.
    */
    if (settled) bleAccess.reportAccessory(accLastRead ? 1 : 0);

    /*
       PARKING AND WAKING ARE NOT THE SAME CONDITION, and writing them as one
       was a bug worth describing rather than quietly deleting.

       The obvious form is a single `wantPark` that everything reads from.  It
       is wrong because `busy` belongs in only one of the two directions.  With
       one condition, every transaction went: request starts -> busy -> the
       node "wakes" -> request finishes -> not busy -> the node parks again --
       and parking forces listen-only.  So `mode write` survived exactly one
       request and then silently reverted, with the transceiver's S pin going
       back high.  From the outside that is a node that ignores `mode write`
       for no visible reason.

       So: `busy` PREVENTS PARKING and nothing else.  What wakes a parked node
       is presence -- the accessory line coming back, or a phone connecting --
       because those are the two things that mean somebody is there.  Work does
       not wake it, which is what stops the cycle.
    */
    /*
       Three readers, because "somebody is there" has three shapes and the
       console only knows about one of them.

       ble.connected() is the console session -- who owns the pipe.  A phone
       that has connected but not yet finished pairing owns no session, so on
       its own that test would call the node unoccupied in the middle of a
       handshake and park on top of it.  peerCount() is link occupancy, which
       is the question actually being asked.
    */
    const bool present = live || ble.connected() || bleAccess.peerCount() > 0;

    if (!parked && settled && !present && !busy) {
      /*
         Force passive on the way in, both locks.  A node going to sleep must
         not be a bus participant: it cannot answer anything useful, and an ACK
         from a node nobody is talking to is still participation.  BusMode
         drives the controller into listen-only and TwaiBus takes the
         transceiver's S pin high with it, so neither depends on the other
         being right.

         Only on the way in.  A `mode write` typed afterwards is honoured --
         it was asked for explicitly, and a node that refused to leave
         listen-only while parked would be indistinguishable from one that had
         ignored the command.  `park` reports the combination.
      */
      if (busMode.writeEnabled()) {
        applyBusMode(BusMode::ListenOnly);
        outln("  accessory off -- forced listen-only");
      }
      parked = true;

      /*
         Advertise fast while parked.

         The window is half a second and a connection needs two advertisements
         inside it -- the phone discovers on one and its controller answers a
         later one -- so at the 100 ms interval a live node uses, the last fifth
         of every window would be a dead zone.  At 20-30 ms the dead zone is
         about 50 ms instead.

         It costs nothing.  The controller holds the radio up for the whole
         window regardless of interval (no modem sleep on this core), so the
         window's ~110 mA is paid either way and the extra events are free.
      */
      bleAccess.setAdvertisingInterval(PARK_ADV_MIN, PARK_ADV_MAX);
      outln("  Car off");
    } else if (parked && present) {
      parked = false;

      /*
         Back to the live advertising rate.

         The park interval is three to five times what a node that is awake
         continuously needs, and nobody is waiting on a window any more -- so
         holding it would be current spent on latency that no longer exists.
      */
      bleAccess.setAdvertisingInterval(LIVE_ADV_MIN, LIVE_ADV_MAX);

      outln("  Accessories on");
      ledOk();
    }
  }

  /*
     Sleep only when parked AND idle.  Parked is a statement about the car;
     busy is a statement about this loop, and a transaction started from the
     USB console while parked still has to be serviced hot -- the drain at the
     top of loop() runs either way, but sleeping between its consecutive
     frames would lose them.
  */
  if (parked && !txn.active && !anyAssembling() && !monitorOn) {
    ledsOff();          // 2-5 mA each; leaving one lit undoes the whole point
    ble.flush();
    sleeps++;

#if ENABLE_LIGHT_SLEEP
    /*
       Sleep, wake, put advertising back on air, and hold the loop open long
       enough for a phone to reach it.

       THE RADIO IS NOT TORN DOWN, and that is the bench's decision rather than
       a shortcut.  This block used to destroy and rebuild the whole BLE stack
       around the sleep so that nothing crossed a tick; it ran 68 cycles clean
       while parked and idle, and crashed every single time a phone connected
       during the window.  BleAccess.h records why, at length, because it is the
       first thing anyone will think of again.

       So the stack stays built and light sleep takes the radio on its own --
       which it does regardless, this core having no modem sleep to coordinate
       with.  What crosses a tick is a GATT database and a bond store, both of
       which are meant to.

       Advertising is restarted unconditionally on the far side.  Whether the
       controller resumes on its own after its clocks come back is not written
       down anywhere, and two GAP round trips cost a few milliseconds against
       the 28 ms a full rebuild took.
    */
    gpio_wakeup_enable(TwaiBus::gpioOf(ACC_PIN), GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    esp_sleep_enable_timer_wakeup((uint64_t)PARK_TICK_MS * 1000ULL);
    esp_light_sleep_start();

    bleAccess.advertisingRestart();

    /*
       The window runs after the sleep rather than before it so the park
       decision stays in the one place above that owns it: falling out of the
       bottom of loop() means the next pass re-evaluates `present` with the peer
       count already updated, rather than this block deciding for itself.

       It breaks on a link rather than on a console session, for the same reason
       `present` counts peers -- a phone mid-pairing owns no session yet.
    */
    {
      const uint32_t windowEnd = millis() + PARK_WINDOW_MS;
      while ((int32_t)(millis() - windowEnd) < 0) {
        bleAccess.poll();
        while (ble.available()) feedChar((char)ble.read());
        if (bleAccess.peerCount() > 0 || bleAccess.linkActive()) break;
        delay(LOOP_IDLE_MS);
      }
    }
#else
    // Compiled out until the bench answers the BLE question -- see
    // ENABLE_LIGHT_SLEEP.  The node still parks, still forces itself passive
    // and still reports it; it simply idles instead of sleeping, so the
    // behaviour under test is the state machine rather than the power saving.
    delay(LOOP_IDLE_MS);
#endif
    return;
  }

  // Yield only when nothing is in flight.  A transaction has to be serviced
  // hot, but between them the idle task can reach WAITI, which is the
  // difference between 28.4 mA and 22.0 mA at 80 MHz.
  if (!txn.active && !anyAssembling()) {
    ble.flush();                        // push any partial line before napping
    delay(LOOP_IDLE_MS);
  }
}
