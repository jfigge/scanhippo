/*
   ResetTrigger.h -- the two-stage "forget every phone" trigger, from the car.

   The dongle lives behind the dash with no display, no buttons and no reachable
   USB.  If the paired phone is lost, sold or wiped, there has to be a way back
   in that uses only what the owner still has: the key fob and the ignition.

   Two stages, because one is not safe.  A single fob pattern that erased bonds
   the moment it matched would fire on whatever body-bus traffic happens to
   resemble it -- and the cost of a false positive is that the owner's phone
   stops working, in a car, with no way to fix it there and then.  So:

     stage 1  ARM      five fob UNLOCK presses inside three seconds, ignition
                       OFF.  Erases nothing.  Sets a flag and says so.
              CANCEL   five fob LOCK presses, same window, same gate.  Clears it.
     stage 2  EXECUTE  the next ignition OFF->ON transition while armed.

   The gap between them is the safety.  A spurious stage 1 costs nothing and is
   visible in the app; it takes a deliberate second act, minutes later and with
   the key, to spend it.  And `armed` has to survive that gap in NVS, because
   the bus sleeps and this board loses power between the two.

   Everything here is pure.  No BLE, no Preferences, no printing, and -- unlike
   BleConsole.h -- no `#if defined(ARDUINO_ARCH_ESP32)` at all, so the host
   suite compiles the same bytes the board runs rather than a stub that shares
   nothing with it.  Persistence arrives as a template parameter, the way
   IsoTpRx takes its capacity, so there is no vtable and no first
   inversion-of-control in a codebase that has none:

       struct Store {
         bool armed() const;
         void setArmed(bool);
       };

   The split of work between feed() and poll() is not stylistic.  feed() runs in
   the drain loop, where an NVS commit -- a 10-20 ms flash erase and write --
   would be 40 to 90 frames arriving at 500 kbit/s into an MCP2515 that buffers
   two.  That is exactly the loss the acceptance-filter comment in leader.ino
   exists to prevent, and it would be reintroduced by the feature meant to be
   invisible.  So feed() only decides, and poll() commits.
*/

#ifndef CANOBD_RESETTRIGGER_H
#define CANOBD_RESETTRIGGER_H

#include <Arduino.h>
#include "CanFrame.h"

// ---------------------------------------------------------------- constants

// Five presses in three seconds.  Long enough that nobody does it by accident
// locking up, short enough to be one deliberate burst rather than a chore.
#define RESET_PRESS_COUNT     5
#define RESET_PRESS_WINDOW_MS 3000UL

/*
   How many consecutive frames must agree before an ignition change is believed.

   Deliberately a frame count and not a millisecond debounce.  A status frame
   repeats at 10-100 Hz, so two frames is 20-200 ms of real time without this
   file having to know the vehicle's cycle rate -- and it makes the glitch case
   exact rather than approximate: a single spurious OFF between two ONs can
   never commit, because it is never followed by a second one agreeing with it.
   A time window would have to guess how wide a glitch is.
*/
#define RESET_IGNITION_CONFIRM 2

/*
   No frame has this id.

   The real ids are not known yet -- they come out of a body-bus capture, which
   needs hardware this board does not have (see the note in leader.ino).  An
   unset matcher must therefore be inert, not merely unlikely, so the default is
   a value no 11-bit or 29-bit identifier can take.  Guessing a plausible id and
   leaving it armed is how a placeholder erases somebody's bonds.
*/
#define RESET_FRAME_UNSET 0xFFFFFFFFUL

// ---------------------------------------------------------------- presses

