/*
   leader_types.h -- types the sketch needs before its own prototypes exist.

   The Arduino build generates a prototype for every function in a .ino and
   inserts them near the top of the file, ahead of anything the sketch itself
   declares.  So a function taking a type defined in the .ino body produces a
   prototype that names a type the compiler has not seen yet, and the build
   fails on a file that is valid C++ read top to bottom.

   Includes are processed before the insertion point, so a header is the fix.
   Anything a function signature mentions belongs here rather than in the .ino.
*/

#ifndef LEADER_TYPES_H
#define LEADER_TYPES_H

#include <Arduino.h>

/*
   Lamp state, per ECU.  Unknown is a real state rather than a stand-in for
   off: at power-up the leader has had no acknowledgement from anyone, so it
   genuinely does not know what the followers' LEDs are doing.
*/
enum LampState : uint8_t { LampUnknown = 0, LampOff, LampOn };

inline const char *lampName(LampState s) {
  return (s == LampOn) ? "on" : (s == LampOff) ? "off" : "unknown";
}

struct Button {
  uint8_t       pin;
  uint8_t       lastRead;
  uint8_t       stable;
  unsigned long tChange;
};

#endif
