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

   THE NODE BOOTS PASSIVE.  The MCP2515 comes up in listen-only mode on every
   power-up, and stays there until somebody asks for `mode write` -- which is
   never remembered, so the next boot is passive again.  Nothing is
   transmitted in that state: no frames, no ACK bits, no error frames.  See
   BusMode.h for why the state has nowhere to be saved to, rather than merely
   not being saved.

   Serial console, 115200 -- type `help`.

   Wiring
     MCP2515  VCC -> 5V,  GND -> GND
              CS  -> D10, SI -> D11, SO -> D12, SCK -> D13, INT -> D2
     Buttons  D3 -> button -> GND,  D4 -> button -> GND  (internal pull-ups)
     Recovery D7 -> jumper -> GND, held 3 s, erases every BLE bond
              (internal pull-up; leave it open in normal use)

   Note on levels: the ESP32-S3 pins are not 5V tolerant.  If the MCP2515
   module is running from 5V, its SO output needs a divider or a level
   shifter into D12; powering the module from 3V3 also works on most of the
   common boards, at the cost of transceiver margin.
*/

#include <SPI.h>
#include <mcp_can.h>
#include <CanObd.h>
#include <Obd2Pids.h>
#include <BleConsole.h>
#include <CanFrame.h>
#include <BusMode.h>
#include <Sniffer.h>
#include <ResetTrigger.h>
#include <BleAccess.h>
#include "leader_types.h"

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
const uint8_t CAN_CS_PIN    = D10;
const uint8_t CAN_INT_PIN   = D2;
const uint8_t CAN_SCK_PIN   = D13;
const uint8_t CAN_MOSI_PIN  = D11;
const uint8_t BTN_ECU0_PIN  = D3;
const uint8_t BTN_ECU1_PIN  = D4;

/*
   BLE recovery.  Ground this pin for three seconds and every bond is erased,
   the whitelist is cleared and the board goes back to accepting pairing.

   It exists because the other way back in -- the fob and ignition sequence in
   ResetTrigger.h -- depends on frame ids nobody has captured yet, and a dongle
   sealed behind a dash with a bond for a phone that no longer exists is a
   dongle that has to come out with a trim tool.

   An int8_t passed to begin(), not a #define tested with #if.  Dn is a
   `static constexpr uint8_t` on this core rather than a macro, so the
   preprocessor cannot see it -- and worse, D7 is GPIO 7 under Arduino's core
   and GPIO 10 under Espressif's.  A #define here would compile clean on both
   and drive a different pin on one.  -1 means no pin is fitted.
*/
const int8_t  BOND_RESET_PIN = D7;

#define MCP_CRYSTAL MCP_8MHZ

const unsigned long DEBOUNCE_MS = 30;
const uint32_t      MONITOR_MS  = 500;      // between polls in monitor mode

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
   between transactions.  During one the loop must stay hot, because two
   MCP2515 receive buffers hold roughly 440 us of back-to-back frames and a 2 ms
   nap would lose consecutive frames mid-transfer.
*/
#define CPU_MHZ_DEFAULT 80
#define LOOP_IDLE_MS     2

/*
   Automatic light sleep -- the biggest lever left, and the one that decides
   whether the 20-30 mA budget is reachable at all.

   Between connection events the CPU drops to 240 uA (Table 5-10) instead of
   the 36.1 mA it burns sitting in WAITI.  At a 5 % duty cycle that turns the
   CPU term from 36.1 mA into about 2.4 mA, which is the difference between a
   node that draws 64 mA and one that draws 30.

   It is off by default because it has not been proven on this board, and
   turning it on blind is how you get a reader that works for ten minutes.
   Two things to check on the bench before trusting it:

     - SPI across a sleep boundary.  Light sleep powers down peripheral
       domains; if the MCP2515 transaction that spans a sleep comes back as
       0xFF, this is why.
     - CAN latency.  Waking takes a few hundred microseconds, and the MCP2515
       holds only two frames.  Raise the flow-control STmin the tester asks for
       (IsoTpRx::fcStMin) if consecutive frames start going missing.

   Measure with `power` on either side of the change; do not assume.
*/
#define ENABLE_LIGHT_SLEEP 0

