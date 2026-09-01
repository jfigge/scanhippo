/*
   Host-side verification of the two-stage BLE reset trigger.

   This suite exists because the trigger is the one feature in the project that
   cannot be tested where it runs.  Exercising it on the board means a car, a
   key fob, and a willingness to erase the bonds of the phone you are holding --
   so every path that decides to erase them is proved here instead, on a clock
   the test drives itself.

   ResetTrigger.h carries no ESP32 conditional, so what is compiled below is the
   same code the board executes rather than a stub standing in for it.

       make -C src/test/host check
*/

#include <Arduino.h>
#include <cstdio>
#include <cstring>

uint32_t g_millis = 0;
uint32_t g_micros = 0;

#include "../../libraries/CanObd/CanFrame.h"
#include "../../libraries/CanObd/ResetTrigger.h"

static int g_fail = 0, g_pass = 0;

static void ok(bool cond, const char *what) {
  if (cond) { g_pass++; printf("  ok   %s\n", what); }
  else      { g_fail++; printf("  FAIL %s\n", what); }
}

// --------------------------------------------------------------- fixtures

/*
   The store, with a write counter.

   The counter is not padding: "arming while armed is a no-op, not a toggle" is
   only half-proved by checking the flag afterwards, because a toggle that
   writes true over true leaves the same flag and quietly burns a flash sector
   on every fob press.  The assertions below are on the count.
*/
struct FakeStore {
  bool     value  = false;
  unsigned writes = 0;

  bool armed() const { return value; }
  void setArmed(bool v) { value = v; writes++; }
};

// Stand-in ids.  The real ones come from a bus capture; nothing here depends
// on their value, only on the trigger keeping them apart.
static const uint32_t ID_UNLOCK   = 0x390;
static const uint32_t ID_LOCK     = 0x391;
static const uint32_t ID_IGNITION = 0x140;
static const uint32_t ID_NOISE    = 0x2A0;

// Payload the fob frames carry: byte 0 is the button code, byte 1 a rolling
// counter the matcher must ignore -- which is what a real body frame looks like.
static const uint8_t UNLOCK_WANT[2] = { 0x40, 0x00 };
static const uint8_t LOCK_WANT[2]   = { 0x20, 0x00 };
static const uint8_t FOB_MASK[2]    = { 0xF0, 0x00 };

typedef ResetTrigger<FakeStore> Trigger;

static CanFrame fob(uint32_t id, uint8_t code, uint8_t rolling) {
  uint8_t d[8] = { code, rolling, 0, 0, 0, 0, 0, 0 };
  return canFrameOf(id, d, 8);
}

static CanFrame ignition(bool on) {
  uint8_t d[8] = { 0, 0, (uint8_t)(on ? 0x08 : 0x00), 0, 0, 0, 0, 0 };
  return canFrameOf(ID_IGNITION, d, 8);
}

static void wire(Trigger &t, FakeStore &s) {
  t.begin(s);
  t.setArmFrame(ID_UNLOCK, UNLOCK_WANT, FOB_MASK, 2);
  t.setCancelFrame(ID_LOCK, LOCK_WANT, FOB_MASK, 2);
  t.setIgnitionFrame(ID_IGNITION, 2, 0x08);
}

// Drive the ignition to a settled state, consuming the events it produces.
static void settleIgnition(Trigger &t, bool on) {
  for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(on));
  t.poll();
}

// n presses spaced `gapMs` apart, polling after each so an event is committed
// the way loop() would commit it.  Returns how many events fired.
static int press(Trigger &t, uint32_t id, uint8_t code, int n, uint32_t gapMs,
                 Trigger::Event *last = nullptr) {
  int fired = 0;
  for (int i = 0; i < n; i++) {
    if (i) g_millis += gapMs;
    t.feed(fob(id, code, (uint8_t)i));
    Trigger::Event e = t.poll();
    if (e != Trigger::None) { fired++; if (last) *last = e; }
  }
  return fired;
}

// --------------------------------------------------------------- press window

