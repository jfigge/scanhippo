/*
   follower2.ino -- bench ECU #1, "transmission control module"

   Deliberately not a copy of follower1 with one constant changed.  A second
   identical ECU proves nothing; a second *different* ECU proves the things
   that actually break a scan tool:

     - it supports a smaller PID set, so a functional request for 0x7DF that
       both nodes hear produces two different answers
     - its fault list is one DTC, four bytes, a single frame -- next to the
       ECM's segmented eight, so the leader has to handle both shapes from
       one broadcast
     - it does not answer mode 09 PID 02 at all.  Only one module owns the
       VIN, so a tester that waits for every ECU to reply to a broadcast
       waits forever.  That silence is the point.

   Wiring is identical to follower1; only MY_ECU differs.

     MCP2515  VCC -> 5V,  GND -> GND
              CS  -> D10, SI -> D11, SO -> D12, SCK -> D13, INT -> D2
     LED      D3 -> 220R -> LED anode, LED cathode -> GND
*/

#include <SPI.h>
#include <mcp_can.h>
#include <CanObd.h>

// ---------------------------------------------------------------- config

const uint8_t CAN_CS_PIN  = 10;
const uint8_t CAN_INT_PIN = 2;
const uint8_t LED_PIN     = 3;

// ECU index: 1 -> requests on 0x7E1, responses on 0x7E9.
const uint8_t MY_ECU = 1;

#define MCP_CRYSTAL MCP_8MHZ

// ---------------------------------------------------------------- identity

static const char ECU_NAME[] = "TCM-BENCH-NODE-2    ";     // exactly 20

const uint32_t PIDS_01_20 = 0x80180002UL;   // 01 0C 0D 1F, chain ends here
const uint32_t INFO_00_20 = 0x00400000UL;   // mode 09: 0A only -- no VIN

const uint16_t DTCS[] = { 0x0700 };                        // P0700
uint8_t dtcCount = sizeof(DTCS) / sizeof(DTCS[0]);
bool    milOn    = false;                   // fault stored, lamp not commanded

// ---------------------------------------------------------------- state

MCP_CAN     CAN(CAN_CS_PIN);
IsoTpTx<64> tp;
bool        lampOn = false;

// ---------------------------------------------------------------- debug out
//
// Each bench node has its own USB serial, and this is what makes a transaction
// readable from the ECU's side rather than only from the tester's: what came
// in, what went back, and -- the case that is otherwise completely invisible
// -- where this node deliberately said nothing.
//
// The tag is never "[ECU n". That spelling belongs to the leader, and
// integration_test.cpp asserts on its ABSENCE to prove the TCM stayed quiet on
// a VIN it does not own. A follower borrowing it would turn that check green
// by accident, which is worse than no check at all.
//
// Only requests and replies are traced, never flow control. FC frames are
// transport bookkeeping rather than anything this node decided, and tracing
// them would put a serial write between a Flow Control arriving and the next
// consecutive frame leaving -- ~8 ms at 115200 for a line this long, spent in
// the one window where the transport is being paced.
static const char DBG_TAG[] = "[TCM] ";

// Compiled in whichever way this is set, so the tracing cannot rot while
// switched off; the branch folds away when it is false.
static const bool DEBUG_FRAMES = true;

static void dbgHex2(uint8_t v) {
  // "0" and not '0': a char literal is an int, it would bind to print(int),
  // and the pad would come out as "48".
  if (v < 0x10) Serial.print("0");
  Serial.print((unsigned long)v, HEX);
}

static void dbgBytes(const char *what, uint32_t id, const uint8_t *d, uint16_t n) {
  if (!DEBUG_FRAMES) return;
  Serial.print(DBG_TAG);
  Serial.print(what);
  Serial.print(" 0x");
  Serial.print((unsigned long)id, HEX);
  Serial.print(" [");
  Serial.print((unsigned long)n);
  Serial.print("]");
  for (uint16_t i = 0; i < n; i++) { Serial.print(" "); dbgHex2(d[i]); }
  Serial.println();
}

