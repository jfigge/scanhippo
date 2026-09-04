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
#include <driver/twai.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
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

/*
   The leader is no longer an MCP_CAN.  It drives the ESP32's own TWAI
   peripheral, which is a singleton because the silicon is -- one controller
   per chip, no handle to pass around.  Both followers are still SPI parts, and
   all three share one simulated wire: that is what shim/bus.h exists for, and
   getting it wrong would leave every node alone on its own bus with each
   "the reply came back" check failing for a reason that looks like a
   transport bug.
*/
TwaiMock  g_twai;
GpioMock  g_gpio;
SleepMock g_sleep;

/*
   The followers' INT pin answers for whichever node is currently executing.
   The leader has no INT pin any more -- TWAI reports an empty queue directly
   -- so pin 2 is now purely a follower concern.

   The accessory line (D8) is held LOW -- live -- for the body of this suite.
   That is not a convenience: the sense circuit inverts, so LOW is "the car has
   power", and a leader that parks cannot answer anything.  Left HIGH, the node
   correctly puts itself to sleep one second in and every transport assertion
   below fails as a timeout, which is a real behaviour and a terrible way to
   discover it.  The parking cases drive it deliberately, at the end.
*/
int g_accPin = LOW;

int digitalRead(uint8_t pin) {
  if (pin == 2) return (g_activeCan && g_activeCan->hasPending()) ? LOW : HIGH;
  if (pin == 8) return g_accPin;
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
    g_activeCan = nullptr;         leader::loop();
    g_activeCan = &follower1::CAN; follower1::loop();
    g_activeCan = &follower2::CAN; follower2::loop();
    advance_ms(1);
  }
}

