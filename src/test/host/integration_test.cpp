/*
   End-to-end test: the real leader and follower sketches, unmodified, running
   against each other on a simulated 500 kbit/s bus.

   This is the test worth having.  The unit tests prove the transport frames
   bytes correctly; this one proves the three sketches actually talk -- that a
   broadcast reaches two ECUs, that their replies come back on separate IDs and
   get reassembled separately, that a segmented VIN survives the round trip,
   and that the acceptance filters let through exactly what they should.

       make -C src/test/host integration
*/

#include <Arduino.h>
#include <mcp_can.h>
#include <SPI.h>
#include <cstdio>
#include <string>

uint32_t    g_millis = 0;
uint32_t    g_micros = 0;
int         g_pinState = HIGH;
std::string g_log;
SerialClass Serial;
Bus         g_defaultBus;
SPIClass    SPI;
MCP_CAN    *g_activeCan = nullptr;

// The INT pin answers for whichever node is currently executing; buttons read
// as released.
int digitalRead(uint8_t pin) {
  if (pin == 2) return (g_activeCan && g_activeCan->hasPending()) ? LOW : HIGH;
  return HIGH;
}

#include <CanObd.h>
#include <Obd2Pids.h>
// Pulled in here rather than left to the sketch, so the assertions below can
// name BusMode::Write without reaching inside `namespace leader` for the type.
#include <BusMode.h>
#include <Sniffer.h>

namespace leader    { 
#include "../../sketches/leader/leader.ino"
}
namespace follower1 {
#include "../../sketches/follower1/follower1.ino"
}
namespace follower2 {
#include "../../sketches/follower2/follower2.ino"
}

static int g_fail = 0, g_pass = 0;

static void ok(bool cond, const char *what) {
  if (cond) { g_pass++; printf("  ok   %s\n", what); }
  else      { g_fail++; printf("  FAIL %s\n", what); }
}

static bool logHas(const char *needle) { return g_log.find(needle) != std::string::npos; }

static void okLog(const char *needle, const char *what) { ok(logHas(needle), what); }

// One millisecond of bus time per round, all three nodes serviced.
static void run(int rounds) {
  for (int i = 0; i < rounds; i++) {
    g_activeCan = &leader::CAN;    leader::loop();
    g_activeCan = &follower1::CAN; follower1::loop();
    g_activeCan = &follower2::CAN; follower2::loop();
    advance_ms(1);
  }
}

static void command(const char *cmd) {
  g_log.clear();
  printf("\n> %s\n", cmd);
  Serial.feed(cmd);
  Serial.feed("\n");
  run(400);                                    // well past P2 and any transfer
}

