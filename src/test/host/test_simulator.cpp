/*
   The bench vehicle simulator, on the host.

   simulator.ino exists to make one claim checkable: that the app's noise
   filter keeps the static frames, drains the chatter, leaves the brake row
   standing, and has a blind spot where a rolling counter is.  A simulator that
   quietly got any of that wrong would not fail loudly -- it would make the
   filter look correct, or look broken, and either way the evidence would be a
   grid on a Mac with no way to tell which end was lying.

   So the properties the whole feature rests on are asserted here, against the
   real sketch compiled unmodified and run on the mock bus:

     - a static frame is bit-for-bit identical on every transmission, for the
       whole run.  This is the one the filter's correctness is measured by.
     - the brake frame at rest is equally steady, and byte 0 is a hard zero,
       across the entire ADC deadband.  A brake that jittered while released
       would be hidden along with the chatter and the headline test would
       silently measure nothing.
     - a counter frame is never identical twice, which is the known failure
       mode this rig is here to demonstrate rather than to avoid.
     - the frames interleave instead of arriving in bursts.
     - the event rows turn up late, which is the case a grid built against a
       settled bus would never meet.

   Time is driven by the test, so the deadband, the hysteresis and the
   millis() rollover are deterministic rather than usually true.

       make -C src/test/host simulator
*/

#include <Arduino.h>
#include <mcp_can.h>
#include <SPI.h>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

uint32_t    g_millis = 0;
uint32_t    g_micros = 0;
int         g_pinState = HIGH;
std::string g_log;
SerialClass Serial;
Bus         g_defaultBus;
SPIClass    SPI;
MCP_CAN    *g_activeCan = nullptr;

/*
   D6 and D7 are the key-fob buttons, and they rest HIGH because the sketch
   drives them with the internal pull-up.  Defaulting the whole map to HIGH
   rather than LOW matters: a shim that answered LOW would hold both buttons
   permanently pressed and bury every other assertion here under fob frames.
*/
int g_fobLockPin   = HIGH;
int g_fobUnlockPin = HIGH;

int digitalRead(uint8_t pin) {
  if (pin == 2) return (g_activeCan && g_activeCan->hasPending()) ? LOW : HIGH;
  if (pin == 6) return g_fobLockPin;
  if (pin == 7) return g_fobUnlockPin;
  return HIGH;
}

#include <CanObd.h>

namespace sim {
#include "../../sketches/follower1/follower1.ino"
}

static int g_fail = 0, g_pass = 0;

static void ok(bool cond, const char *what) {
  if (cond) { g_pass++; printf("  ok   %s\n", what); }
  else      { g_fail++; printf("  FAIL %s\n", what); }
}

// -------------------------------------------------------------- the bus

/*
   A second node, filters wide open, so the test sees what a sniffer would.
   It has to be a separate MCP_CAN: the shim models the real part's rule that a
   node never receives its own transmissions, which is exactly right and means
   the simulator cannot be observed from inside itself.
*/
static MCP_CAN observer(&g_defaultBus);

struct Frame8 {
  uint32_t at;
  uint32_t id;
  uint8_t  dlc;
  uint8_t  d[8];
  bool same(const Frame8 &o) const {
    return dlc == o.dlc && memcmp(d, o.d, dlc) == 0;
  }
};

static std::vector<Frame8>                 captured;
static std::map<uint32_t, std::vector<int>> byId;   // id -> indices into captured

static void collect() {
  INT32U  id;
  uint8_t len;
  uint8_t buf[8];
  while (observer.readMsgBuf(&id, &len, buf) == CAN_OK) {
    Frame8 f;
    f.at  = g_millis;
    f.id  = (uint32_t)id & 0x1FFFFFFFUL;
    f.dlc = len;
    memcpy(f.d, buf, 8);
    byId[f.id].push_back((int)captured.size());
    captured.push_back(f);
  }
}

/*
   One simulated millisecond per round.

   Sixteen loop passes inside each, because tick() transmits at most one frame
   per pass on purpose and the real loop runs several thousand times a second.
   Sixteen is roughly twenty times the 0.83 frames the table offers per
   millisecond, so a starved message here is a real scheduling fault and not an
   artefact of the harness being stingier than the board.
*/
static void run(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t++) {
    g_activeCan = &sim::CAN;
    for (int p = 0; p < 16; p++) sim::loop();
    collect();
    advance_ms(1);
  }
}

static void console(const char *cmd) {
  Serial.feed(cmd);
  Serial.feed("\n");
  run(2);
}