/*
   Run until the simulated clock has advanced by `ms`, rather than for a count
   of rounds.

   run() advances 1 ms per round, but the sketches also call delay() -- which
   on the host advances the same clock -- so a round is worth more than a
   millisecond and the multiplier depends on which branch each loop took.  Fine
   for "long enough for a transaction"; useless for anything asserting a
   timeout, where being off by 3x is the difference between proving a debounce
   works and proving it does not exist.
*/
static void runFor(uint32_t ms) {
  const uint32_t t0 = g_millis;
  while ((uint32_t)(g_millis - t0) < ms) {
    g_activeCan = nullptr;         leader::loop();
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
  g_activeCan = nullptr;         leader::setup();
  run(400);

  /*
     The node boots passive, and that is the first thing worth proving --
     everything below it runs in write mode, which is only reachable by asking.
  */
  printf("\nlisten-only is the boot default\n");
  ok(leader::busMode.listenOnly(), "the leader comes up in listen-only");
  ok(leader::CAN.mode() == TWAI_MODE_LISTEN_ONLY,
     "and the controller was actually put there, not merely gated in software");
  ok(g_twai.g.mode == TWAI_MODE_LISTEN_ONLY,
     "the driver was installed in listen-only, which is where the silicon enforces it");
  ok(leader::CAN.isSilent(),
     "and the transceiver's own silent pin agrees -- two independent locks");
  okLog("bus mode listen-only", "the banner says so");

  /*
     A guard against a whole class of rot rather than one string.

     The leader shipped for a while telling anyone who typed `mode` that "the
     MCP2515 is in listen-only mode" -- on a board that has not had an MCP2515
     since the front end was replaced.  Comments comparing the two controllers
     are worth keeping; console output naming hardware this node does not have
     is a lie told to whoever is trying to debug it, and it survived because
     nothing was watching the strings.
  */
  ok(!logHas("MCP2515") && !logHas("mcp2515"),
     "and nothing the leader prints names a controller it does not have");
  okLog("TWAI listen-only", "it names the controller it does have");
  okLog("TJA1051", "and the transceiver whose silent pin is the second lock");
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
  ok(leader::CAN.mode() == TWAI_MODE_NORMAL, "and the controller followed it into normal mode");
  ok(!leader::CAN.isSilent(), "and the transceiver came out of silent mode with it");

  printf("\nopening scan\n");
  command("scan");
  okLog("[ECU 0 / 0x7E8]", "ECU 0 answered the 0x7DF broadcast");
  okLog("[ECU 1 / 0x7E9]", "ECU 1 answered the same broadcast");
  okLog("PIDs 01-20 supported: 01 04 05 0C 0D 0F 10 11 1F 20", "ECM advertises its full PID set");
  okLog("PIDs 01-20 supported: 01 0C 0D 1F", "TCM advertises its smaller set");

  command("vin");
  okLog("VIN = \"4S4BSBNC7G3283471\"", "segmented VIN reassembled end to end");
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

  /*
     Service 08 test id 0x02: the leader's switch for the vehicle simulator
     that now lives inside follower1.

     Two properties worth holding down.  The ECM must actually start and stop
     generating -- checked on its own flag, not on the acknowledgement, because
     a node that echoed the request without acting would otherwise pass.  And
     the TCM, which carries no generator, must refuse rather than accept: a
     bench where every node quietly accepted every subfunction would teach you
     nothing about the one that does.
  */
  printf("\nthe simulated traffic generator, over service 08\n");
  ok(!follower1::simOn, "the ECM boots with its traffic generator stopped");

  command("sim 0 1");
  okLog("simulated traffic ON (acknowledged)", "service 08 test id 02 came back acknowledged");
  ok(follower1::simOn, "and the ECM actually started generating");
  ok(!follower2::lampOn && !follower1::lampOn,
     "while the lamp sharing that service stayed where it was");

  command("sim 0 0");
  okLog("simulated traffic off (acknowledged)", "and it can be stopped again");
  ok(!follower1::simOn, "the ECM stopped generating");

  // The TCM has no generator, so it must say so rather than accept.
  command("sim 1 1");
  okLog("sub-function not supported", "a node without a generator refuses the subfunction");

  command("sim 9 1");
  okLog("ecu must be 0-7", "and an out-of-range ECU is caught before anything is transmitted");

  command("pids 0");
  okLog("PIDs 21-40 supported: 2F 40", "supported-PID chain continues into block 2");
  okLog("PIDs 41-60 supported: 42 46 5C", "and into block 3");

  command("raw 01 05");
  okLog("Coolant temp", "arbitrary request/response works");

  printf("\nacceptance filters, as configured by the sketches\n");
  ok(leader::CAN.acceptsId(0x7E8) && leader::CAN.acceptsId(0x7EF), "leader accepts the whole 0x7E8-0x7EF range");
  ok(!leader::CAN.acceptsId(0x7DF), "leader rejects its own broadcast address");
  ok(!leader::CAN.acceptsId(0x123), "leader rejects unrelated bus traffic");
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
     filter change that would otherwise have quietly undone it.

     That last one used to guard an MCP2515 ordering trap: init_Mask walked the
     chip through configuration mode and back, so a mode set before the filter
     write was silently lost.  On TWAI the trap cannot exist -- mode and filter
     are both fixed at twai_driver_install() and a filter change is a reinstall
     carrying both -- but the assertion is kept, because "opening the filters
     left the node passive" is a real failure whatever the mechanism, and this
     is the test that would catch it coming back.
  */
  printf("\nsniffing opens the filters, and closes them again\n");
  command("sniff on");
  okLog("!R", "the reset marker goes out before any row");
  ok(leader::sniffer.enabled(), "the sniffer is running");
  ok(leader::CAN.acceptsId(0x123), "the acceptance filters are open");
  ok(leader::CAN.mode() == TWAI_MODE_NORMAL,
     "and the bus mode survived the reinstall that opening the filters requires");
  ok(g_twai.g.mode == TWAI_MODE_NORMAL,
     "the reinstalled driver carried the mode with it, rather than defaulting passive");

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
  ok(!leader::CAN.acceptsId(0x123), "the filters closed behind it");
  ok(leader::CAN.acceptsId(0x7E8), "with the OBD response range restored");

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
  ok(!logHas("MCP2515"), "and says so without naming the wrong controller");
  ok(leader::CAN.mode() == TWAI_MODE_LISTEN_ONLY, "and the controller goes with it");

  /*
     Parked and live.

     The accessory line is the only input, and everything here is about the
     three ways parking can be wrong: too eager (parking during a transaction,
     stranding a transfer), too slow to notice, or parking without going
     passive first.  That last one is the one with teeth -- a sleeping node
     that still ACKs is still a bus participant, and the whole point of
     forcing listen-only on the way in is that nobody has to remember to.

     The power saving itself is not asserted, here or anywhere: whether a
     bonded phone can still reach a parked node depends on the BLE controller
     surviving light sleep, which this core's sdkconfig says it will not and
     which only a bench can settle.  See ENABLE_LIGHT_SLEEP in the sketch.
  */
  /*
     The two commands that replaced `rail`.  Not deep checks -- what they mostly
     buy is that the bring-up output exists and is not a format-string crash in
     a path nobody runs until they are standing at a bench with a board that is
     not working.  The GPIO line is the one that earns its place: it is the
     answer to the pin-remap trap, and it has to be readable.
  */
  printf("\nthe console can report the controller\n");
  command("can");
  okLog("D9 RX -> GPIO 18", "`can` reports the resolved RX pad, not the Arduino pin number");
  okLog("D10 TX -> GPIO 21", "and the resolved TX pad");
  okLog("sample point 80%", "with the bit timing it was configured for");
  okLog("0x7E8-0x7EF only", "and which ids the filter is passing");

  command("park");
  okLog("accessory", "`park` reports the accessory line");
  okLog("the TJA1051 has no standby", "and is honest that the transceiver stays powered");

  printf("\nparked and live follow the accessory line\n");

  g_accPin = LOW;                     // live
  runFor(1200);
  ok(!leader::parked, "a node with the accessory line live stays awake");
  ok(leader::bleAccess.lastAccessory() == 1,
     "and tells the app the accessories are on");

  command("mode write");
  ok(leader::busMode.writeEnabled(), "and can be put into write mode");

  // Off, but not yet for long enough.  The debounce exists because cranking
  // drops this line for a few hundred milliseconds.
  g_accPin = HIGH;
  runFor(500);                        // half the debounce, and no more
  ok(!leader::parked, "a brief dropout does not park the node -- cranking must not");
  /*
     The same dropout, seen from the phone.  This is the assertion the accessory
     byte exists for: reporting the raw pin instead of the debounced value would
     pass every parking check above and still blink the app's indicator off on
     every engine start.
  */
  ok(leader::bleAccess.lastAccessory() == 1,
     "and does not blink the app's accessory indicator off either");

  runFor(900);                        // now well past ACC_DEBOUNCE_MS
  ok(leader::parked, "a sustained loss of the accessory line parks it");
  ok(leader::bleAccess.lastAccessory() == 0,
     "and a sustained loss does reach the app");
  ok(leader::busMode.listenOnly(),
     "and parking forces the bus passive rather than trusting it to be");
  ok(leader::CAN.mode() == TWAI_MODE_LISTEN_ONLY,
     "the controller itself, not just the software mirror");
  ok(leader::CAN.isSilent(),
     "and the transceiver's silent pin with it -- a parked node ACKs nothing");

  const size_t parkedQuiet = g_defaultBus.frames.size();
  runFor(400);
  ok(g_defaultBus.frames.size() == parkedQuiet, "a parked node puts nothing on the wire");

  g_accPin = LOW;
  runFor(200);
  ok(!leader::parked, "and the line coming back wakes it");
  /*
     Waking and reporting are not the same instant, and that is deliberate.

     Presence wakes the node immediately -- it has work to do and no reason to
     wait.  The byte the app renders waits out the full debounce, because the
     indicator is the thing that must not flicker.  Asserting the lag pins both
     halves; asserting only the settled value would pass just as well against a
     sketch that reported the raw pin.
  */
  ok(leader::bleAccess.lastAccessory() == 0,
     "though the app is not told yet -- the indicator waits out the debounce");

  runFor(900);
  ok(leader::bleAccess.lastAccessory() == 1, "and hears it once the line has held");
  ok(leader::busMode.listenOnly(),
     "waking does not restore write mode -- that is asked for, never resumed");

  /*
     The regression that prompted all of the above.

     Parking and waking used to share one condition, and that condition
     included "is a transaction in flight".  So every request woke the node and
     every completed request parked it again -- and parking forces listen-only.
     `mode write` therefore survived exactly one request before silently
     reverting, taking the transceiver's S pin back high with it.  On a bench
     with the accessory line unwired -- which reads "off" through its pull-up --
     that is a leader that appears to ignore `mode write` and transmits nothing.

     Work must not wake a parked node, and a finished request must not park one.
  */
  printf("\nwork does not wake a parked node, and finishing does not re-park it\n");

  g_accPin = HIGH;
  runFor(1500);
  ok(leader::parked, "parked with the accessory line off");

  command("mode write");
  ok(leader::busMode.writeEnabled(), "write mode is honoured even while parked -- it was asked for");
  ok(!leader::CAN.isSilent(), "and the transceiver came out of silent mode");

  const size_t beforeScan = g_defaultBus.frames.size();
  command("scan");
  ok(g_defaultBus.frames.size() > beforeScan, "a scan from a parked node reaches the bus");
  okLog("[ECU 0 / 0x7E8]", "and both ECUs answer it");

  ok(leader::busMode.writeEnabled(),
     "write mode SURVIVES the completed transaction rather than silently reverting");
  ok(!leader::CAN.isSilent(),
     "and the S pin stays low -- the symptom that made this visible on the bench");

  const size_t beforeSecond = g_defaultBus.frames.size();
  command("scan");
  ok(g_defaultBus.frames.size() > beforeSecond,
     "and a second scan works too, which the one-shot bug made impossible");

  g_accPin = LOW;
  runFor(200);

  /*
     The red fault light is a deadline, not a latch.

     It used to stay on until `can clear` or a reboot, on the argument that a
     light which clears itself is a light nobody sees.  What replaced it splits
     the two halves: the light is transient, the record is not, so missing the
     light costs you nothing that `can` cannot still tell you.

     Two things this pins that the latch got wrong.  A second fault used to be
     a complete no-op -- the guard was `if (!ledErrLatched)`, so nothing lit,
     nothing counted and nothing printed.  Run this suite against the latching
     version and "an ECU refused a request" never appears in the log at all,
     because a listen-only transmit had already claimed the light hundreds of
     rounds earlier.  And ledsOff(), which runs before every park, darkened the
     pin while leaving the flag set -- so a node that had parked once could not
     show a fault again for the rest of the power cycle.

     Driven directly rather than through run(): a timeout assertion wants the
     clock moved by a known amount, and a round is worth more than a
     millisecond because the sketches call delay() as well.
  */
  printf("\nthe fault light clears itself, the fault record does not\n");

  command("can clear");
  okLog("fault record cleared", "`can clear` wipes the record");
  ok(leader::ledErrWhy == nullptr, "and leaves nothing to report");

  g_log.clear();
  leader::ledErr("a test fault");
  ok(leader::ledErrUntil != 0, "a fault lights the red LED");
  ok(leader::ledErrCount == 1, "and counts it");
  okLog("fault: a test fault", "and says what it was");

  advance_ms(leader::LED_ERR_MS - 1);
  leader::ledService();
  ok(leader::ledErrUntil != 0, "a millisecond short of five seconds it is still lit");

  advance_ms(2);
  leader::ledService();
  ok(leader::ledErrUntil == 0, "five seconds after the fault it goes dark by itself");
  ok(leader::ledErrWhy != nullptr, "but the record outlives the light");

  g_log.clear();
  leader::ledErr("a second fault");
  ok(leader::ledErrUntil != 0, "a later fault lights it again -- the latch never could");
  ok(leader::ledErrCount == 2, "and the count accumulates across both");
  okLog("fault: a second fault", "and every occurrence prints, not only the first");

  /*
     A condition that keeps firing -- bus-off re-alerts on every loop pass --
     must hold the light on rather than let it blink at 5 s intervals.  The
     deadline being pushed out is what makes the light mean "a fault within the
     last five seconds" rather than "a fault five seconds ago".
  */
  const uint32_t firstDeadline = leader::ledErrUntil;
  advance_ms(1000);
  leader::ledErr("a second fault");
  ok(leader::ledErrUntil > firstDeadline, "a repeat pushes the deadline out");
  leader::ledService();
  ok(leader::ledErrUntil != 0, "so a bus that stays bad keeps the light on");

  leader::ledsOff();
  ok(leader::ledErrUntil == 0, "sleeping darkens the light");
  ok(leader::ledErrWhy != nullptr, "without acknowledging the fault -- a park is not an answer");
  leader::ledErr("a fault after waking");
  ok(leader::ledErrUntil != 0,
     "and a fault after waking lights it, which under the latch it never did");

  advance_ms(leader::LED_ERR_MS + 1);
  leader::ledService();
  command("can");
  okLog("dark -- last: a fault after waking",
        "`can` reports the last fault once the light has gone out");
  okLog("occurrence(s)", "and how many there have been");

  command("can clear");
  command("can");
  okLog("fault light   clear", "and `can clear` puts it back to nothing to report");

  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