// The silent paths. A tester cannot tell "not supported" from "wire fell off",
// and neither can anyone reading a bus trace -- so the node that made the
// decision is the only place the reason can be recorded.
static void dbgSilent(const char *why) {
  if (!DEBUG_FRAMES) return;
  Serial.print(DBG_TAG);
  Serial.print("-- silent: ");
  Serial.println(why);
}

// ---------------------------------------------------------- simulated data

static uint16_t triangle(uint32_t t, uint32_t period, uint16_t lo, uint16_t hi) {
  uint32_t half = period / 2;
  uint32_t p    = t % period;
  uint32_t up   = (p < half) ? p : (period - p);
  return (uint16_t)(lo + ((uint32_t)(hi - lo) * up) / half);
}

// Offset from the ECM's 8-second sweep on purpose: when the leader polls both
// nodes for PID 0C it should read two different numbers, which is how you can
// see at a glance that the responses are not being cross-attributed.
static uint16_t simRpm() { return triangle(millis() + 3000, 8000, 700, 2600); }

// ---------------------------------------------------------------- responses

static uint8_t appendPid(uint8_t pid, uint8_t *o) {
  o[0] = pid;
  switch (pid) {
    case 0x00: { uint32_t m = PIDS_01_20; o[1]=(uint8_t)(m>>24); o[2]=(uint8_t)(m>>16); o[3]=(uint8_t)(m>>8); o[4]=(uint8_t)m; return 5; }
    case 0x01: o[1] = (uint8_t)((milOn ? 0x80 : 0x00) | dtcCount);
               o[2] = 0x07; o[3] = 0x00; o[4] = 0x00; return 5;
    case 0x0C: { uint16_t q = simRpm() * 4; o[1] = (uint8_t)(q >> 8); o[2] = (uint8_t)(q & 0xFF); return 3; }
    case 0x0D: { uint16_t v = simRpm() / 30; o[1] = v > 160 ? 160 : (uint8_t)v; return 2; }
    case 0x1F: { uint16_t s = (uint16_t)(millis() / 1000UL);
                 o[1] = (uint8_t)(s >> 8); o[2] = (uint8_t)(s & 0xFF); return 3; }
    default:   return 0;
  }
}

static void sendNegative(uint8_t svc, uint8_t nrc) {
  uint8_t r[3] = { OBD_NEGATIVE_RESPONSE, svc, nrc };
  dbgBytes("tx", OBD_RSP_ID(MY_ECU), r, 3);
  tp.send(CAN, r, 3);
}

