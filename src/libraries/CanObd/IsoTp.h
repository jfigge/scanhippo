/*
   IsoTp.h -- ISO 15765-2 transport over 11-bit CAN, sized for a Nano.

   OBD-II requests always fit one frame, and OBD-II responses often do not:
   a VIN is 20 bytes and a three-DTC list is 8, both past the 7-byte ceiling
   of a single CAN frame.  This is the segmentation layer that carries them.

   The split of work is deliberately asymmetric, because the two roles are:

     tester (leader)  sends single frames only, reassembles multi-frame
                      replies from up to 8 ECUs *at once* -> IsoTpRx
     ECU (follower)   receives single frames only, sends multi-frame
                      replies and obeys the tester's flow control -> IsoTpTx

   So a follower never pays for reassembly and the ATmega stays small.

   Frame layout, first byte (PCI):
     0x0L                 Single Frame,      L = 1..7 data bytes follow
     0x1L LL              First Frame,       0xLLL = total length, 6 bytes follow
     0x2S                 Consecutive Frame, S = sequence 1..15 wrapping to 0
     0x3F BS STmin        Flow Control,      F = 0 clear-to-send, 1 wait, 2 overflow
*/

#ifndef CANOBD_ISOTP_H
#define CANOBD_ISOTP_H

#include <Arduino.h>

/*
   No driver include, and no driver type in any signature below.

   This layer needs exactly one thing from a controller -- put these eight
   bytes on the wire under this id -- and it is the only part of the stack the
   leader and the followers still share now that the leader is on the ESP32's
   own TWAI peripheral while the followers remain MCP2515 parts.

   So the driver is a template parameter, resolved at the call site.  Same
   shape as ResetTrigger<Store> and Sniffer<CAP> elsewhere in this library, and
   it matters more here than style usually does: the alternative, a virtual
   base with two implementations, would put a vtable and an indirect call into
   the transmit path of an ATmega328P with 2 kB of SRAM.

   Deduction does the work.  follower1.ino, follower2.ino and simulator.ino
   pass the same driver object they always did and needed no edit for this
   change -- which is the property worth preserving, not the templating.
*/

// ---------------------------------------------------------------- constants

#define ISOTP_PCI_MASK 0xF0
#define ISOTP_PCI_SF   0x00
#define ISOTP_PCI_FF   0x10
#define ISOTP_PCI_CF   0x20
#define ISOTP_PCI_FC   0x30

#define ISOTP_FS_CTS      0x00
#define ISOTP_FS_WAIT     0x01
#define ISOTP_FS_OVERFLOW 0x02

// ISO 15765-2 network layer timers, milliseconds.
//   N_Bs  a sender waiting for the Flow Control that lets it continue
//   N_Cr  a receiver waiting for the next Consecutive Frame
#define ISOTP_N_BS_MS 1000
#define ISOTP_N_CR_MS 1000

// ISO 15765-4 requires every OBD frame to be DLC 8; it does not mandate what
// the unused bytes hold.  0x00 is the common choice, 0x55 and 0xAA also occur.
#ifndef ISOTP_PAD_BYTE
#define ISOTP_PAD_BYTE 0x00
#endif

// STmin encoding (ISO 15765-2 table): 0x00..0x7F are milliseconds,
// 0xF1..0xF9 are 100..900 microseconds, everything else is reserved and
// a receiver of a reserved value must treat it as 0x7F -- the slowest legal
// rate -- rather than as an error.
inline uint32_t isotpStMinToMicros(uint8_t stMin) {
  if (stMin <= 0x7F)                  return (uint32_t)stMin * 1000UL;
  if (stMin >= 0xF1 && stMin <= 0xF9) return (uint32_t)(stMin - 0xF0) * 100UL;
  return 127000UL;
}

/*
   Every frame this layer emits is padded to 8 bytes.

   The success test is `== 0` rather than `== CAN_OK` so this header no longer
   needs <mcp_can.h>.  Both drivers agree on the value: mcp_can defines CAN_OK
   as 0, and TwaiBus::sendMsgBuf returns 0 for the same reason -- it exists to
   satisfy this one call.
*/
template <class Driver>
inline bool isotpSendRaw(Driver &can, uint32_t id, const uint8_t *d, uint8_t n) {
  uint8_t f[8];
  for (uint8_t i = 0; i < 8; i++) f[i] = (i < n) ? d[i] : (uint8_t)ISOTP_PAD_BYTE;
  return can.sendMsgBuf(id, 0, 8, f) == 0;
}

// ---------------------------------------------------------------- receiver

