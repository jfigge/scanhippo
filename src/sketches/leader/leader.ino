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

   Serial console, 115200 -- type `help`.

   Wiring
     MCP2515  VCC -> 5V,  GND -> GND
              CS  -> D10, SI -> D11, SO -> D12, SCK -> D13, INT -> D2
     Buttons  D3 -> button -> GND,  D4 -> button -> GND  (internal pull-ups)

   Note on levels: the ESP32-S3 pins are not 5V tolerant.  If the MCP2515
   module is running from 5V, its SO output needs a divider or a level
   shifter into D12; powering the module from 3V3 also works on most of the
   common boards, at the cost of transceiver margin.
*/

#include <SPI.h>
#include <mcp_can.h>
#include <CanObd.h>
#include <Obd2Pids.h>

// ---------------------------------------------------------------- config

const uint8_t CAN_CS_PIN    = 10;
const uint8_t CAN_INT_PIN   = 2;
const uint8_t BTN_ECU0_PIN  = 3;
const uint8_t BTN_ECU1_PIN  = 4;

#define MCP_CRYSTAL MCP_8MHZ

const unsigned long DEBOUNCE_MS = 30;
const uint32_t      MONITOR_MS  = 500;      // between polls in monitor mode

// PIDs monitor mode sweeps.  Six is the J1979 ceiling for one request, and
// asking for them together costs one transaction instead of five.
const uint8_t MONITOR_PIDS[] = { 0x0C, 0x0D, 0x05, 0x11, 0x42 };
const uint8_t MONITOR_PID_COUNT = sizeof(MONITOR_PIDS) / sizeof(MONITOR_PIDS[0]);

// ---------------------------------------------------------------- state

MCP_CAN      CAN(CAN_CS_PIN);
IsoTpRx<128> ch[OBD_ECU_COUNT];

// Everything user-facing goes through this.  Point it at a BLE stream later
// and the whole console moves to the phone unchanged.
Print *io = &Serial;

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

struct Button {
  uint8_t       pin;
  uint8_t       lastRead;
  uint8_t       stable;
  unsigned long tChange;
};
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
enum LampState : uint8_t { LampUnknown = 0, LampOff, LampOn };

LampState lampConfirmed[OBD_ECU_COUNT];   // what the ECU has told us it is
LampState lampPending[OBD_ECU_COUNT];     // in flight; LampUnknown = nothing

static const char *lampName(LampState s) {
  return (s == LampOn) ? "on" : (s == LampOff) ? "off" : "unknown";
}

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

static bool sendRequest(bool functional, uint8_t ecu, const uint8_t *payload,
                        uint8_t len, bool quiet = false) {
  if (txn.active) { if (!quiet) outln("busy: a request is already outstanding"); return false; }
  if (len == 0 || len > 7) return false;      // an OBD request is always one frame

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

  if (!strcmp(cmd, "help")) { cmdHelp(); return; }
  if (!strcmp(cmd, "scan")) { cmdScan(); return; }

  if (!strcmp(cmd, "mon")) {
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

static void pollConsole() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      line[lineLen] = '\0';
      handleLine(line);
      lineLen = 0;
    } else if (lineLen < sizeof(line) - 1) {
      line[lineLen++] = c;
    }
  }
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

void setup() {
  Serial.begin(115200);
  delay(300);

  pinMode(BTN_ECU0_PIN, INPUT_PULLUP);
  pinMode(BTN_ECU1_PIN, INPUT_PULLUP);
  pinMode(CAN_INT_PIN, INPUT);

  while (CAN.begin(MCP_STDEXT, CAN_500KBPS, MCP_CRYSTAL) != CAN_OK) {
    outln("MCP2515 init failed -- check SPI wiring and crystal setting");
    delay(1000);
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
  canObdSetFilters(CAN, 0x7F8, OBD_ID_RSP_BASE, OBD_ID_RSP_BASE);
  CAN.setMode(MCP_NORMAL);

  // One reassembly channel per ECU.  Flow control goes to that ECU's own
  // physical request address, not to 0x7DF -- a broadcast FC would be taken
  // by every node on the bus.
  for (uint8_t i = 0; i < OBD_ECU_COUNT; i++) {
    ch[i].begin(OBD_RSP_ID(i), OBD_REQ_ID(i));
  }

  outln();
  outln("OBD-II tester ready -- 500 kbit/s, 11-bit addressing");
  cmdHelp();
  outln();
  cmdScan();
}

// ---------------------------------------------------------------- loop

void loop() {
  // Drain the controller first: at 500 kbit/s frames arrive faster than a
  // print statement completes, and the MCP2515 only buffers two.
  while (digitalRead(CAN_INT_PIN) == LOW) {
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
}