/*
   N events inside a sliding window, latched so a long burst fires once.

   Shared by arm and cancel: the counting is identical and only the frame they
   watch differs, which is the whole reason this is a type and not two copies.

   The window test is unsigned -- (uint32_t)(now - first) <= window.  The signed
   (int32_t)(millis() - deadline) >= 0 idiom used elsewhere for deadlines is
   wrong here: this measures an elapsed duration, not a moment that has passed,
   and the signed form reads a 49-day-old first press as being in the future.
*/
class PressCounter {
public:
  // True exactly once, on the press that completes the window.
  bool bump(uint32_t now, uint8_t need, uint32_t windowMs) {
    if (_n == 0 || (uint32_t)(now - _first) > windowMs) {
      _first   = now;                 // first press, or the window has rolled
      _n       = 1;
      _latched = false;
    } else if (_n < 0xFF) {
      _n++;
    }

    if (!_latched && _n >= need) { _latched = true; return true; }
    return false;
  }

  void reset() { _n = 0; _latched = false; }

  uint8_t count() const { return _n; }

private:
  uint32_t _first   = 0;
  uint8_t  _n       = 0;
  bool     _latched = false;
};

// ---------------------------------------------------------------- trigger

template <class Store>
class ResetTrigger {
public:
  // What poll() found.  Mirrors IsoTpRx::Status: the caller switches on it and
  // cannot silently ignore a state change the way a bool return invites.
  enum Event : uint8_t { None = 0, Armed, Cancelled, Reset };

  // Unknown is a real state, not a stand-in for off.  At power-up this board
  // has seen no ignition frame and genuinely does not know where the key is;
  // arming is refused until it does, and treating unknown as off would open
  // the arm window on a car that is running.
  enum Ignition : uint8_t { IgnUnknown = 0, IgnOff, IgnOn };

  void begin(Store &store) {
    _store = &store;
    _armed = store.armed();           // the flag that crossed the power cut
  }

  // --- what the matchers look for.  Bound here rather than compiled in, the
  // --- way IsoTpRx::begin binds its addresses, so the host suite can drive
  // --- known ids and the sketch can name the real ones in one place.
  void setArmFrame(uint32_t id, const uint8_t *want, const uint8_t *mask, uint8_t n) {
    _bind(_arm, id, want, mask, n);
  }
  void setCancelFrame(uint32_t id, const uint8_t *want, const uint8_t *mask, uint8_t n) {
    _bind(_cancel, id, want, mask, n);
  }
  // Ignition is a bit in a status frame: on when (data[byteIndex] & onMask).
  void setIgnitionFrame(uint32_t id, uint8_t byteIndex, uint8_t onMask) {
    _ignId   = id;
    _ignByte = byteIndex;
    _ignMask = onMask;
  }

  // --- the three predicates the specification names -----------------------

  // TODO: real frame id / payload after bus logging.  Inert until setArmFrame().
  bool checkArmSequence(const CanFrame &frame) const {
    return canFrameIs(frame, _arm.id, _arm.want, _arm.mask, _arm.len);
  }

  // TODO: as above.
  bool checkCancelSequence(const CanFrame &frame) const {
    return canFrameIs(frame, _cancel.id, _cancel.want, _cancel.mask, _cancel.len);
  }

  // TODO: real frame id to be determined from bus logging.
  // True when *this frame* says the key is on.  A frame that is not the
  // ignition frame is not evidence either way and answers false; feed() checks
  // the id before it asks, so "false" never means "off" by accident.
  bool isIgnitionOn(const CanFrame &frame) const {
    if (frame.id != _ignId || _ignId == RESET_FRAME_UNSET) return false;
    if (_ignByte >= frame.dlc) return false;
    return (frame.data[_ignByte] & _ignMask) != 0;
  }

  // --- hot path -----------------------------------------------------------