/*
   One reassembly channel.  The tester needs one of these *per responding ECU*:
   a broadcast on 0x7DF can put two interleaved multi-frame replies on the wire
   at once, and a single shared buffer would splice them into garbage.
*/
template <uint16_t CAP>
class IsoTpRx {
public:
  enum Status : uint8_t { Idle = 0, Assembling, Complete, Aborted };

  void begin(uint32_t rxId, uint32_t fcTxId) {
    _rxId  = rxId;
    _fcId  = fcTxId;
    reset();
  }

  void reset() {
    _status = Idle;
    _total  = 0;
    _got    = 0;
    _seq    = 0;
  }

  uint32_t       rxId()   const { return _rxId; }
  Status         status() const { return _status; }
  bool           ready()  const { return _status == Complete; }
  const uint8_t *data()   const { return _buf; }
  uint16_t       length() const { return _got; }

  // Flow control this receiver advertises.  Block size 0 means "send the whole
  // thing, do not wait for me again"; STmin 0 means "no minimum gap".  Both are
  // what a real scan tool asks for -- see the note in leader.ino about when a
  // slow receiver must ask for something gentler.
  uint8_t fcBlockSize = 0;
  uint8_t fcStMin     = 0;

  /*
     Passive mode: reassemble nothing that would require us to speak.

     A receiver is not a silent role.  Every multi-frame transfer is paced by
     Flow Control frames *this* end sends, so a channel left running while the
     node is in listen-only would try to transmit -- and the whole promise of
     listen-only is that it does not.  The controller refuses it anyway, which
     means the sender sits waiting out N_Bs for a clear-to-send that can never
     arrive, and we sit holding a transfer that can never complete.

     Single frames still work, because they need no answer.  That is the useful
     half: a passive node can read anything that fits in seven bytes, including
     another tool's traffic, and simply cannot follow a segmented reply.
  */
  bool silent = false;

  // Returns true when the frame belonged to this channel.
  template <class Driver>
  bool feed(Driver &can, uint32_t id, const uint8_t *d, uint8_t dlc) {
    if (id != _rxId || dlc < 1) return false;

    switch (d[0] & ISOTP_PCI_MASK) {
      case ISOTP_PCI_SF: {
        uint8_t n = d[0] & 0x0F;
        // A zero-length SF is the 15765-2:2016 escape to a longer form and
        // never appears in OBD-II; treat it as noise rather than guess.
        if (n == 0 || n > 7 || n + 1 > dlc || n > CAP) { _status = Aborted; return true; }
        memcpy(_buf, d + 1, n);
        _got    = n;
        _total  = n;
        _status = Complete;
        return true;
      }

      case ISOTP_PCI_FF: {
        // Both exits from this branch send a frame -- clear-to-send, or the
        // overflow refusal.  Neither is available to a passive node, so the
        // transfer is abandoned before either can be reached.  Claimed rather
        // than ignored: the frame is ours by ID, and letting the next channel
        // look at it would only waste the comparison.
        if (silent) { reset(); return true; }
        if (dlc < 8) { _status = Aborted; return true; }
        uint16_t total = ((uint16_t)(d[0] & 0x0F) << 8) | d[1];
        // <= 7 would have been a single frame; 0 is the 32-bit-length escape.
        if (total <= 7) { _status = Aborted; return true; }
        if (total > CAP) {
          uint8_t fc[3] = { ISOTP_PCI_FC | ISOTP_FS_OVERFLOW, 0, 0 };
          isotpSendRaw(can, _fcId, fc, 3);
          _status = Aborted;
          return true;
        }
        memcpy(_buf, d + 2, 6);
        _total  = total;
        _got    = 6;
        _seq    = 1;
        _status = Assembling;
        _tLast  = millis();

        uint8_t fc[3] = { ISOTP_PCI_FC | ISOTP_FS_CTS, fcBlockSize, fcStMin };
        isotpSendRaw(can, _fcId, fc, 3);
        return true;
      }

      case ISOTP_PCI_CF: {
        if (_status != Assembling) return true;          // stray CF, drop it
        if ((d[0] & 0x0F) != _seq) { _status = Aborted; return true; }

        uint16_t want = _total - _got;
        if (want > 7) want = 7;
        if (want + 1 > dlc) { _status = Aborted; return true; }

        memcpy(_buf + _got, d + 1, want);
        _got  += want;
        _seq   = (uint8_t)((_seq + 1) & 0x0F);
        _tLast = millis();

        if (_got >= _total) _status = Complete;
        return true;
      }

      default:            // Flow control addressed to us: the tester never
        return true;      // segments a request, so there is nothing to resume.
    }
  }

  // Call every loop: enforces N_Cr so a truncated transfer fails instead of
  // wedging the channel forever.
  void poll() {
    if (_status == Assembling && (uint32_t)(millis() - _tLast) > ISOTP_N_CR_MS) {
      _status = Aborted;
    }
  }