static void test_press_window() {
  printf("\npress counting -- %d presses in %lu ms\n",
         RESET_PRESS_COUNT, (unsigned long)RESET_PRESS_WINDOW_MS);

  {   // 5 spanning 2900 ms: four gaps of 725
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    ok(press(t, ID_UNLOCK, 0x40, 5, 725) == 1, "5 presses spanning 2900 ms arm");
  }
  {   // 5 spanning 3100 ms: four gaps of 775
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    ok(press(t, ID_UNLOCK, 0x40, 5, 775) == 0, "5 presses spanning 3100 ms do not arm");
    ok(s.writes == 0, "  and write nothing");
  }
  {   // 7 at 700 ms: fires on the 5th, and the window rolls rather than repeating
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    ok(press(t, ID_UNLOCK, 0x40, 7, 700) == 1, "7 presses at 700 ms fire exactly once");
  }
  {   // an unrelated frame between presses must not disturb the count
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    int fired = 0;
    for (int i = 0; i < 5; i++) {
      if (i) g_millis += 400;
      uint8_t junk[8] = { 0xFF, 0xFF, 0, 0, 0, 0, 0, 0 };
      t.feed(canFrameOf(ID_NOISE, junk, 8));
      t.feed(fob(ID_UNLOCK, 0x40, (uint8_t)i));
      if (t.poll() != Trigger::None) fired++;
    }
    ok(fired == 1, "interleaved traffic on another id does not reset the count");
  }
  {   // right id, wrong button code
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    ok(press(t, ID_UNLOCK, 0x10, 5, 400) == 0, "matching id with the wrong payload does not count");
    ok(!t.armed(), "  and leaves it disarmed");
  }
  {   // the whole sequence straddling the millis() rollover
    Trigger t; FakeStore s; wire(t, s);
    g_millis = 0xFFFFF000UL;
    settleIgnition(t, false);
    ok(press(t, ID_UNLOCK, 0x40, 5, 725) == 1, "arms across the millis() rollover");
    g_millis = 0;
  }
}

// --------------------------------------------------------------- arm gate

static void test_arm_gate() {
  printf("\narm / cancel, gated on ignition off\n");

  {   // ignition ON: stage 1 must be closed
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, true);
    ok(press(t, ID_UNLOCK, 0x40, 5, 400) == 0, "arm sequence with ignition on is ignored");
    ok(!t.armed() && s.writes == 0, "  nothing armed, nothing written");
  }
  {   // ignition never observed: unknown is not off
    Trigger t; FakeStore s; t.begin(s);
    t.setArmFrame(ID_UNLOCK, UNLOCK_WANT, FOB_MASK, 2);
    t.setCancelFrame(ID_LOCK, LOCK_WANT, FOB_MASK, 2);
    t.setIgnitionFrame(ID_IGNITION, 2, 0x08);
    ok(press(t, ID_UNLOCK, 0x40, 5, 400) == 0, "arm sequence with ignition unknown is ignored");
  }
  {   // the ordinary case
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    Trigger::Event e = Trigger::None;
    press(t, ID_UNLOCK, 0x40, 5, 400, &e);
    ok(e == Trigger::Armed, "arm sequence with ignition off reports Armed");
    ok(t.armed() && s.value, "  flag set in the store");
    ok(s.writes == 1, "  exactly one write");
  }
  {   // idempotency: arming while armed
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    press(t, ID_UNLOCK, 0x40, 5, 400);
    unsigned after = s.writes;
    g_millis += 10000;
    ok(press(t, ID_UNLOCK, 0x40, 5, 400) == 0, "arming while armed is a no-op");
    ok(t.armed(), "  still armed");
    ok(s.writes == after, "  and writes nothing further");
  }
  {   // cancel
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    press(t, ID_UNLOCK, 0x40, 5, 400);
    g_millis += 10000;
    Trigger::Event e = Trigger::None;
    press(t, ID_LOCK, 0x20, 5, 400, &e);
    ok(e == Trigger::Cancelled, "cancel sequence while armed reports Cancelled");
    ok(!t.armed() && !s.value, "  flag cleared in the store");
  }
  {   // cancel while not armed
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    ok(press(t, ID_LOCK, 0x20, 5, 400) == 0, "cancelling while disarmed is a no-op");
    ok(s.writes == 0, "  and writes nothing");
  }
  {   // cancel with ignition on
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    press(t, ID_UNLOCK, 0x40, 5, 400);
    settleIgnition(t, true);
    t.poll();
    unsigned after = s.writes;
    ok(press(t, ID_LOCK, 0x20, 5, 400) == 0, "cancel sequence with ignition on is ignored");
    ok(s.writes == after, "  and writes nothing");
  }
}

