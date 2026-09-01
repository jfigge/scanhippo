/*
   CanFrame.h -- one CAN frame, as a value.

   The rest of this project passes frames as three loose values -- an id, a
   length and an 8-byte buffer -- because that is the shape `readMsgBuf` hands
   back and the shape `IsoTpRx::feed` wants.  For a transport layer that is the
   right call: it copies nothing.

   The reset trigger is different.  Its matchers are predicates over a *whole*
   frame, they are written as placeholders to be filled in from a bus capture
   months from now, and there will be several of them.  Threading (id, data,
   dlc) through every one of those signatures is where an argument eventually
   gets transposed, and a transposed argument in this particular feature erases
   somebody's bonds.  So the trigger takes a struct and the sketch builds one at
   the single point where frames enter.

   Deliberately free of <mcp_can.h>.  That is what lets ResetTrigger.h and its
   host test compile without the driver shim, and what will keep both of them
   standing when the MCP2515 is replaced.
*/

#ifndef CANOBD_CANFRAME_H
#define CANOBD_CANFRAME_H

#include <Arduino.h>

struct CanFrame {
  uint32_t id;
  uint8_t  dlc;
  uint8_t  data[8];
};

// Build one from what the driver actually returns.  `len` is clamped rather
// than trusted: a controller reporting DLC > 8 is a fault, not a long frame,
// and the copy has to stay inside the array either way.
inline CanFrame canFrameOf(uint32_t id, const uint8_t *d, uint8_t len) {
  CanFrame f;
  f.id  = id;
  f.dlc = (len > 8) ? 8 : len;
  for (uint8_t i = 0; i < 8; i++) f.data[i] = (i < f.dlc && d) ? d[i] : 0;
  return f;
}

/*
   Match an id and a masked payload prefix.

   `mask` selects the bits that must agree, so a matcher can name the two nibbles
   that carry a button code and ignore the rolling counter next to them -- which
   is what a real body-bus frame looks like.  A null mask compares every bit of
   the first `n` bytes.

   A frame shorter than the prefix never matches.  Reading past `dlc` would be
   reading whatever the last frame left in the buffer, and on a bus that is
   mostly other people's traffic that is a match waiting to happen.
*/
inline bool canFrameIs(const CanFrame &f, uint32_t id, const uint8_t *want,
                       const uint8_t *mask, uint8_t n) {
  if (f.id != id || n > f.dlc) return false;
  for (uint8_t i = 0; i < n; i++) {
    uint8_t m = mask ? mask[i] : 0xFF;
    if ((uint8_t)(f.data[i] & m) != (uint8_t)(want[i] & m)) return false;
  }
  return true;
}

#endif