  void consume() { reset(); }

private:
  uint32_t _rxId = 0, _fcId = 0, _tLast = 0;
  uint16_t _total = 0, _got = 0;
  uint8_t  _seq = 0;
  Status   _status = Idle;
  uint8_t  _buf[CAP];
};

// ---------------------------------------------------------------- sender

/*
   Non-blocking segmented transmit.  Non-blocking matters even on a mock ECU:
   a busy-wait through a VIN transfer is a window in which the node answers
   nothing else, and that is not how a real ECU behaves.
*/
template <uint16_t CAP>
class IsoTpTx {
public:
  enum Status : uint8_t { Idle = 0, WaitFC, Sending, Failed };

  void begin(uint32_t txId, uint32_t fcRxId) {
    _txId = txId;
    _fcId = fcRxId;
    _status = Idle;
  }

  bool busy() const { return _status == WaitFC || _status == Sending; }
  Status status() const { return _status; }

  // Queues a payload.  Single frames go out immediately; longer ones emit the
  // First Frame here and wait for the peer's Flow Control.
  template <class Driver>
  bool send(Driver &can, const uint8_t *payload, uint16_t len) {
    if (busy() || len == 0 || len > CAP) return false;

    if (len <= 7) {
      uint8_t f[8];
      f[0] = (uint8_t)(ISOTP_PCI_SF | len);
      memcpy(f + 1, payload, len);
      _status = Idle;
      return isotpSendRaw(can, _txId, f, len + 1);
    }

    memcpy(_buf, payload, len);
    _total = len;

    uint8_t f[8];
    f[0] = (uint8_t)(ISOTP_PCI_FF | ((len >> 8) & 0x0F));
    f[1] = (uint8_t)(len & 0xFF);
    memcpy(f + 2, _buf, 6);
    if (!isotpSendRaw(can, _txId, f, 8)) { _status = Failed; return false; }

    _sent     = 6;
    _seq      = 1;
    _inBlock  = 0;
    _status   = WaitFC;
    _tDeadline = millis() + ISOTP_N_BS_MS;
    return true;
  }

  // Hand it any frame arriving on the tester's ID; it picks out flow control.
  bool onFrame(uint32_t id, const uint8_t *d, uint8_t dlc) {
    if (id != _fcId || dlc < 1) return false;
    if ((d[0] & ISOTP_PCI_MASK) != ISOTP_PCI_FC) return false;
    if (_status != WaitFC) return true;
    if (dlc < 3) { _status = Failed; return true; }

    switch (d[0] & 0x0F) {
      case ISOTP_FS_CTS:
        _blockSize = d[1];
        _stMinUs   = isotpStMinToMicros(d[2]);
        _inBlock   = 0;
        _status    = Sending;
        _tNextUs   = micros();          // first CF may go out at once
        break;
      case ISOTP_FS_WAIT:
        _tDeadline = millis() + ISOTP_N_BS_MS;
        break;
      default:
        _status = Failed;               // overflow, or a reserved status
        break;
    }
    return true;
  }

  template <class Driver>
  void poll(Driver &can) {
    if (_status == WaitFC) {
      if ((int32_t)(millis() - _tDeadline) >= 0) _status = Failed;
      return;
    }
    if (_status != Sending) return;

    // Unsigned subtraction is rollover-safe, which matters: micros() wraps
    // every ~71 minutes on a 16 MHz AVR and a bench node runs far longer.
    if ((uint32_t)(micros() - _tNextUs) > 0x80000000UL) return;

    uint16_t n = _total - _sent;
    if (n > 7) n = 7;

    uint8_t f[8];
    f[0] = (uint8_t)(ISOTP_PCI_CF | _seq);
    memcpy(f + 1, _buf + _sent, n);
    if (!isotpSendRaw(can, _txId, f, n + 1)) { _status = Failed; return; }

    _sent   += n;
    _seq     = (uint8_t)((_seq + 1) & 0x0F);
    _inBlock++;
    _tNextUs = micros() + _stMinUs;

    if (_sent >= _total) {
      _status = Idle;
    } else if (_blockSize != 0 && _inBlock >= _blockSize) {
      _inBlock   = 0;
      _status    = WaitFC;
      _tDeadline = millis() + ISOTP_N_BS_MS;
    }
  }

private:
  uint32_t _txId = 0, _fcId = 0, _tDeadline = 0, _tNextUs = 0, _stMinUs = 0;
  uint16_t _total = 0, _sent = 0;
  uint8_t  _seq = 0, _blockSize = 0, _inBlock = 0;
  Status   _status = Idle;
  uint8_t  _buf[CAP];
};

#endif
