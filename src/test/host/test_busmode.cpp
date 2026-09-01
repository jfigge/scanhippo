/*
   Bus mode and the frame sniffer, on the host.

   Two modules that between them decide whether this thing can put a frame on a
   stranger's car, and how much of that car it can describe over a link that
   carries about 2 kB/s.  Neither needs a board:

     - BusMode depends only on mcp_can, and the shim now models the operating
       mode faithfully enough to fail the way the silicon fails -- a transmit
       in listen-only does not reach the bus, and begin() leaves the chip in
       loopback rather than ready.
     - Sniffer depends on nothing but CanFrame and a Print, by design.

   The cases worth having are the ones where the obvious implementation looks
   right and is not: the fallback when the controller refuses a mode, the
   re-assertion after a filter change, and the round-robin that stops one
   chatty ID starving the one the user is actually hunting for.

       make -C src/test/host busmode
*/

#include <Arduino.h>
#include <mcp_can.h>
#include <cstdio>
#include <string>
#include <vector>

uint32_t    g_millis = 0;
uint32_t    g_micros = 0;
int         g_pinState = HIGH;
std::string g_log;
SerialClass Serial;
Bus         g_defaultBus;
MCP_CAN    *g_activeCan = nullptr;

int digitalRead(uint8_t) { return HIGH; }

#include <CanObd.h>
#include <BusMode.h>
#include <Sniffer.h>

static int g_fail = 0, g_pass = 0;

static void ok(bool cond, const char *what) {
  if (cond) { g_pass++; printf("  ok   %s\n", what); }
  else      { g_fail++; printf("  FAIL %s\n", what); }
}

// Collects what the sniffer emits, one line per entry, so a test can assert on
// order as well as on content -- order is the whole point of the round robin.
class LineSink : public Print {
public:
  using Print::write;
  size_t write(uint8_t c) override {
    if (c == '\r') return 1;
    if (c == '\n') { lines.push_back(cur); cur.clear(); return 1; }
    cur += (char)c;
    return 1;
  }
  std::vector<std::string> lines;
  std::string              cur;

  bool has(const char *s) const {
    for (const auto &l : lines) if (l == s) return true;
    return false;
  }
  int countFor(const char *idPrefix) const {
    int n = 0;
    for (const auto &l : lines)
      if (l.rfind(idPrefix, 0) == 0) n++;
    return n;
  }
};

static CanFrame frame(uint32_t id, uint8_t b0, uint8_t b1 = 0) {
  uint8_t d[8] = { b0, b1, 0, 0, 0, 0, 0, 0 };
  return canFrameOf(id, d, 8);
}

// ---------------------------------------------------------------- bus mode

static void testBootsPassive() {
  printf("\nlisten-only is what a BusMode is, not what it was told\n");

  BusMode m;
  ok(m.listenOnly(), "a default-constructed BusMode is listen-only");
  ok(!m.writeEnabled(), "and not write");
  ok(!m.allowTransmit(), "so it refuses a transmit before anything is configured");
  ok(m.refused() == 1, "and counts the refusal");
}

static void testDrivesTheController() {
  printf("\nthe mode reaches the silicon, and comes back from a filter change\n");

  Bus b; MCP_CAN can(&b);
  BusMode m;

  can.begin(MCP_STDEXT, CAN_500KBPS, MCP_8MHZ);
  ok(can.mode == MCP_LOOPBACK, "begin() leaves the controller in loopback, as mcp2515_init does");

  m.apply(can);
  ok(can.mode == MCP_LISTENONLY, "apply() puts it in listen-only");

  // The trap this pairing exists for: init_Mask/init_Filt walk the chip
  // through configuration mode and back to whatever it last held.  Applying
  // the mode before the filters would be silently undone on the real part.
  canObdAcceptAll(can);
  m.apply(can);
  ok(can.mode == MCP_LISTENONLY, "and again after the filters were rewritten");

  ok(m.set(can, BusMode::Write), "write mode is accepted");
  ok(can.mode == MCP_NORMAL, "and the controller is put in normal mode");
  ok(m.allowTransmit(), "transmits are allowed");

  ok(m.set(can, BusMode::ListenOnly), "and it goes back");
  ok(can.mode == MCP_LISTENONLY, "with the controller following");
}