// --------------------------------------------------------------- ignition edge

static void test_ignition_edge() {
  printf("\nignition edge -- stage 2\n");

  {   // the ordinary case
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    press(t, ID_UNLOCK, 0x40, 5, 400);
    for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(true));
    ok(t.poll() == Trigger::Reset, "armed, ignition off->on fires Reset");
    ok(!t.armed() && !s.value, "  armed cleared, and persisted");
  }
  {   // the flag is spent, not sticky
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    press(t, ID_UNLOCK, 0x40, 5, 400);
    settleIgnition(t, true);
    settleIgnition(t, false);
    for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(true));
    ok(t.poll() == Trigger::None, "a second ignition cycle does not fire again");
  }
  {   // not armed
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(true));
    ok(t.poll() == Trigger::None, "unarmed, ignition off->on does nothing");
  }
  {   // turning the car off does not spend the flag
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    press(t, ID_UNLOCK, 0x40, 5, 400);
    unsigned after = s.writes;
    for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(false));
    ok(t.poll() == Trigger::None, "ignition staying off fires nothing");
    ok(t.armed() && s.value, "  and the flag is still there to spend");
    ok(s.writes == after, "  with no further write");
  }
  {   // a single glitch frame cannot commit a state change
    Trigger t; FakeStore s; wire(t, s); settleIgnition(t, false);
    press(t, ID_UNLOCK, 0x40, 5, 400);
    t.feed(ignition(true));                    // one frame only
    ok(t.poll() == Trigger::None, "one on-frame is not enough to fire");
    ok(t.armed(), "  and the flag survives it");
    t.feed(ignition(false));                   // glitch, then back to off
    t.feed(ignition(false));
    ok(t.poll() == Trigger::None, "  settling back to off changes nothing");
    ok(!t.ignitionOn(), "  ignition still reads off");
  }
}

// --------------------------------------------------------------- power loss

static void test_power_loss() {
  printf("\npower loss between stage 1 and stage 2\n");

  {   // the whole reason armed is persisted
    FakeStore s; s.value = true;               // survived the power cut
    Trigger t; wire(t, s);
    ok(t.armed(), "a fresh trigger restores armed from the store");
    settleIgnition(t, false);
    for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(true));
    ok(t.poll() == Trigger::Reset, "  and fires on the next ignition-on");
  }
  {   // booted with the key already turned: unknown -> on is a firing edge
    FakeStore s; s.value = true;
    Trigger t; wire(t, s);
    for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(true));
    ok(t.poll() == Trigger::Reset, "armed, first ever observation is on -> Reset");
  }
  {   // not armed before the cut
    FakeStore s; s.value = false;
    Trigger t; wire(t, s);
    settleIgnition(t, false);
    for (int i = 0; i < RESET_IGNITION_CONFIRM; i++) t.feed(ignition(true));
    ok(t.poll() == Trigger::None, "not armed before the cut -> nothing on ignition-on");
  }
}

// --------------------------------------------------------------- inert

static void test_unconfigured_is_inert() {
  printf("\nunconfigured matchers are inert\n");

  FakeStore s; Trigger t; t.begin(s);          // no setArmFrame/setIgnitionFrame

  int fired = 0;
  for (int i = 0; i < 20; i++) {
    g_millis += 100;
    t.feed(fob(ID_UNLOCK, 0x40, (uint8_t)i));
    t.feed(fob(ID_LOCK,   0x20, (uint8_t)i));
    t.feed(ignition(true));
    if (t.poll() != Trigger::None) fired++;
  }

  ok(fired == 0, "no frame matches while the ids are unset");
  ok(!t.armed(), "  never arms");
  ok(t.ignition() == Trigger::IgnUnknown, "  ignition stays unknown");
  ok(s.writes == 0, "  never writes");
}

int main() {
  printf("BLE reset trigger host verification\n");
  test_press_window();
  test_arm_gate();
  test_ignition_edge();
  test_power_loss();
  test_unconfigured_is_inert();
  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
