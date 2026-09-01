/*
   Sniffer.h -- every ID on the bus, reported only when its payload moves.

   The app's sniffer grid is one row per CAN ID, updated in place.  The naive
   way to feed it is to forward every frame and let the app collapse them, and
   that does not survive contact with a car: a 500 kbit/s bus at half load is a
   few thousand frames a second, roughly 130 kB/s of text once formatted, into
   a BLE link that carries about 2 kB/s at a 100 ms connection interval.  The
   link would be three orders of magnitude short and the queue would grow
   without bound.

   So the collapsing happens here, at the only place with the whole picture:

     - ONE ENTRY PER ID.  A repeated frame with the same payload is counted and
       dropped.  The grid wants the *current* value of each ID, and a frame
       that changed nothing carries none.
     - EMIT ON CHANGE.  A row is queued when its payload or DLC differs from
       what was last sent, or when the ID is new.  A constant 10 ms heartbeat
       frame costs one line, ever.
     - RATE LIMITED, TWICE.  A minimum gap between any two lines caps the link,
       and a per-ID minimum gap stops one fast-changing ID owning the budget.
     - ROUND ROBIN.  The scan for the next line to send resumes after the one
       last sent rather than restarting at zero.  This is the part that makes
       the feature work: the whole point of the grid is to spot the *one* ID
       that answers a brake pedal, and a scan that always restarts at index 0
       would spend every line on whatever chatter happens to sit at the top of
       the table and starve it forever.

   WHAT THIS COSTS.  Sniffing needs the acceptance filters wide open, which
   removes the protection described in leader.ino: with two receive buffers and
   a saturated bus, frames *will* be dropped.  That is tolerable here and only
   here -- a dropped frame delays a row update, it does not corrupt one, and
   the next frame carrying that ID puts the row right.  It would not be
   tolerable for a transaction, which is why sniffing is a mode rather than
   something left on.

   feed() is pure by contract -- no printing, no allocation, no clock -- so it
   can be called from the receive drain where frames arrive faster than a print
   statement completes.  Everything with a cost happens in poll().  Same split
   as ResetTrigger.h, and for the same reason.

   Deliberately free of <mcp_can.h>: it takes a CanFrame, which is what lets
   the host suite exercise it without the driver shim.
*/

#ifndef CANOBD_SNIFFER_H
#define CANOBD_SNIFFER_H

#include <Arduino.h>
#include "CanFrame.h"

/*
   The wire format, defined here because the app parses it and one file has to
   own the shape.  It rides the ordinary console pipe, so it has to be
   distinguishable from console prose at a glance and from a one-character
   test in the app:

     !R                              reset -- drop every row, a session starts
     !<id> <dlc> <b0> .. <b(dlc-1)>  this ID now holds these bytes

   The ID is hex with no 0x and a minimum of three digits, so a standard
   identifier is always 0x000-0x7FF wide and an extended one simply runs
   longer.  Bytes are two hex digits each, and exactly `dlc` of them appear --
   padding out to eight would be inventing data the frame did not carry.
*/
#define SNIFF_PREFIX     '!'
#define SNIFF_RESET_LINE "!R"

// A car's powertrain bus carries a few dozen distinct IDs; body buses run to a
// hundred or so.  128 is comfortably past both at 24 bytes an entry (3 KB),
// which is nothing on an ESP32-S3 and would not fit on the ATmega followers --
// they have no use for this.
#ifndef SNIFF_MAX_IDS
#define SNIFF_MAX_IDS 128
#endif

// Rate limits, in milliseconds.  25 ms between lines is 40 lines/s: about
// 1.3 kB/s of text, which fits a 100 ms connection interval with room left for
// the console.  200 ms per ID is 5 Hz, which is faster than an eye reads a
// changing byte and slow enough that eight busy IDs do not fill the budget.
#ifndef SNIFF_LINE_GAP_MS
#define SNIFF_LINE_GAP_MS 25
#endif
#ifndef SNIFF_ID_GAP_MS
#define SNIFF_ID_GAP_MS 200
#endif

template <uint16_t CAP = SNIFF_MAX_IDS>
class Sniffer {
public:
  bool enabled() const { return _on; }

  /*
     Start or stop a session.  Both directions clear the table.

     Clearing on *stop* as well as on start is deliberate: the table is a
     picture of one car at one moment, and a session that resumes hours later
     against a table full of stale rows would report "no change" for IDs whose
     values had moved and moved back.  A session starts empty or not at all.
  */
  void enable(bool on) {
    _on     = on;
    _count  = 0;
    _cursor = 0;
    _frames = 0;
    _lines  = 0;
    _full   = 0;
    _tLine  = 0;
    _sent   = false;
  }