int main() {
  printf("scanhippo integration: leader + two mock ECUs on one simulated bus\n");

  // Followers first so their receive cursors predate the leader's opening scan.
  g_activeCan = &follower1::CAN; follower1::setup();
  g_activeCan = &follower2::CAN; follower2::setup();
  g_log.clear();
  g_activeCan = &leader::CAN;    leader::setup();
  run(400);

  /*
     The node boots passive, and that is the first thing worth proving --
     everything below it runs in write mode, which is only reachable by asking.
  */
  printf("\nlisten-only is the boot default\n");
  ok(leader::busMode.listenOnly(), "the leader comes up in listen-only");
  ok(leader::CAN.mode == MCP_LISTENONLY,
     "and the controller was actually put there, not merely gated in software");
  okLog("bus mode listen-only", "the banner says so");
  ok(!logHas("[ECU 0 / 0x7E8]"), "and it did not open by scanning the bus");

  const size_t quiet = g_defaultBus.frames.size();
  command("scan");
  ok(g_defaultBus.frames.size() == quiet, "a scan while passive put nothing on the wire");
  okLog("refused", "and said so rather than timing out like a wiring fault");
  ok(leader::busMode.refused() > 0, "the refusal was counted");

  command("mon");
  ok(!leader::monitorOn, "the monitor refuses to start while passive");

  command("mode write");
  ok(leader::busMode.mode() == BusMode::Write, "write mode was taken");
  ok(leader::CAN.mode == MCP_NORMAL, "and the controller followed it into normal mode");

  printf("\nopening scan\n");
  command("scan");
  okLog("[ECU 0 / 0x7E8]", "ECU 0 answered the 0x7DF broadcast");
  okLog("[ECU 1 / 0x7E9]", "ECU 1 answered the same broadcast");
  okLog("PIDs 01-20 supported: 01 04 05 0C 0D 0F 10 11 1F 20", "ECM advertises its full PID set");
  okLog("PIDs 01-20 supported: 01 0C 0D 1F", "TCM advertises its smaller set");

  command("vin");
  okLog("VIN = \"CANBENCHECU000001\"", "segmented VIN reassembled end to end");
  ok(!logHas("[ECU 1"), "TCM stayed silent on a VIN it does not own");

  command("dtc");
  okLog("3 stored fault(s)", "ECM reports three faults");
  okLog("P0133", "P0133 decoded");
  okLog("P0301", "P0301 decoded");
  okLog("P0420", "P0420 decoded");
  okLog("1 stored fault(s)", "TCM reports one fault");
  okLog("P0700", "P0700 decoded");
  ok(logHas("[ECU 0") && logHas("[ECU 1"),
     "a segmented reply and a single-frame reply collected from one broadcast");

  command("name");
  okLog("ECU name = \"ECM-BENCH-NODE-1", "ECM name reassembled (23 bytes, 4 frames)");
  okLog("ECU name = \"TCM-BENCH-NODE-2", "TCM name reassembled, not spliced into the ECM's");

  command("live 0");
  okLog("Engine speed", "live data decoded by name");
  okLog("rpm", "units carried through");
  okLog("Module voltage", "PID 42 walked correctly in a multi-PID reply");

  printf("\nlamp state advances only on an acknowledgement\n");
  ok(leader::lampConfirmed[0] == leader::LampUnknown, "ECU 0 lamp starts unknown, not assumed off");
  ok(leader::lampConfirmed[1] == leader::LampUnknown, "ECU 1 lamp starts unknown");

  command("lamp 1 1");
  okLog("lamp ON (acknowledged)", "service 08 came back acknowledged");
  ok(follower2::lampOn, "the TCM actually drove its LED pin");
  ok(leader::lampConfirmed[1] == leader::LampOn, "leader committed the state on the ack");
  ok(leader::lampPending[1] == leader::LampUnknown, "nothing left in flight afterwards");

  command("lamp 1 0");
  ok(!follower2::lampOn, "lamp cleared again");
  ok(leader::lampConfirmed[1] == leader::LampOff, "and the leader followed it down");

  // The point of the whole change: an ECU that is not there must not be able to
  // move the leader's model of the bus.
  leader::lampConfirmed[3] = leader::LampOff;
  command("lamp 3 1");
  ok(leader::lampConfirmed[3] == leader::LampOff, "unanswered request left the state alone");
  ok(leader::lampPending[3] == leader::LampUnknown, "and the pending change was discarded");
  okLog("NOT changed", "and it reported that rather than failing silently");

  // A button press must toggle from what was confirmed, not from what was asked.
  command("lamp 0 1");
  ok(leader::lampConfirmed[0] == leader::LampOn, "ECU 0 confirmed on");
  g_log.clear();
  leader::toggleLamp(0);
  run(400);
  ok(leader::lampConfirmed[0] == leader::LampOff, "button toggled down from the confirmed state");
  ok(!follower1::lampOn, "and the ECM's pin followed");

  command("lamp");
  okLog("ECU 1  off", "state readout reports the confirmed value");

  command("pids 0");
  okLog("PIDs 21-40 supported: 2F 40", "supported-PID chain continues into block 2");
  okLog("PIDs 41-60 supported: 42 46 5C", "and into block 3");

  command("raw 01 05");
  okLog("Coolant temp", "arbitrary request/response works");

  printf("\nacceptance filters, as configured by the sketches\n");
  ok(leader::CAN.accepts(0x7E8) && leader::CAN.accepts(0x7EF), "leader accepts the whole 0x7E8-0x7EF range");
  ok(!leader::CAN.accepts(0x7DF), "leader rejects its own broadcast address");
  ok(!leader::CAN.accepts(0x123), "leader rejects unrelated bus traffic");
  ok(follower1::CAN.accepts(0x7DF) && follower1::CAN.accepts(0x7E0), "ECM accepts broadcast and its own request ID");
  ok(!follower1::CAN.accepts(0x7E1), "ECM ignores the TCM's request ID");
  ok(!follower1::CAN.accepts(0x7E9), "ECM never sees the TCM's responses");
  ok(follower1::CAN.filtering, "filtering is actually enabled (MCP_STDEXT, not MCP_ANY)");

  /*
     Sniffing: the whole bus, not just the part addressed to us.

     Everything above this point runs behind the OBD acceptance filters, which
     is what makes the node survivable on a car.  The sniffer deliberately
     takes them down, and the assertions here are about that trade -- traffic
     this node was never addressed by arrives, and the bus mode survives the
     filter rewrite that would otherwise have quietly undone it.
  */
  printf("\nsniffing opens the filters, and closes them again\n");
  command("sniff on");
  okLog("!R", "the reset marker goes out before any row");
  ok(leader::sniffer.enabled(), "the sniffer is running");
  ok(leader::CAN.accepts(0x123), "the acceptance filters are open");
  ok(leader::CAN.mode == MCP_NORMAL,
     "and the bus mode survived init_Mask walking the chip through config mode");

  // A node the leader has never spoken to, on an id the OBD filters discard
  // outright -- a body-bus frame, which is the whole reason this feature exists.
  MCP_CAN interloper(&g_defaultBus);
  uint8_t body[8] = { 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00 };

  g_log.clear();
  interloper.sendMsgBuf(0x1A0, 0, 8, body);
  run(60);
  okLog("!1A0 8 00 00 10 00 00 00 00 00", "an unaddressed frame reached the grid");

  g_log.clear();
  for (int i = 0; i < 20; i++) { interloper.sendMsgBuf(0x1A0, 0, 8, body); run(20); }
  ok(!logHas("!1A0"), "and 20 repeats of the same payload cost not one further line");

  body[2] = 0x20;
  g_log.clear();
  interloper.sendMsgBuf(0x1A0, 0, 8, body);
  run(60);
  okLog("!1A0 8 00 00 20 00 00 00 00 00", "a byte that moved is reported");

  command("sniff off");
  ok(!leader::CAN.accepts(0x123), "the filters closed behind it");
  ok(leader::CAN.accepts(0x7E8), "with the OBD response range restored");

  command("clear");
  run(400);
  command("dtc");
  okLog("0 stored fault(s)", "faults cleared on both nodes");

  /*
     Back to passive, and the assertion that matters most: a mode this session
     asked for is gone the moment the node restarts.  A reboot is a fresh
     BusMode, which test_busmode asserts directly -- it cannot be staged here,
     because calling setup() twice in one process does not re-run a global's
     constructor and would prove only that the harness is a harness.
  */
  command("mode listen");
  ok(leader::busMode.listenOnly(), "the console can put it back");
  ok(leader::CAN.mode == MCP_LISTENONLY, "and the controller goes with it");


  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