// Frames of one id captured on or after `from`.
static std::vector<const Frame8 *> framesOf(uint32_t id, uint32_t from = 0) {
  std::vector<const Frame8 *> v;
  auto it = byId.find(id);
  if (it == byId.end()) return v;
  for (int i : it->second)
    if (captured[i].at >= from) v.push_back(&captured[i]);
  return v;
}

static uint32_t countChanges(const std::vector<const Frame8 *> &v) {
  uint32_t n = 0;
  for (size_t i = 1; i < v.size(); i++)
    if (!v[i]->same(*v[i - 1])) n++;
  return n;
}

// --------------------------------------------------------- table helpers

static sim::MsgDef defAt(uint8_t i) {
  sim::MsgDef d;
  memcpy_P(&d, &sim::TABLE[i], sizeof d);
  return d;
}

static std::vector<uint32_t> idsOfKind(uint8_t kind) {
  std::vector<uint32_t> v;
  for (uint8_t i = 0; i < sim::MSG_COUNT; i++)
    if (defAt(i).kind == kind) v.push_back(defAt(i).id);
  return v;
}

// ------------------------------------------------------------- VIN check
//
// Recomputed here rather than trusted from the sketch's comment.  The app
// flags a bad check digit, and a bench VIN that failed would train whoever is
// testing to ignore the flag -- which is the one reaction that makes the
// feature worse than not having it.
static char vinCheckDigit(const char *vin) {
  static const char *L = "ABCDEFGHJKLMNPRSTUVWXYZ";
  static const int   V[] = { 1,2,3,4,5,6,7,8,   // A B C D E F G H
                             1,2,3,4,5,         // J K L M N
                             7,9,               // P R
                             2,3,4,5,6,7,8,9 }; // S T U V W X Y Z
  static const int   W[] = { 8,7,6,5,4,3,2,10,0,9,8,7,6,5,4,3,2 };

  int sum = 0;
  for (int i = 0; i < 17; i++) {
    char c = vin[i];
    int  v = -1;
    if (c >= '0' && c <= '9') v = c - '0';
    else {
      const char *p = strchr(L, c);
      if (p) v = V[p - L];
    }
    if (v < 0) return '?';
    sum += v * W[i];
  }
  int r = sum % 11;
  return (r == 10) ? 'X' : (char)('0' + r);
}

// ------------------------------------------------------------------ main