static void testNothingReachesTheBus() {
  printf("\na passive node puts nothing on the wire, gate or no gate\n");

  Bus b; MCP_CAN can(&b);
  BusMode m;
  can.begin(MCP_STDEXT, CAN_500KBPS, MCP_8MHZ);
  m.apply(can);

  uint8_t payload[3] = { 0x02, 0x01, 0x00 };

  // Deliberately bypassing allowTransmit(): the software gate is a courtesy,
  // and this asserts the property that holds when somebody forgets it.
  ok(!isotpSendRaw(can, OBD_ID_FUNCTIONAL, payload, 3),
     "a transmit issued anyway is refused by the controller");
  ok(b.frames.empty(), "and not one frame reached the bus");

  m.set(can, BusMode::Write);
  ok(isotpSendRaw(can, OBD_ID_FUNCTIONAL, payload, 3), "in write mode the same call goes out");
  ok(b.frames.size() == 1, "and lands on the bus");
}

static void testFailsSafe() {
  printf("\na controller that refuses the mode never leaves us believing we can write\n");

  Bus b; MCP_CAN can(&b);
  BusMode m;
  can.begin(MCP_STDEXT, CAN_500KBPS, MCP_8MHZ);
  m.apply(can);
  ok(m.set(can, BusMode::Write), "write mode taken while the controller is healthy");

  can.modeFails = true;
  ok(!m.set(can, BusMode::Write), "a refused change reports failure");
  ok(m.listenOnly(), "and the state falls back to listen-only rather than staying write");
  ok(!m.allowTransmit(), "so the software gate closes too, even with the chip in an unknown mode");
}

static void testFlowControlIsATransmission() {
  printf("\na passive receiver does not answer a first frame\n");

  Bus b; MCP_CAN can(&b);
  IsoTpRx<128> rx;
  rx.begin(OBD_RSP_ID(0), OBD_REQ_ID(0));

  // A single frame needs no answer, so it still reassembles.
  uint8_t sf[8] = { 0x03, 0x41, 0x0C, 0x1A, 0, 0, 0, 0 };
  rx.silent = true;
  rx.feed(can, OBD_RSP_ID(0), sf, 8);
  ok(rx.ready() && rx.length() == 3, "a single frame still reassembles while silent");
  rx.consume();

  // A first frame does, and the answer is a transmission.
  uint8_t ff[8] = { 0x10, 0x14, 0x49, 0x02, 0x01, 0x31, 0x46, 0x54 };
  ok(rx.feed(can, OBD_RSP_ID(0), ff, 8), "the first frame is still claimed by the channel");
  ok(b.frames.empty(), "but no flow control was sent");
  ok(rx.status() == IsoTpRx<128>::Idle, "and the transfer was abandoned rather than left hanging");

  rx.silent = false;
  rx.feed(can, OBD_RSP_ID(0), ff, 8);
  ok(b.frames.size() == 1, "with the flag clear the same frame produces flow control");
}

// ---------------------------------------------------------------- sniffer

static void testEmitsOnChange() {
  printf("\nthe sniffer reports a change, not a frame\n");

  Sniffer<8> s;
  LineSink   out;
  s.enable(true);

  s.feed(frame(0x1A0, 0x11));
  s.poll(out);
  ok(out.has("!1A0 8 11 00 00 00 00 00 00 00"), "a new id is reported");

  // Same payload, a hundred times over: a 10 ms heartbeat frame costs one line.
  for (int i = 0; i < 100; i++) { s.feed(frame(0x1A0, 0x11)); advance_ms(10); s.poll(out); }
  ok(out.lines.size() == 1, "a hundred identical frames add nothing");
  ok(s.frames() == 101, "though every one of them was counted");

  s.feed(frame(0x1A0, 0x12));
  s.poll(out);
  ok(out.lines.size() == 2, "a changed byte is reported");
  ok(out.lines[1] == "!1A0 8 12 00 00 00 00 00 00 00", "with the new payload");
}

static void testDlcIsCarried() {
  printf("\nthe payload is what the frame carried, not eight bytes of it\n");

  Sniffer<8> s;
  LineSink   out;
  s.enable(true);

  uint8_t d[8] = { 0xDE, 0xAD, 0xBE, 0, 0, 0, 0, 0 };
  s.feed(canFrameOf(0x7E8, d, 3));
  s.poll(out);
  ok(out.has("!7E8 3 DE AD BE"), "a DLC 3 frame reports three bytes");

  advance_ms(500);
  s.feed(canFrameOf(0x7E8, d, 8));
  s.poll(out);
  ok(out.has("!7E8 8 DE AD BE 00 00 00 00 00"), "and a change of DLC alone is a change");
}