  /*
     Decide, do not commit.  Returns true when the frame was one of ours, which
     is diagnostic only -- unlike IsoTpRx::feed nothing downstream should stop
     on it, because a frame can be both an ignition status and something the
     transport wants.
  */
  bool feed(const CanFrame &frame) {
    uint32_t now = millis();

    if (_ignId != RESET_FRAME_UNSET && frame.id == _ignId) {
      _observeIgnition(isIgnitionOn(frame));
      return true;
    }

    // Stage 1 is gated on a *known* off.  Unknown is not off.
    if (_ign != IgnOff) return false;

    if (checkArmSequence(frame)) {
      if (_armPresses.bump(now, RESET_PRESS_COUNT, RESET_PRESS_WINDOW_MS)) {
        // Idempotent by state, not by toggle: arming while armed changes
        // nothing and, more to the point, requests no flash write.
        if (!_armed) { _armed = true; _event = Armed; }
      }
      return true;
    }

    if (checkCancelSequence(frame)) {
      if (_cancelPresses.bump(now, RESET_PRESS_COUNT, RESET_PRESS_WINDOW_MS)) {
        if (_armed) { _armed = false; _event = Cancelled; }
      }
      return true;
    }

    return false;
  }

  // --- cool path ----------------------------------------------------------

  // Commits whatever feed() decided and reports it once.  Safe to call every
  // pass through loop(): it writes only on the pass that has something to say.
  Event poll() {
    Event e = _event;
    if (e == None) return None;
    _event = None;

    if (_store) _store->setArmed(_armed);
    return e;
  }

  bool     armed()      const { return _armed; }
  Ignition ignition()   const { return _ign; }
  bool     ignitionOn() const { return _ign == IgnOn; }
  uint8_t  armPresses()    const { return _armPresses.count(); }
  uint8_t  cancelPresses() const { return _cancelPresses.count(); }

private:
  struct Match {
    uint32_t id = RESET_FRAME_UNSET;
    uint8_t  want[8] = { 0 };
    uint8_t  mask[8] = { 0 };
    uint8_t  len = 0;
  };

  static void _bind(Match &m, uint32_t id, const uint8_t *want,
                    const uint8_t *mask, uint8_t n) {
    if (n > 8) n = 8;
    m.id  = id;
    m.len = n;
    for (uint8_t i = 0; i < 8; i++) {
      m.want[i] = (i < n && want) ? want[i] : 0;
      m.mask[i] = (i < n) ? (mask ? mask[i] : 0xFF) : 0;
    }
  }

  /*
     Believe an ignition state only after RESET_IGNITION_CONFIRM frames agree,
     then fire the edge.

     unknown -> on counts as a firing edge.  The arm sequence can only have been
     performed with the car parked, so a board that boots with the key already
     turned -- a battery reconnect, a pulled fuse, a jump start -- must still
     spend an armed flag rather than swallow it and leave the owner locked out
     with no idea why nothing happened.
  */
  void _observeIgnition(bool on) {
    Ignition seen = on ? IgnOn : IgnOff;

    if (seen == _ign) { _pending = IgnUnknown; _pendingN = 0; return; }

    if (seen != _pending) { _pending = seen; _pendingN = 1; }
    else if (_pendingN < 0xFF)  { _pendingN++; }

    if (_pendingN < RESET_IGNITION_CONFIRM) return;

    Ignition was = _ign;
    _ign      = seen;
    _pending  = IgnUnknown;
    _pendingN = 0;

    if (_ign == IgnOn && was != IgnOn && _armed) {
      _armed = false;               // spent; the next ignition-on does nothing
      _event = Reset;
    }
    if (_ign == IgnOff) {           // a fresh arm window opens
      _armPresses.reset();
      _cancelPresses.reset();
    }
  }

  Store   *_store = nullptr;
  bool     _armed = false;
  Event    _event = None;

  Match    _arm;
  Match    _cancel;

  uint32_t _ignId   = RESET_FRAME_UNSET;
  uint8_t  _ignByte = 0;
  uint8_t  _ignMask = 0;

  Ignition _ign      = IgnUnknown;
  Ignition _pending  = IgnUnknown;
  uint8_t  _pendingN = 0;

  PressCounter _armPresses;
  PressCounter _cancelPresses;
};

#endif