/*
   Power gating for the CAN half.

   The MCP2515 and the transceiver are 23 mA that no firmware can reduce --
   neither part has a usable idle state on this board.  Switching their supply
   is the only way to get rid of them, and it removes exactly the two terms the
   rest of this file cannot touch.

   Two switch shapes are supported by the same code, because the choice is a
   board decision and not a firmware one:

     load switch / MOSFET    CAN_RAIL_SET_PIN only.  High = rail on.
     latching relay          SET and RESET coils, pulsed.  Zero holding current,
                             and the relay remembers its state across a power
                             cut -- which is why setup() always drives it to a
                             known one rather than assuming.

   Leave both pins at -1 and nothing changes: the rail is treated as always on
   and every path below compiles to what it was.
*/
#define CAN_RAIL_SET_PIN    -1     // load switch: the only pin.  relay: SET coil
#define CAN_RAIL_RESET_PIN  -1     // relay only; -1 selects level control
#define CAN_RAIL_PULSE_MS   20     // coil pulse for a latching relay
#define CAN_RAIL_SETTLE_MS  10     // rail rise + MCP2515 crystal start-up

// How long the bus may sit unused before the rail is dropped.  This is an
// *idle* timeout, not a fixed window: a session that keeps asking questions
// keeps the rail up, and one that goes quiet pays nothing.
#define CAN_RAIL_IDLE_MS    60000

#if defined(ARDUINO_ARCH_ESP32) && ENABLE_LIGHT_SLEEP
#include <esp_pm.h>
#endif

#if defined(ARDUINO_ARCH_ESP32)
  #define CPU_FREQ_MHZ()   getCpuFrequencyMhz()
  #define SET_CPU_FREQ(m)  setCpuFrequencyMhz(m)
#else
  #define CPU_FREQ_MHZ()   0
  #define SET_CPU_FREQ(m)  ((void)(m))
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

MCP_CAN      CAN(CAN_CS_PIN);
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

bool     canRailOn   = (CAN_RAIL_SET_PIN < 0);   // no switch fitted => always on
uint32_t canRailUsed = 0;
bool     bleWasConnected = false;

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

// --------------------------------------------------------------- CAN rail

static void canBringUp();          // re-initialises the controller after power
static void canRailDown() __attribute__((unused));

static void canRailSwitch(bool on) {
#if CAN_RAIL_SET_PIN >= 0
  if (CAN_RAIL_RESET_PIN >= 0) {
    // Latching relay: a pulse on one coil or the other. Nothing is held.
    uint8_t coil = on ? (uint8_t)CAN_RAIL_SET_PIN : (uint8_t)CAN_RAIL_RESET_PIN;
    digitalWrite(coil, HIGH);
    delay(CAN_RAIL_PULSE_MS);
    digitalWrite(coil, LOW);
  } else {
    digitalWrite((uint8_t)CAN_RAIL_SET_PIN, on ? HIGH : LOW);
  }
#else
  (void)on;
#endif
}

// Unused in the default build, where no switch is fitted and the rail is
// always on -- but referenced from three places once one is.
static void __attribute__((unused)) canRailDown() {
  if (!canRailOn || CAN_RAIL_SET_PIN < 0) return;

  /*
     Float every line the ESP32 drives into the MCP2515 *before* cutting its
     supply.  This is the step that is easy to miss and expensive to debug: a
     3.3 V output into an unpowered chip forward-biases that chip's input ESD
     clamp, and the current flows through the clamp into its dead VDD rail.
     The rail floats up to roughly 2.6 V instead of 0, both chips half-run, and
     the 23 mA you were switching off comes back as leakage through a path that
     no meter is watching.
  */
  SPI.end();
  pinMode(CAN_SCK_PIN,  INPUT);
  pinMode(CAN_MOSI_PIN, INPUT);
  pinMode(CAN_CS_PIN,   INPUT);

  canRailSwitch(false);
  canRailOn = false;
}

static void canRailUp() {
  if (canRailOn) return;

  canRailSwitch(true);
  // Rail rise plus the MCP2515's crystal start-up.  Talking to it before the
  // oscillator is running gets nothing back and looks like a wiring fault.
  delay(CAN_RAIL_SETTLE_MS);

  pinMode(CAN_CS_PIN, OUTPUT);
  digitalWrite(CAN_CS_PIN, HIGH);

  canRailOn = true;
  canBringUp();
}