static void testRateLimits() {
  printf("\nboth rate limits hold\n");

  Sniffer<8> s;
  LineSink   out;
  s.enable(true);

  s.feed(frame(0x200, 1));
  s.poll(out);
  ok(out.lines.size() == 1, "the first line goes out immediately");

  // Same id changing hard: the per-id gap is what holds it back.
  for (int i = 0; i < 20; i++) {
    s.feed(frame(0x200, (uint8_t)(2 + i)));
    advance_ms(SNIFF_LINE_GAP_MS + 1);
    s.poll(out);
  }
  ok(out.lines.size() == 3,
     "one fast id yields ~5 lines/s, not one per change");

  /*
     And the changes that did not fit the budget were *dropped*, not queued.

     A queue would be the obvious way to hold back the rate, and it would be
     wrong twice over: it grows without bound on a bus that never stops
     changing, and what eventually came out would be a recording of the past
     rather than the state of the car.  Each line carrying the payload current
     at the moment it went out is what makes a gap in the emitted values the
     correct behaviour rather than lost data.
  */
  bool ascending = true, skipped = false;
  int  prev      = -1;
  for (const auto &l : out.lines) {
    const int v = (int)strtol(l.substr(7, 2).c_str(), nullptr, 16);
    if (prev >= 0) {
      if (v <= prev)     ascending = false;
      if (v > prev + 1)  skipped   = true;
    }
    prev = v;
  }
  ok(ascending, "every line carries a later payload than the one before it");
  ok(skipped, "and the changes in between were dropped rather than queued for replay");
}

static void testRoundRobinDoesNotStarve() {
  printf("\nthe rare id is not starved by the chatty one\n");

  Sniffer<8> s;
  LineSink   out;
  s.enable(true);

  // 0x100 arrives first and never stops moving; 0x300 is the brake pedal --
  // it changes once, a long way down the table.  A scan restarting at index 0
  // every pass would spend every line on 0x100 and never reach it.
  uint8_t v = 0;
  for (int i = 0; i < 400; i++) {
    s.feed(frame(0x100, v++));
    if (i == 100) s.feed(frame(0x300, 0x77));
    if (i == 200) s.feed(frame(0x300, 0x88));
    advance_ms(5);
    s.poll(out);
  }

  ok(out.countFor("!300") >= 2, "the slow id got its turn");
  ok(out.countFor("!100") > 0, "and the fast one was still reported");
  ok(out.has("!300 8 88 00 00 00 00 00 00 00"), "including its second change");
}

static void testTableFull() {
  printf("\na table that fills up says so rather than losing rows quietly\n");

  Sniffer<4> s;
  LineSink   out;
  s.enable(true);

  for (uint32_t id = 0x100; id < 0x108; id++) s.feed(frame(id, 1));
  ok(s.ids() == 4, "the table holds what it holds");
  ok(s.missed() == 4, "and the ids that did not fit are counted");

  s.report(out);
  ok(out.has("  ids           4 of 4  (TABLE FULL)"), "the report says so");
}

static void testSessionsStartEmpty() {
  printf("\na session starts empty, in both directions\n");

  Sniffer<8> s;
  LineSink   out;

  s.enable(true);
  s.feed(frame(0x1A0, 0x11));
  s.poll(out);
  ok(s.ids() == 1, "an id was filed");

  s.enable(false);
  ok(s.ids() == 0, "stopping clears the table");
  s.feed(frame(0x1A0, 0x22));
  ok(s.frames() == 0, "and nothing is recorded while off");

  s.enable(true);
  s.feed(frame(0x1A0, 0x11));
  advance_ms(500);
  s.poll(out);
  ok(out.lines.size() == 2,
     "the same payload is reported again in the new session, not skipped as unchanged");
}

int main() {
  printf("scanhippo bus mode and sniffer\n");

  testBootsPassive();
  testDrivesTheController();
  testNothingReachesTheBus();
  testFailsSafe();
  testFlowControlIsATransmission();

  testEmitsOnChange();
  testDlcIsCarried();
  testRateLimits();
  testRoundRobinDoesNotStarve();
  testTableFull();
  testSessionsStartEmpty();

  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