static void handleRequest(const uint8_t *d, uint8_t n, bool functional) {
  if (n < 1) return;
  uint8_t svc = d[0];

  if (tp.busy()) {
    if (!functional) sendNegative(svc, OBD_NRC_BUSY_REPEAT_REQUEST);
    else             dbgSilent("busy with another transaction");
    return;
  }

  uint8_t  out[48];
  uint16_t len = 0;

  switch (svc) {
    case OBD_SVC_CURRENT_DATA: {
      if (n < 2) return;
      out[len++] = OBD_POSITIVE(svc);
      uint8_t answered = 0;
      for (uint8_t i = 1; i < n && i <= 6; i++) {
        uint8_t w = appendPid(d[i], out + len);
        if (w) { len += w; answered++; }
      }
      if (!answered) {
        if (functional) { dbgSilent("no requested PID is supported here"); return; }
        sendNegative(svc, OBD_NRC_REQUEST_OUT_OF_RANGE);
        return;
      }
      break;
    }

    case OBD_SVC_STORED_DTC: {
      out[len++] = OBD_POSITIVE(svc);
      out[len++] = dtcCount;
      for (uint8_t i = 0; i < dtcCount; i++) {
        out[len++] = (uint8_t)(DTCS[i] >> 8);
        out[len++] = (uint8_t)(DTCS[i] & 0xFF);
      }
      break;                                   // 4 bytes -> single frame
    }

    case OBD_SVC_CLEAR_DTC:
      dtcCount = 0;
      out[len++] = OBD_POSITIVE(svc);
      break;

    case OBD_SVC_CONTROL: {
      if (n < 3 || d[1] != OBD_TID_INDICATOR_LAMP) {
        if (functional) { dbgSilent("control subfunction not supported"); return; }
        sendNegative(svc, OBD_NRC_SUBFUNCTION_NOT_SUPPORTED);
        return;
      }
      lampOn = (d[2] != 0);
      digitalWrite(LED_PIN, lampOn ? HIGH : LOW);
      out[len++] = OBD_POSITIVE(svc);
      out[len++] = OBD_TID_INDICATOR_LAMP;
      out[len++] = lampOn ? 1 : 0;
      break;
    }

    case OBD_SVC_VEHICLE_INFO: {
      if (n < 2) return;
      if (d[1] == OBD_INFO_SUPPORTED_PIDS) {
        out[len++] = OBD_POSITIVE(svc); out[len++] = d[1];
        out[len++] = (uint8_t)(INFO_00_20 >> 24); out[len++] = (uint8_t)(INFO_00_20 >> 16);
        out[len++] = (uint8_t)(INFO_00_20 >> 8);  out[len++] = (uint8_t)INFO_00_20;
      } else if (d[1] == OBD_INFO_ECU_NAME) {
        out[len++] = OBD_POSITIVE(svc); out[len++] = d[1]; out[len++] = 0x01;
        memcpy(out + len, ECU_NAME, 20); len += 20;
      } else {
        // Includes PID 02: the TCM does not own the VIN and says nothing.
        if (functional) { dbgSilent("mode 09 info PID not held here (the VIN is the ECM's)"); return; }
        sendNegative(svc, OBD_NRC_REQUEST_OUT_OF_RANGE);
        return;
      }
      break;
    }

    default:
      if (functional) { dbgSilent("service not supported"); return; }
      sendNegative(svc, OBD_NRC_SERVICE_NOT_SUPPORTED);
      return;
  }

  dbgBytes("tx", OBD_RSP_ID(MY_ECU), out, len);
  tp.send(CAN, out, len);
}

// ---------------------------------------------------------------- setup

void setup() {
  Serial.begin(115200);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  pinMode(CAN_INT_PIN, INPUT);

  while (CAN.begin(MCP_STDEXT, CAN_500KBPS, MCP_CRYSTAL) != CAN_OK) {
    Serial.println(F("MCP2515 init failed -- check SPI wiring and crystal setting"));
    delay(1000);
  }

  canObdSetFilters(CAN, 0x7FF, OBD_ID_FUNCTIONAL, OBD_REQ_ID(MY_ECU));
  CAN.setMode(MCP_NORMAL);

  tp.begin(OBD_RSP_ID(MY_ECU), OBD_REQ_ID(MY_ECU));

  Serial.print(F("TCM ready: requests 0x7DF/0x"));
  Serial.print(OBD_REQ_ID(MY_ECU), HEX);
  Serial.print(F(", responses 0x"));
  Serial.println(OBD_RSP_ID(MY_ECU), HEX);
}

// ---------------------------------------------------------------- loop

void loop() {
  if (digitalRead(CAN_INT_PIN) == LOW) {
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

    if (CAN.readMsgBuf(&rxId, &len, buf) == CAN_OK) {
      rxId &= 0x1FFFFFFF;

      if (len >= 1 && (rxId == OBD_ID_FUNCTIONAL || rxId == OBD_REQ_ID(MY_ECU))) {
        uint8_t pci = buf[0] & ISOTP_PCI_MASK;

        if (pci == ISOTP_PCI_FC) {
          tp.onFrame(rxId, buf, len);
        } else if (pci == ISOTP_PCI_SF) {
          uint8_t n = buf[0] & 0x0F;
          if (n >= 1 && n <= 7 && n < len) {
            dbgBytes("rx", rxId, buf + 1, n);
            handleRequest(buf + 1, n, rxId == OBD_ID_FUNCTIONAL);
          }
        }
      }
    }
  }

  tp.poll(CAN);
}