// Marks the bus as wanted now, bringing the rail up if it is down.
static void canRailTouch() {
  canRailUsed = millis();
  if (!canRailOn) {
    outln("  CAN rail up");
    canRailUp();
  }
}

/*
   Acceptance filters and bus mode, always together and always in this order.

   Sniffing needs the filters open and diagnostics needs them shut, so this is
   the one place that decides which.  The bus mode is re-asserted at the end
   rather than assumed, because both of the calls above it move the controller:
   begin() leaves it in loopback, and init_Mask/init_Filt walk it through
   configuration mode and back.  Neither is obvious from the call site, and
   getting it wrong produces a node that receives nothing and looks unwired.
*/
static void canApplyFilters() {
  if (sniffer.enabled()) canObdAcceptAll(CAN);
  else                   canObdSetFilters(CAN, 0x7F8, OBD_ID_RSP_BASE, OBD_ID_RSP_BASE);

  if (!busMode.apply(CAN)) {
    outln("MCP2515 refused the bus mode -- the node is staying passive");
  }
}

/*
   The only place the bus mode moves, whether the request came from the console
   or from a phone.  Both paths land here so the app can never be driving a
   code path the bench has not already covered.
*/
static bool applyBusMode(BusMode::Mode want) {
  // The controller has to be awake to be told anything, and with a rail switch
  // fitted it may not be.  Bringing it up re-applies the *current* mode on the
  // way through, which is harmless -- the change lands immediately after.
  canRailTouch();

  const bool ok = busMode.set(CAN, want);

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
     enforcement -- it is in MCP2515 Listen-Only mode and would not drive the
     bus whatever this function did -- but a request that simply disappeared
     into a silent chip would reach the app as a timeout, which reads as a
     wiring fault rather than as a setting.

     Printed even when `quiet` is set.  Everything else quiet suppresses is
     routine monitor chatter; a refusal never is, and the one thing the app
     must never do is fail silently here.
  */
  if (!busMode.allowTransmit()) {
    outln("refused: the bus is in listen-only mode -- nothing was transmitted");
    outln("  `mode write` allows it, until the next reboot");
    return false;
  }

  canRailTouch();                             // no bus without power on it

  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) ch[i].reset();

  uint32_t id = functional ? OBD_ID_FUNCTIONAL : OBD_REQ_ID(ecu);
  uint8_t  f[8];
  f[0] = (uint8_t)(ISOTP_PCI_SF | len);
  memcpy(f + 1, payload, len);

  if (!isotpSendRaw(CAN, id, f, len + 1)) {
    // With no other node powered up there is nobody to ACK the frame, and the
    // MCP2515 reports the failure rather than pretending.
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

static void cmdRail(const char *arg) {
#if CAN_RAIL_SET_PIN < 0
  (void)arg;
  outln("no rail switch fitted -- CAN_RAIL_SET_PIN is -1, the CAN half is always powered");
  outln("the MCP2515 and transceiver are 23 mA that nothing here can reduce");
#else
  if (arg && !strcmp(arg, "on"))       canRailTouch();
  else if (arg && !strcmp(arg, "off")) canRailDown();

  outf("CAN rail %s\r\n", canRailOn ? "up" : "down");
  outf("  switch        %s\r\n",
       CAN_RAIL_RESET_PIN >= 0 ? "latching relay, pulsed" : "level-controlled load switch");
  outf("  idle timeout  %lu s\r\n", (unsigned long)(CAN_RAIL_IDLE_MS / 1000));
  outln("  worth ~23 mA while down: MCP2515 10 mA + transceiver 13 mA");
#endif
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
    outln("  the MCP2515 is in listen-only mode: it drives nothing at all");
    outln("  no transmitted frames, no ACK bits, no error frames");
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
    canRailTouch();          // the filters live in the controller, so wake it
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
    // 40 MHz is the cheapest row in the datasheet table at 16.2 mA, and it is
    // not available here: at or above 80 MHz the APB bus stays at 80 MHz, but
    // below that it follows the CPU, which detunes the radio and the SPI clock
    // together.  A BLE peripheral's floor is 80.
    if (mhz != 80 && mhz != 160 && mhz != 240) {
      outln("power: 80, 160 or 240 MHz (below 80 the APB clock follows the CPU");
      outln("       and takes the radio and SPI timing with it)");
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
  outf("  CAN rail      %s\r\n", CAN_RAIL_SET_PIN < 0 ? "always on (no switch fitted)"
                                                       : (canRailOn ? "up" : "down"));
  outln("  A/B it with a meter in the 5 V lead: `power 240` then `power 80`");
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
  outln("  raw <hex>...  send arbitrary request bytes, e.g. raw 01 0C");
  outln("  mode          report the bus mode; listen-only is the boot default");
  outln("  mode listen|write   passive, or allowed to transmit (never saved)");
  outln("  sniff         report the frame sniffer");
  outln("  sniff on|off  stream every id on the bus, reported when its bytes move");
  outln("  power         report the power configuration");
  outln("  power <mhz>   set the CPU clock: 80, 160 or 240");
  outln("  rail          report the CAN power rail");
  outln("  rail on|off   force it, for measuring");
  outln("  bonds         report BLE bonding, pairing and lockdown state");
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
  if (!strcmp(cmd, "rail"))  { cmdRail(a1);  return; }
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
   Everything the controller forgets when its supply goes away.  The MCP2515
   comes out of reset in configuration mode with no filters and no baud rate,
   so this has to run again after every rail power-on -- not just at boot.
*/
static void canBringUp() {
  uint8_t tries = 0;
  while (CAN.begin(MCP_STDEXT, CAN_500KBPS, MCP_CRYSTAL) != CAN_OK) {
    if (++tries >= 5) {
      outln("MCP2515 init failed -- check SPI wiring, the crystal, and the rail");
      return;
    }
    delay(50);
  }

  /*
     Accept only 0x7E8..0x7EF, the OBD response range: mask 0x7F8 compares the
     top eight bits and ignores the low three, so all eight ECU addresses match
     one filter.

     This is not tidiness, it is survival.  A standard frame carrying 8 data
     bytes is 111 bits, about 130 with worst-case stuffing, so a saturated
     500 kbit/s bus delivers a frame roughly every 222-260 us.  A car's
     powertrain bus running at half load is a few thousand frames a second,
     and the MCP2515 has exactly two receive buffers.  Filtered, this node sees
     only the handful of frames addressed to it and the rest never leave the
     controller.  Unfiltered, it drops frames it needed.
  */
  canApplyFilters();

  // Anything half-reassembled when the power went away is gone.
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
  pinMode(CAN_INT_PIN, INPUT);

  // One reassembly channel per ECU.  Flow control goes to that ECU's own
  // physical request address, not to 0x7DF -- a broadcast FC would be taken
  // by every node on the bus.  Binding is once; the reset inside canBringUp()
  // is what runs again after each power cycle.
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
    ch[i].begin(OBD_RSP_ID(i), OBD_REQ_ID(i));
  }

#if CAN_RAIL_SET_PIN >= 0
  pinMode((uint8_t)CAN_RAIL_SET_PIN, OUTPUT);
  digitalWrite((uint8_t)CAN_RAIL_SET_PIN, LOW);
  #if CAN_RAIL_RESET_PIN >= 0
  pinMode((uint8_t)CAN_RAIL_RESET_PIN, OUTPUT);
  digitalWrite((uint8_t)CAN_RAIL_RESET_PIN, LOW);
  #endif
  // A latching relay remembers where it was left, including across a battery
  // disconnect, so the state at boot is whatever the last session chose.
  // Drive it somewhere known rather than reading it back or assuming.
  canRailOn = true;      // force canRailDown() to actually do the work
  canRailDown();
  outln("CAN rail parked off; it comes up on the first request");
#else
  canBringUp();
#endif

  /*
     BleAccess owns the BLE stack and brings the console up as a passenger.
     One module has to: BLEDevice::createServer() is not idempotent, the
     server's callbacks slot holds one object, and advertising now follows a
     bond count that only this module knows.
  */
  bleAccess.begin(BLE_NAME, bleNvs, ble, BOND_RESET_PIN);
  trigger.begin(bleNvs);

  /*
     TODO -- the trigger is wired but deaf, and stays that way until the CAN
     front end is replaced.

     Three separate things stop a fob press reaching it today:

       1. The acceptance filters below accept 0x7E8-0x7EF only -- OBD *response*
          ids, which appear on the wire solely because this node asked.  Nothing
          a key fob sends can get through them.
       2. The rail policy drops the CAN half 60 s after the last request and
          immediately when the phone disconnects, which is exactly the parked
          state stage 1 has to listen in.
       3. Body-bus traffic on this car is 125 kbit/s (docs/vehicle-detals.txt)
          and this controller is initialised at 500.  That one is not a filter
          setting, it is a different bus.

     So setArmFrame/setCancelFrame/setIgnitionFrame are deliberately not called:
     an unbound matcher is inert by construction rather than merely unlikely to
     fire, which is the only safe state for a placeholder that erases bonds.
  */

  // Publish the boot state before anything can ask about it.  The mirror is
  // already listen-only by construction; saying so explicitly means the one
  // line that has to agree with the silicon is written next to the silicon
  // being configured, rather than inferred from a default two files away.
  bleAccess.reportBusMode((uint8_t)busMode.mode());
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
  outln("`mode write` then `scan` to talk to the bus; `sniff on` to watch it");
}

// ---------------------------------------------------------------- loop

void loop() {
  // Drain the controller first: at 500 kbit/s frames arrive faster than a
  // print statement completes, and the MCP2515 only buffers two.
  // canRailOn is not redundant. With the rail down the MCP2515's INT pin sits
  // at 0 V, which through the divider reads as a permanent active-low "frame
  // waiting" -- so without this the loop would spin on an empty controller for
  // as long as the power saving lasted.
  while (canRailOn && digitalRead(CAN_INT_PIN) == LOW) {
    // INT32U, not uint32_t: readMsgBuf takes INT32U* and the library defines
    // that as `unsigned long` on every target (a plain #define in
    // mcp_can_dfs.h, not a width-matched typedef). On the ESP32 uint32_t is
    // `unsigned int`, which is a DIFFERENT type from `unsigned long` even
    // though both are 32 bits -- and a pointer to one does not convert to a
    // pointer to the other. Taking the type from the library rather than
    // guessing its width is what keeps this compiling on any toolchain.
    INT32U   rxId;
    uint8_t  len = 0;
    uint8_t  buf[8];
    if (CAN.readMsgBuf(&rxId, &len, buf) != CAN_OK) break;
    rxId &= 0x1FFFFFFF;

    // Before the transport, because ch[i].feed() breaks out of the loop the
    // moment a channel claims the frame, and both of these have to see every
    // one.  Both are pure by contract -- no flash, no printing -- so they cost
    // a few comparisons here rather than the 10-20 ms an NVS commit would cost,
    // which at 500 kbit/s is 40-90 frames into a controller that buffers two.
    // Built once and shared: two calls to canFrameOf would copy the payload
    // twice for no reason, in the hottest loop in the sketch.
    const CanFrame frame = canFrameOf(rxId, buf, len);
    trigger.feed(frame);
    sniffer.feed(frame);

    for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
      if (ch[i].feed(CAN, rxId, buf, len)) break;
    }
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

#if CAN_RAIL_SET_PIN >= 0
  /*
     Rail policy: follow demand, not a clock.

     A fixed on-window is the obvious design and the wrong one -- it cuts the
     bus out from under a session that is still being used.  What actually
     matters is whether anyone is asking questions, so the rail follows use:
     up on the first request, down after the bus has been quiet, and down at
     once when the phone disconnects, because then nobody can ask anything.
  */
  const bool bleNow = ble.connected();
  if (bleWasConnected && !bleNow && canRailOn) {
    outln("  phone disconnected -- CAN rail down");
    canRailDown();
  }
  bleWasConnected = bleNow;

  if (canRailOn && !txn.active && !anyAssembling() && !monitorOn &&
      (uint32_t)(millis() - canRailUsed) > CAN_RAIL_IDLE_MS) {
    outln("  bus idle -- CAN rail down");
    canRailDown();
  }
#endif

  // Yield only when nothing is in flight.  A transaction has to be serviced
  // hot, but between them the idle task can reach WAITI, which is the
  // difference between 28.4 mA and 22.0 mA at 80 MHz.
  if (!txn.active && !anyAssembling()) {
    ble.flush();                        // push any partial line before napping
    delay(LOOP_IDLE_MS);
  }
}