int main() {
  printf("scanhippo simulator: one fake vehicle on a simulated bus\n");

  observer.begin(MCP_STDEXT, CAN_500KBPS, MCP_8MHZ);
  canObdAcceptAll(observer);            // a sniffer's filters, not an ECU's
  observer.setMode(MCP_NORMAL);

  g_adcCounts = 0;                      // pedal released
  g_activeCan = &sim::CAN;
  sim::setup();
  const std::string bootLog = g_log;
  g_log.clear();

  /*
     The generator is off at boot -- follower1 comes up as a plain ECM so that a
     bench session wanting only OBD-II gets a quiet bus.  Everything below needs
     it running, so start it the way a person would and keep the map that used
     to be printed at boot: it comes from `dump` now.
  */
  printf("\nthe traffic generator starts stopped\n");
  ok(!sim::simOn, "traffic is off at boot, so this node is an ECM until asked");
  {
    size_t before = g_defaultBus.frames.size();
    run(200);
    ok(g_defaultBus.frames.size() == before,
       "and it puts nothing on the wire while it is off");
  }

  console("sim on");
  ok(sim::simOn, "`sim on` starts it");

  g_log.clear();
  console("dump");
  const std::string banner = g_log;
  g_log.clear();

  /*
     The table itself.  Every claim the banner makes is arithmetic over these
     rows, so a mis-edited row would otherwise show up as a slightly wrong
     percentage nobody reads.
  */
  printf("\nthe message table\n");
  ok(sim::MSG_COUNT == 52, "fifty-two message ids");

  std::set<uint32_t> unique;
  bool dlcSane = true, periodSane = true;
  for (uint8_t i = 0; i < sim::MSG_COUNT; i++) {
    sim::MsgDef d = defAt(i);
    unique.insert(d.id);
    if (d.dlc < 1 || d.dlc > 8) dlcSane = false;
    if (d.period == 0)          periodSane = false;
  }
  ok(unique.size() == sim::MSG_COUNT, "no identifier appears twice");
  ok(dlcSane, "every DLC is 1-8");
  ok(periodSane, "no message has a zero period, which would busy-loop the scheduler");

  ok(idsOfKind(sim::KStatic).size()  == 10, "ten static ids");
  ok(idsOfKind(sim::KSlow).size()    == 11, "eleven slow-changing ids");
  ok(idsOfKind(sim::KFast).size()    == 14, "fourteen fast-changing ids");
  ok(idsOfKind(sim::KSmooth).size()  ==  6,
     "six sweeping ids -- what tells a sensor from a checksum is step size, and "
     "a bench of pure noise could not test that");
  ok(idsOfKind(sim::KHeartbeat).size() == 2,
     "two heartbeats, each carrying four behaviours in one frame");
  ok(idsOfKind(sim::KCounter).size() ==  3, "three rolling-counter ids, inside the 2-4 asked for");
  ok(idsOfKind(sim::KEvent).size()   ==  5, "five intermittent ids");
  ok(idsOfKind(sim::KBrake).size()   ==  1, "exactly one brake frame");

  std::set<uint8_t> dlcs;
  for (uint8_t i = 0; i < sim::MSG_COUNT; i++) dlcs.insert(defAt(i).dlc);
  ok(dlcs.size() >= 4,
     "the DLCs vary, so a grid that assumed eight bytes cannot pass here");

  printf("\nthe load the table offers\n");
  ok(sim::offeredMilliHz() == 755071UL,
     "755 frames/s offered -- change a period and this is the assertion that says so");
  // 111 bits for a DLC-8 frame at 2 us a bit, up to 135 with worst-case stuffing.
  ok(sim::loadPerMille(false) == 166, "16.6% of a 500 kbit/s bus with no stuff bits");
  ok(sim::loadPerMille(true)  == 202, "20.2% at the stuffing worst case");
  ok(banner.find("755 frames/s") != std::string::npos,
     "and `dump` prints the computed figure rather than a written-down one");

  printf("\nthe message map, from `dump`\n");
  ok(banner.find("BRAKE_PRESSURE") != std::string::npos, "the map names the brake frame");
  ok(banner.find("counter") != std::string::npos, "and labels the rolling-counter category");
  bool allNamed = true;
  for (uint8_t i = 0; i < sim::MSG_COUNT; i++)
    if (banner.find(defAt(i).name) == std::string::npos) allNamed = false;
  ok(allNamed, "every message appears in the map, so the mapping is knowable while testing");
  ok(bootLog.find("ECM ready") != std::string::npos,
     "and the boot line still identifies the node as the ECM it also is");

  /*
     Six seconds of bus.  Long enough for two steps of a slow value and for
     four of the five event ids to have appeared, short enough to stay quick.
  */
  printf("\nsix seconds of traffic\n");
  const uint32_t t0 = g_millis;
  run(6000);

  ok(captured.size() > 4500 && captured.size() < 5300,
     "about 832 frames a second actually reached the wire");
  ok(sim::framesLost == 0, "and none were refused by the controller");

  /*
     Interleaved, not bursty.  A scheduler that fired everything due at t=0 and
     then let the periods harmonise would pass every other assertion in this
     file and still produce a bus that looks nothing like a car.
  */
  std::map<uint32_t, int> perMs;
  for (const Frame8 &f : captured) perMs[f.at]++;
  int worstMs = 0;
  for (auto &kv : perMs) worstMs = std::max(worstMs, kv.second);
  ok(worstMs <= 4, "no millisecond carries more than four frames -- the phases are staggered");
  ok(perMs.size() > 3000, "and the traffic is spread across most milliseconds rather than clumped");

  printf("\nstatic frames survive -- the property the noise filter is measured by\n");
  bool staticHeld = true, staticSeen = true;
  for (uint32_t id : idsOfKind(sim::KStatic)) {
    auto v = framesOf(id);
    if (v.size() < 6) staticSeen = false;
    if (countChanges(v) != 0) staticHeld = false;
  }
  ok(staticSeen, "every static id transmitted repeatedly");
  ok(staticHeld, "and not one byte of any of them changed in six seconds");

  printf("\nfast frames are the chatter\n");
  bool fastMoves = true;
  for (uint32_t id : idsOfKind(sim::KFast)) {
    auto v = framesOf(id);
    if (v.size() < 10 || countChanges(v) < v.size() - 2) fastMoves = false;
  }
  ok(fastMoves, "all twenty fast ids change on essentially every frame");

  printf("\nslow frames move, but far less often than they are sent\n");
  {
    auto v = framesOf(0x400);                       // COOLANT_TEMP, every 500 ms
    uint32_t ch = countChanges(v);
    ok(v.size() >= 10, "COOLANT_TEMP was sent at least ten times");
    ok(ch >= 1, "it did move -- a slow value that never moved would just be static");
    ok(ch <= 3, "but it stepped at most three times in six seconds, not on every frame");
    bool tailFrozen = true;
    for (size_t i = 1; i < v.size(); i++)
      if (memcmp(v[i]->d + 1, v[0]->d + 1, v[0]->dlc - 1) != 0) tailFrozen = false;
    ok(tailFrozen, "and only byte 0 moved, which is what makes per-byte highlighting worth having");
  }

  printf("\nrolling counter + checksum: the filter's blind spot, reproduced on purpose\n");
  {
    auto v = framesOf(0x1A0);
    // Four frames in six seconds, not three hundred. The period is 1200 ms so
    // that the board's sniffer, which hands a busy identifier a line about
    // every 500 ms, passes every one of them through and the app sees a counter
    // stepping by one rather than by twenty-odd. See the table.
    ok(v.size() >= 4, "ABS_COUNTED was sent, slowly enough to survive the feed");
    ok(countChanges(v) == v.size() - 1,
       "no two consecutive frames are ever identical, even though nothing is happening");

    bool headFrozen = true, wraps = false, steps = true, sums = true;
    for (size_t i = 0; i < v.size(); i++) {
      const Frame8 *f = v[i];
      if (memcmp(f->d, v[0]->d, 6) != 0) headFrozen = false;

      // byte 6: upper nibble frozen, lower nibble the counter
      if ((f->d[6] & 0xF0) != (v[0]->d[6] & 0xF0)) headFrozen = false;
      if (i > 0) {
        uint8_t prev = v[i - 1]->d[6] & 0x0F;
        uint8_t cur  = f->d[6] & 0x0F;
        if (cur != ((prev + 1) & 0x0F)) steps = false;
        if (prev == 0x0F && cur == 0x00) wraps = true;
      }

      // byte 7: recomputed here, independently of the sketch's own routine
      uint8_t want = (uint8_t)(0x1A0 & 0xFF) + (uint8_t)(0x1A0 >> 8) + f->dlc;
      for (uint8_t b = 0; b + 1 < f->dlc; b++) want += f->d[b];
      if (f->d[7] != want) sums = false;
    }
    ok(headFrozen, "bytes 0-5 and the top of byte 6 never move");
    ok(steps, "the counter nibble increments on every single frame");
    ok(sums, "the checksum matches an independent recomputation of the Toyota form");
    (void)wraps;                            // asserted below, over a longer run
  }

  printf("\nevent rows turn up late\n");
  {
    int early = 0;
    for (uint32_t id : idsOfKind(sim::KEvent))
      if (!framesOf(id, 0).empty() && framesOf(id)[0]->at < t0 + 1000) early++;
    ok(early == 0, "not one of the five event ids appeared in the first second");

    ok(framesOf(0x540).empty(),
       "DIAG_HEARTBEAT has not appeared at all in six seconds of bus");

    auto doors = framesOf(0x500);
    ok(doors.size() >= 2 && countChanges(doors) == doors.size() - 1,
       "and an event row moves on each appearance, so it cannot be mistaken for a missed static");

    run(2000);                                      // past its 7192 ms phase
    auto heartbeat = framesOf(0x540);
    ok(!heartbeat.empty() && heartbeat[0]->at >= t0 + 7000,
       "arriving only past seven seconds -- a row the grid meets long after the session opened");
  }

  /*
     Half a minute of bus: long enough for a nibble counter at 1200 ms to go all
     the way round, which six seconds is not.

     Everything the per-byte classifier is measured by lives in here.  The point
     of each fixture is that the *columns of one frame* disagree with each
     other -- a message-level filter has one verdict to give and is wrong about
     most of the row whichever way it gives it.
  */
  printf("\nthirty seconds: what the per-byte classifier is measured by\n");
  captured.clear(); byId.clear();
  run(30000);
  {
    auto v = framesOf(0x1A0);
    bool wraps = false, steps = true;
    for (size_t i = 1; i < v.size(); i++) {
      uint8_t prev = v[i - 1]->d[6] & 0x0F;
      uint8_t cur  = v[i]->d[6] & 0x0F;
      if (cur != ((prev + 1) & 0x0F)) steps = false;
      if (prev == 0x0F && cur == 0x00) wraps = true;
    }
    ok(v.size() >= 20, "ABS_COUNTED went round at least once");
    ok(steps, "stepping by one throughout");
    ok(wraps, "and wrapping 15 -> 0 rather than sticking");
  }

  printf("\nsweeping sensors move in small steps, not in jumps\n");
  {
    // The discriminator between a sensor and a checksum is step size, not value
    // range: a wheel speed has inertia behind it and a checksum has nothing.
    // 85 is what two independent random bytes average; a swept byte must come
    // nowhere near it even sampled as sparsely as the feed delivers.
    bool smoothEnough = true, wideEnough = true, tailFrozen = true;
    for (uint32_t id : idsOfKind(sim::KSmooth)) {
      auto v = framesOf(id);
      if (v.size() < 100) { smoothEnough = false; continue; }

      for (uint8_t b = 0; b < 4; b++) {
        uint32_t sum = 0, pairs = 0;
        std::set<uint8_t> seen;
        // Every twenty-fifth frame, which is about how sparsely the sniffer
        // feed delivers a busy identifier to the app.
        for (size_t i = 25; i < v.size(); i += 25) {
          sum += (uint32_t)abs((int)v[i]->d[b] - (int)v[i - 25]->d[b]);
          pairs++;
          seen.insert(v[i]->d[b]);
        }
        if (pairs == 0 || sum / pairs >= 40) smoothEnough = false;
        if (seen.size() <= 8) wideEnough = false;
      }
      for (auto *f : v)
        if (memcmp(f->d + 4, v[0]->d + 4, 4) != 0) tailFrozen = false;
    }
    ok(smoothEnough,
       "each swept byte averages under 40 counts between deliveries, against the "
       "85 two random bytes would");
    ok(wideEnough, "while still taking far more than a handful of values");
    ok(tailFrozen, "and bytes 4-7 of those frames never move at all");
  }

  printf("\nthe heartbeat carries four behaviours in one frame\n");
  {
    auto v = framesOf(0x1B0);
    ok(v.size() >= 15, "LOCK_STATE was sent every 1400 ms");

    bool midFrozen = true, steps = true, sums = true;
    uint32_t codeSum = 0, sumSum = 0, pairs = 0;
    std::set<uint8_t> slowValues;
    for (size_t i = 0; i < v.size(); i++) {
      const Frame8 *f = v[i];
      if (memcmp(f->d + 2, v[0]->d + 2, 4) != 0) midFrozen = false;
      slowValues.insert(f->d[0]);
      if (i > 0) {
        uint8_t prev = v[i - 1]->d[6] & 0x0F;
        if ((f->d[6] & 0x0F) != ((prev + 1) & 0x0F)) steps = false;
        codeSum += (uint32_t)abs((int)f->d[1] - (int)v[i - 1]->d[1]);
        sumSum  += (uint32_t)abs((int)f->d[7] - (int)v[i - 1]->d[7]);
        pairs++;
      }
      uint8_t want = (uint8_t)(0x1B0 & 0xFF) + (uint8_t)(0x1B0 >> 8) + f->dlc;
      for (uint8_t b = 0; b + 1 < f->dlc; b++) want += f->d[b];
      if (f->d[7] != want) sums = false;
    }

    ok(slowValues.size() >= 3, "byte 0 sweeps -- continuous");
    ok(midFrozen, "bytes 2-5 never move -- constant");
    ok(steps, "byte 6's low nibble steps by one -- counter");
    ok(sums, "byte 7 is a genuine Toyota checksum of the rest");
    ok(pairs > 0 && codeSum / pairs > 40,
       "byte 1's rolling code jumps the way a random byte does");
    ok(pairs > 0 && sumSum / pairs > 40,
       "and so, because of it, does the checksum -- which is the whole reason "
       "the rolling code is in this frame. Over a frozen payload an additive "
       "checksum tracks the counter by exactly one and reads as a counter, "
       "which is what 0x1A0 does.");
  }

  captured.clear(); byId.clear();
  run(6000);

  /*
     The headline test case.  Everything above is scaffolding for this.
  */
  printf("\nthe brake at rest\n");
  {
    auto v = framesOf(0x224);
    ok(v.size() >= 500, "the brake frame is transmitted continuously, ~100 Hz");
    ok(countChanges(v) == 0,
       "and its payload is bit-for-bit steady while the pedal is released");
    ok(v[0]->d[0] == 0, "byte 0 reads a hard zero, so the noise filter keeps the row");
    ok((v[0]->d[1] & 0x01) == 0, "and the brake-light bit is clear");
  }

  printf("\nthe deadband\n");
  {
    struct { int counts; uint8_t want; const char *what; } cases[] = {
      {    0,   0, "a released pedal reads 0" },
      {   12,   0, "half way into the deadband still reads 0" },
      {   24,   0, "the deadband edge itself reads 0" },
      {   27,   0, "integer truncation holds it at 0 for three counts more" },
      {   28,   1, "and it breaks away at 28 counts, about 2.7% of travel" },
      {  512, 124, "mid travel scales to 124" },
      { 1023, 255, "and full travel to exactly 255" },
    };
    for (auto &c : cases) {
      g_adcCounts = c.counts;
      captured.clear(); byId.clear();
      run(40);
      auto v = framesOf(0x224);
      ok(!v.empty() && v.back()->d[0] == c.want, c.what);
    }
  }

  printf("\nthe brake stands out the instant the pot moves\n");
  {
    g_adcCounts = 0;
    run(50);
    captured.clear(); byId.clear();
    run(30);                                        // released, and steady
    g_adcCounts = 900;
    run(50);                                        // the transition is inside the window
    auto v = framesOf(0x224);
    ok(!v.empty() && v.back()->d[0] > 0, "a pressed pedal puts a non-zero pressure on the wire");
    ok(countChanges(v) == 1,
       "the row changes exactly once, at the moment the pot moved -- steady either side of it");
    ok((v.back()->d[1] & 0x01) == 1, "and the brake-light bit follows it");

    // Nothing else in the frame may move, or the pressure byte would be
    // impossible to pick out of the row it lives in.
    bool tailFrozen = true;
    for (auto *f : v)
      if (memcmp(f->d + 2, v[0]->d + 2, 6) != 0) tailFrozen = false;
    ok(tailFrozen, "while bytes 2-7 stay frozen, so the pressure byte is the only column moving");
  }

  printf("\nthe brake light hysteresis\n");
  {
    console("brake 0");
    run(30);
    console("brake 8");
    run(30);
    captured.clear(); byId.clear();
    run(30);
    ok((framesOf(0x224).back()->d[1] & 0x01) == 1, "the lamp closes at 8");

    console("brake 5");
    captured.clear(); byId.clear();
    run(30);
    ok((framesOf(0x224).back()->d[1] & 0x01) == 1, "and holds at 5, below the closing threshold");

    console("brake 4");
    captured.clear(); byId.clear();
    run(30);
    ok((framesOf(0x224).back()->d[1] & 0x01) == 0, "opening only at 4, so it cannot chatter");

    console("brake pot");
    g_adcCounts = 0;
    run(30);
  }

  printf("\nthe console\n");
  {
    captured.clear(); byId.clear();
    console("pause");
    size_t before = g_defaultBus.frames.size();
    run(200);
    ok(g_defaultBus.frames.size() == before, "`pause` puts nothing at all on the wire");

    console("resume");
    captured.clear(); byId.clear();
    run(500);
    ok(captured.size() > 300, "`resume` starts it again");
    std::map<uint32_t, int> spread;
    for (const Frame8 &f : captured) spread[f.at]++;
    int worst = 0;
    for (auto &kv : spread) worst = std::max(worst, kv.second);
    ok(worst <= 4,
       "and re-staggers rather than emitting the whole backlog as one burst");

    console("pause 0A0");
    captured.clear(); byId.clear();
    run(300);
    ok(framesOf(0x0A0).empty(), "`pause 0A0` silences that one id");
    ok(!framesOf(0x0A1).empty(), "while its neighbour keeps transmitting");

    console("resume 0A0");
    captured.clear(); byId.clear();
    run(300);
    ok(!framesOf(0x0A0).empty(), "`resume 0A0` brings it back");

    g_log.clear();
    console("dump");
    ok(g_log.find("BRAKE_PRESSURE") != std::string::npos, "`dump` lists the table");
    ok(g_log.find("0A0") != std::string::npos, "including the identifiers, in hex");

    g_log.clear();
    console("stats");
    ok(g_log.find("frames sent") != std::string::npos, "`stats` reports the counters");

    g_log.clear();
    console("nonsense");
    ok(g_log.find("unknown command") != std::string::npos, "an unknown command says so");
  }

  printf("\nthe VIN\n");
  {
    ok(strlen(sim::vin) == 17, "the reported VIN is 17 characters");
    ok(vinCheckDigit(sim::vin) == sim::vin[8],
       "and its check digit is correct, so the app has no reason to flag the bench rig");

    std::string key = std::string(sim::vin, 8) + sim::vin[9];
    ok(key == "4S4BSBNCG",
       "its vehicle-type key is the one the README works the tag scopes through");

    g_log.clear();
    console("vin 4S4BSBNC8G3299999");
    ok(strcmp(sim::vin, "4S4BSBNC8G3299999") == 0,
       "a different car of the same type can be typed in, for the shared-library case");

    console("vin 4S4BSBN0G3299999");
    ok(strcmp(sim::vin, "4S4BSBNC8G3299999") == 0, "a 16-character VIN is refused");

    g_log.clear();
    console("vin 4S4BSBNQ8G3299999");
    ok(g_log.find("I, O or Q") != std::string::npos,
       "and one carrying I, O or Q is refused as a transcription error");

    console("vin 4S4BSBNC7G3283471");                 // back to the default
  }

  printf("\nmode 09 pid 02, over ISO-TP, while the bus is busy\n");
  {
    captured.clear(); byId.clear();

    // A tester's single-frame request on the functional broadcast.
    uint8_t req[8] = { 0x02, OBD_SVC_VEHICLE_INFO, OBD_INFO_VIN, 0, 0, 0, 0, 0 };
    observer.sendMsgBuf(OBD_ID_FUNCTIONAL, 0, 8, req);
    run(20);

    auto ff = framesOf(0x7E8);
    ok(ff.size() == 1, "the First Frame comes back on 0x7E8, and only that");
    ok(!ff.empty() && ff[0]->d[0] == 0x10 && ff[0]->d[1] == 0x14,
       "declaring 20 bytes to follow -- 49 02 01 plus seventeen VIN characters");

    // Clear to send, whole thing, no minimum gap -- what a real scan tool asks.
    uint8_t fc[8] = { 0x30, 0x00, 0x00, 0, 0, 0, 0, 0 };
    observer.sendMsgBuf(OBD_REQ_ID(0), 0, 8, fc);
    run(20);

    auto all = framesOf(0x7E8);
    ok(all.size() == 3, "two consecutive frames follow the flow control");

    std::string payload;
    if (all.size() == 3) {
      for (int i = 2; i < 8; i++) payload += (char)all[0]->d[i];
      for (int i = 1; i < 8; i++) payload += (char)all[1]->d[i];
      for (int i = 1; i < 8; i++) payload += (char)all[2]->d[i];
    }
    ok(payload.size() >= 20 && (uint8_t)payload[0] == 0x49 &&
       (uint8_t)payload[1] == 0x02 && (uint8_t)payload[2] == 0x01,
       "reassembled, it is a positive mode 09 response for PID 02");
    ok(payload.size() >= 20 && payload.substr(3, 17) == sim::vin,
       "carrying exactly the VIN the banner advertised");

    ok(all.size() == 3 && all[2]->at > all[0]->at - 1,
       "and the ambient traffic kept flowing around it rather than stopping");
    ok(!framesOf(0x0A0).empty(), "-- wheel speeds continued throughout the transfer");
  }

  /*
     Selective silence, now that the generator and the ECM are one node.

     This used to assert that a mode 01 request got nothing back, because the
     generator was not an ECU and held no live data.  It is one now, so the
     honest version of the same property is the one follower1 always had: it
     answers what it supports, and on a functional broadcast for something it
     does not hold it says nothing at all rather than answering negatively.
     A tester that waited for every module to reply would wait forever, and
     that is the behaviour a real bus punishes you for not handling.
  */
  printf("\nit answers what it holds, and is silent on what it does not\n");
  {
    captured.clear(); byId.clear();
    uint8_t req[8] = { 0x02, OBD_SVC_CURRENT_DATA, 0x0C, 0, 0, 0, 0, 0 };
    observer.sendMsgBuf(OBD_ID_FUNCTIONAL, 0, 8, req);
    run(60);
    ok(!framesOf(0x7E8).empty(),
       "a mode 01 request for engine speed is answered -- this node is the ECM too");

    captured.clear(); byId.clear();
    // PID 0x66 is in no supported map this node publishes.
    uint8_t bad[8] = { 0x02, OBD_SVC_CURRENT_DATA, 0x66, 0, 0, 0, 0, 0 };
    observer.sendMsgBuf(OBD_ID_FUNCTIONAL, 0, 8, bad);
    run(60);
    ok(framesOf(0x7E8).empty(),
       "an unsupported PID on the broadcast gets silence, not a negative response");
  }

  printf("\nservice 08 test id 0x02, the leader's switch for the generator\n");
  {
    // Physically addressed, the way leader.ino sends it.
    uint8_t off[8] = { 0x03, OBD_SVC_CONTROL, OBD_TID_SIM_TRAFFIC, 0, 0, 0, 0, 0 };
    observer.sendMsgBuf(OBD_REQ_ID(0), 0, 8, off);
    run(60);
    ok(!sim::simOn, "a service 08 request stops the traffic");

    captured.clear(); byId.clear();
    size_t before = g_defaultBus.frames.size();
    run(200);
    ok(g_defaultBus.frames.size() == before, "and the wire really does go quiet");

    captured.clear(); byId.clear();
    uint8_t on[8] = { 0x03, OBD_SVC_CONTROL, OBD_TID_SIM_TRAFFIC, 1, 0, 0, 0, 0 };
    observer.sendMsgBuf(OBD_REQ_ID(0), 0, 8, on);
    run(500);
    ok(sim::simOn, "and another starts it again");
    ok(captured.size() > 300, "with the traffic back on the wire");

    std::map<uint32_t, int> spread;
    for (const Frame8 &f : captured) spread[f.at]++;
    int worst = 0;
    for (auto &kv : spread) worst = std::max(worst, kv.second);
    ok(worst <= 4,
       "re-staggered on restart rather than dumping the backlog as one burst");

    // The lamp shares service 08 and must not have moved.
    ok(!sim::lampOn, "and the lamp on the same service was left alone");
  }

  /*
     millis() wraps every 49.7 days.  A bench rig left plugged in over a month
     is past that, and a scheduler comparing timestamps the naive way would
     stop transmitting entirely rather than degrade.
  */
  /*
     The key fob buttons on D6 and D7.

     Driven through the pins rather than the `fob` console command, because the
     debounce and the edge detection are the whole feature -- a console command
     bypasses both and would prove only that sendFob() can build a frame.
  */
  printf("\nthe key fob buttons\n");
  {
    // Traffic off, so the fob frame arrives on a silent bus.  This is the case
    // the buttons are most useful in, and the one most easily broken.
    console("sim off");
    captured.clear(); byId.clear();
    run(100);
    ok(captured.empty(), "with the generator stopped the bus is silent");

    g_fobLockPin = LOW;                       // press and hold lock
    run(100);
    std::vector<const Frame8 *> fob = framesOf(0x511);
    ok(fob.size() == 1, "pressing D6 puts exactly one frame on 0x511");
    ok(!fob.empty() && fob[0]->dlc == 3, "three bytes, as the fob frame declares");
    ok(!fob.empty() && fob[0]->d[0] == 0x01, "byte 0 bit 0 is the lock code");

    run(400);                                 // still held
    ok(framesOf(0x511).size() == 1,
       "holding it sends nothing further -- the press is an edge, not a level");

    g_fobLockPin = HIGH;                      // release
    run(100);
    ok(framesOf(0x511).size() == 1, "and releasing it sends nothing either");

    captured.clear(); byId.clear();
    g_fobUnlockPin = LOW;
    run(100);
    fob = framesOf(0x511);
    ok(fob.size() == 1, "pressing D7 sends its own frame");
    ok(!fob.empty() && fob[0]->d[0] == 0x02, "byte 0 bit 1 is the unlock code");
    ok(!fob.empty() && fob[0]->d[1] == 2, "and the rolling code advanced to the second press");
    g_fobUnlockPin = HIGH;
    run(100);

    // Bounce: a contact chattering inside the debounce window is one press.
    captured.clear(); byId.clear();
    uint16_t before = sim::fobPresses;
    for (int i = 0; i < 6; i++) {             // ~6 ms of chatter, well under 25
      g_fobLockPin = (i % 2) ? HIGH : LOW;
      run(1);
    }
    g_fobLockPin = LOW;
    run(100);
    ok(sim::fobPresses == (uint16_t)(before + 1),
       "a bouncing contact is one press, not one per bounce");
    g_fobLockPin = HIGH;
    run(100);

    // And the buttons keep working once the ambient traffic is back.
    console("sim on");
    captured.clear(); byId.clear();
    g_fobUnlockPin = LOW;
    run(100);
    ok(!framesOf(0x511).empty(), "the fob still transmits with the generator running");
    g_fobUnlockPin = HIGH;
    run(60);

    // 0x511 is not a scheduled message, so it must never appear on its own.
    // Eight seconds, because 0x510 has a 7 s period and the point of the pair
    // below is that one of these rows is scheduled and the other is not.
    captured.clear(); byId.clear();
    run(8000);
    ok(framesOf(0x511).empty(),
       "and 0x511 is never sent unprompted -- it is not in the table");
    ok(!framesOf(0x510).empty(),
       "while 0x510, the ambient KEY_FOB row, keeps its own schedule");
  }

  printf("\nacross the millis() rollover\n");
  {
    g_millis = 0xFFFFF000UL;
    g_micros = 0;
    sim::scheduleFrom(g_millis);
    captured.clear(); byId.clear();
    run(8000);                       // straddles the wrap at 0xFFFFFFFF
    ok(captured.size() > 6000, "traffic continues across the wrap");
    ok(!framesOf(0x224).empty(), "the brake frame among it");

    bool staticHeldOver = true;
    for (uint32_t id : idsOfKind(sim::KStatic))
      if (countChanges(framesOf(id)) != 0) staticHeldOver = false;
    ok(staticHeldOver, "and the static frames are still static on the far side");
  }

  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
