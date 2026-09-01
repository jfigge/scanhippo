/*
   CanObd.h -- umbrella header for the bench OBD-II stack.

   Install by symlinking this folder into your Arduino libraries directory;
   src/tools/link-libraries.sh does it for you.  Then a sketch needs only:

       #include <CanObd.h>

   Obd2Pids.h is deliberately left out of the umbrella: it is tester-side
   decoding, and a follower has no use for the table.
*/

#ifndef CANOBD_H
#define CANOBD_H

#include "IsoTp.h"
#include "Obd2.h"

/*
   MCP2515 acceptance filters.

   This is the single most important call in the whole project once the leader
   leaves the bench, and the library makes it easy to get silently wrong in
   three separate ways:

     1. begin(MCP_ANY, ...) hard-disables masks and filters -- the library's
        own header says so next to the constant.  Filters only take effect if
        the controller was brought up with MCP_STDEXT.
     2. init_Mask/init_Filt do NOT take an 11-bit ID the way sendMsgBuf does.
        mcp2515_write_mf() reads the standard ID from bits 16..26, so every
        mask and filter has to be shifted left by 16.  Pass 0x7FF and you write
        a mask of zero, which accepts everything -- it looks fine on a
        three-node bench and drowns on a car.
     3. The low 16 bits of a standard-ID mask are not ignored.  The MCP2515
        reuses them to filter on the first two *data* bytes, so they must be
        left at zero unless you mean it.

   Both receive buffers must be constrained.  RXB0 has two filters, RXB1 has
   four, and an unconstrained RXB1 would accept the whole bus by itself.
   Rollover from RXB0 to RXB1 stays enabled, so RXB1 doubles as overflow depth.
*/
inline void canObdSetFilters(MCP_CAN &can, uint32_t mask, uint32_t f0, uint32_t f1) {
  can.init_Mask(0, 0, mask << 16);
  can.init_Filt(0, 0, f0   << 16);
  can.init_Filt(1, 0, f1   << 16);

  can.init_Mask(1, 0, mask << 16);
  can.init_Filt(2, 0, f0   << 16);
  can.init_Filt(3, 0, f1   << 16);
  can.init_Filt(4, 0, f0   << 16);
  can.init_Filt(5, 0, f1   << 16);
}

/*
   Open the filters completely: a mask of zero compares no bits, so every
   filter matches every frame and the whole bus reaches the controller.

   This is the exact opposite of what the arithmetic above exists to prevent,
   and it is correct for precisely one job -- sniffing, where the point is to
   see traffic this node was never addressed by.  Everything the comment above
   says about two receive buffers and a frame every 222-260 us still applies:
   with the filters open on a busy bus, frames *will* be dropped.  A sniffer
   survives that (the next frame carrying an ID puts its row right); a
   transaction does not, which is why this is a mode and not a default.

   Restore canObdSetFilters() the moment the sniffing stops.  And note that
   init_Mask/init_Filt walk the controller through CONFIG and back to whatever
   mode it last held, so whatever owns the bus mode has to re-assert it
   afterwards -- see BusMode::apply().
*/
inline void canObdAcceptAll(MCP_CAN &can) {
  canObdSetFilters(can, 0x000, 0x000, 0x000);
}

#endif
