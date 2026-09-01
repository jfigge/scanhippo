/*
   leader_sleep_types.h -- types the sketch needs before its own prototypes.

   Same reason leader_types.h exists next door.  The Arduino build generates a
   prototype for every function in a .ino and inserts them near the top of the
   file, ahead of anything the sketch itself declares -- so `fell(Trigger &)`
   produces a prototype naming a type the compiler has not seen, and a file
   that is perfectly valid read top to bottom fails to build.

   Includes are processed before the insertion point, so a header is the fix.
   Anything a function signature mentions belongs here.
*/

#ifndef LEADER_SLEEP_TYPES_H
#define LEADER_SLEEP_TYPES_H

#include <Arduino.h>

/*
   Debounced falling-edge detector state, one per trigger pin.

   Edge, not level, and deliberately.  "D7 goes low" is an instruction to
   sleep once, so a jumper left in place must not re-arm: on a level test the
   board would drop straight back into sleep the instant D3 released it, and
   D3 would be useless while the jumper stayed fitted.

   `armed` is what enforces that.  It starts false and is only set once the
   pin has been seen stable high, so a trigger already grounded at power-up is
   ignored until it is lifted -- no surprise sleep two milliseconds into boot
   on a board that was stored with a jumper on it.
*/
struct Trigger {
  uint8_t       pin;
  uint8_t       lastRead;
  uint8_t       stable;
  unsigned long tChange;
  bool          armed;
};

#endif