  /*
     Record a frame.  Cheap and silent by contract.

     The scan is linear over the IDs actually seen, not over CAP: a real bus
     settles at a few dozen, and the loop exits at `_count` rather than walking
     128 empty slots for every one of several thousand frames a second.
  */
  void feed(const CanFrame &f) {
    if (!_on) return;
    _frames++;

    for (uint16_t i = 0; i < _count; i++) {
      Entry &e = _e[i];
      if (e.id != f.id) continue;
      e.hits++;
      if (e.dlc != f.dlc || memcmp(e.data, f.data, 8) != 0) {
        e.dlc = f.dlc;
        memcpy(e.data, f.data, 8);
        e.dirty = true;
      }
      return;
    }

    if (_count >= CAP) { _full++; return; }

    Entry &e = _e[_count++];
    e.id    = f.id;
    e.dlc   = f.dlc;
    memcpy(e.data, f.data, 8);
    e.dirty = true;
    e.ever  = false;          // never emitted, so it jumps the per-ID gap
    e.tEmit = 0;
    e.hits  = 1;
  }

  /*
     Send at most one line.

     One per call rather than a burst: the two gaps below would reject the
     second one anyway, since neither the clock nor anything else moves between
     two iterations of the same loop pass.  Saying so in the control flow is
     cheaper than a loop that can only ever run once.
  */
  void poll(Print &out) {
    if (!_on || _count == 0) return;

    const uint32_t now = millis();
    if (_sent && (uint32_t)(now - _tLine) < SNIFF_LINE_GAP_MS) return;

    for (uint16_t k = 1; k <= _count; k++) {
      Entry &e = _e[(uint16_t)((_cursor + k) % _count)];
      if (!e.dirty) continue;
      if (e.ever && (uint32_t)(now - e.tEmit) < SNIFF_ID_GAP_MS) continue;

      _emit(out, e);
      e.dirty = false;
      e.ever  = true;
      e.tEmit = now;
      _cursor = (uint16_t)((_cursor + k) % _count);
      _tLine  = now;
      _sent   = true;
      _lines++;
      return;
    }
  }

  void report(Print &out) {
    char b[80];
    snprintf(b, sizeof b, "sniffer %s\r\n", _on ? "on" : "off");
    out.print(b);
    snprintf(b, sizeof b, "  ids           %u of %u%s\r\n",
             (unsigned)_count, (unsigned)CAP, _full ? "  (TABLE FULL)" : "");
    out.print(b);
    snprintf(b, sizeof b, "  frames seen   %lu\r\n", (unsigned long)_frames);
    out.print(b);
    snprintf(b, sizeof b, "  lines sent    %lu\r\n", (unsigned long)_lines);
    out.print(b);
    snprintf(b, sizeof b, "  ids not filed %lu (arrived after the table was full)\r\n",
             (unsigned long)_full);
    out.print(b);
    snprintf(b, sizeof b, "  rate caps     %u ms between lines, %u ms per id\r\n",
             (unsigned)SNIFF_LINE_GAP_MS, (unsigned)SNIFF_ID_GAP_MS);
    out.print(b);
  }

  uint16_t ids()    const { return _count; }
  uint32_t frames() const { return _frames; }
  uint32_t lines()  const { return _lines; }
  uint32_t missed() const { return _full; }

private:
  struct Entry {
    uint32_t id;
    uint32_t tEmit;
    uint32_t hits;
    uint8_t  data[8];
    uint8_t  dlc;
    bool     dirty;
    bool     ever;
  };

  /*
     One buffer, one print.

     Not a print per field: BleConsole flushes on a newline or a full packet, so
     formatting straight into the Print would let a packet boundary fall in the
     middle of a row and hand the app half a line to parse.

     The worst case is 38 characters -- '!' + eight hex digits of an extended
     identifier + a space + the DLC + eight " XX" + CRLF + NUL -- so 48 is
     comfortable, and `left` keeps that a fact rather than an assumption.
  */
  static void _emit(Print &out, const Entry &e) {
    char   b[48];
    size_t n = (size_t)snprintf(b, sizeof b, "%c%03lX %u", SNIFF_PREFIX,
                                (unsigned long)e.id, (unsigned)e.dlc);
    if (n >= sizeof b) return;                     // cannot happen; not assumed

    for (uint8_t i = 0; i < e.dlc && i < 8; i++) {
      if (sizeof b - n < 4 + 3) break;             // " XX" plus "\r\n\0"
      n += (size_t)snprintf(b + n, sizeof b - n, " %02X", e.data[i]);
    }
    snprintf(b + n, sizeof b - n, "\r\n");
    out.print(b);
  }

  Entry    _e[CAP];
  uint16_t _count  = 0;
  uint16_t _cursor = 0;
  uint32_t _frames = 0;
  uint32_t _lines  = 0;
  uint32_t _full   = 0;
  uint32_t _tLine  = 0;
  bool     _sent   = false;      // has any line gone out this session
  bool     _on     = false;
};

#endif
