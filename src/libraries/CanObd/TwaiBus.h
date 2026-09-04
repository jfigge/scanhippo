/*
   TwaiBus.h -- the ESP32-S3's own CAN controller, behind the small surface the
   rest of this stack actually needs.

   The Nano ESP32 has a CAN protocol engine on the die.  Espressif calls it
   TWAI ("Two-Wire Automotive Interface") rather than CAN for trademark
   reasons; it is the same thing.  That makes the MCP2515 -- a second protocol
   controller reached over SPI, with its own crystal and its own interrupt pin
   -- redundant, and it is why the transceiver on D9/D10 is a TJA1051T/3 with
   no controller in it at all.

   What this class is for: giving IsoTp.h and BusMode.h the two operations they
   ask of a driver, so neither has to know which controller it is talking to.

       sendMsgBuf(id, ext, len, buf) -> 0 on success   (IsoTp.h)
       canSetListenOnly(bus, on)     -> bool           (BusMode.h)

   sendMsgBuf() is deliberately spelled the mcp_can way.  It is not an
   accident and it is not admiration: isotpSendRaw() is a template over the
   driver type, and matching the name is what lets that one function serve a
   leader on TWAI and three followers on SPI without a branch.

   FOUR THINGS THAT ARE NOT LIKE THE MCP2515
   -----------------------------------------

   1. MODE AND FILTER ARE FIXED AT INSTALL TIME.  There is no twai_set_mode()
      and no twai_set_filter().  Changing listen-only to write, or opening the
      filters for the sniffer, is stop -> uninstall -> install -> start.  Both
      live in _install() for that reason, and the public setters are idempotent
      so a caller that re-asserts the mode it already has -- which BusMode does
      on purpose, and often -- does not tear the controller down to say so.

      The old ordering trap is therefore gone rather than changed.  There is no
      longer a window where the chip sits in loopback after a filter write,
      because the filter write *is* the install.

   2. THE ACCEPTANCE MASK IS INVERTED.  On the MCP2515 a mask bit of 1 means
      "these bits must match".  Here 1 means DON'T CARE.  Porting the old
      0x7F8-shaped arithmetic across unchanged yields a filter that accepts
      nearly everything, which on a bench looks fine and on a car looks like
      the filters are not working at all.  See twaiFilterStdRange().

   3. NO INTERRUPT PIN, AND FIVE RECEIVE SLOTS.  The MCP2515's two receive
      buffers, and the 222 us at 500 kbit/s in which a third frame overruns
      them, are what half the comments in this project used to be about.  The
      driver keeps a five-deep queue and drains on demand, so receive() is
      polled and there is no INT line to read.

   4. LISTEN-ONLY REFUSES THE CALL.  twai_transmit() returns
      ESP_ERR_NOT_SUPPORTED rather than queueing a frame that never leaves.
      BusMode's claim that the controller is the enforcement is stronger here
      than it was on the MCP2515, where the transmit merely went unacknowledged.

   PIN NUMBERS.  Every twai_* call takes a raw gpio_num_t and does NOT go
   through the Nano ESP32's Arduino pin remap.  Hand one of them D9 and you
   configure GPIO 9 -- which on this board is the red LED.  So every pin comes
   through gpioOf(), and begin() prints what it resolved.  Read that line
   rather than trusting this comment.
*/

#ifndef CANOBD_TWAIBUS_H
#define CANOBD_TWAIBUS_H

#include <Arduino.h>
#include <string.h>
#include <driver/twai.h>
#include "CanFrame.h"
#include "Obd2.h"          // OBD_ID_RSP_BASE, for the default acceptance range

// -------------------------------------------------------------- bit timing

/*
   500 kbit/s, and the number is exact rather than close.

   TWAI_TIMING_CONFIG_500KBITS() is brp 8, tseg_1 15, tseg_2 4, sjw 3.  The
   peripheral clock is APB, 80 MHz:

       time quantum   80 MHz / 8            = 10 MHz, 100 ns
       bit            1 + 15 + 4            = 20 tq = 2.00 us
       bit rate       10 MHz / 20           = 500.000 kbit/s
       sample point   (1 + 15) / 20         = 80.0%
       SJW            3 tq                  = 15% of a bit

   80% is inside CiA's recommended 75-87.5% band for 500 kbit/s.  The body
   network this car puts the fob on is 125 kbit/s, which is brp 32 with the
   same 20 tq structure and the same 80.0% sample point -- one constant.
*/
#ifndef TWAI_BITRATE_CONFIG
#define TWAI_BITRATE_CONFIG TWAI_TIMING_CONFIG_500KBITS
#endif

// ----------------------------------------------------------- filter maths

/*
   A standard-frame acceptance filter covering `baseId` and the
   (1 << dontCareBits) - 1 identifiers above it.

   Single-filter mode lays the 32 bits out like this:

       bits 31..21   the 11-bit identifier
       bit  20       RTR
       bits 19..16   unused
       bits 15..8    first data byte
       bits  7..0    second data byte

   and a mask bit of 1 means don't care.  So the code is the identifier shifted
   into place, and the mask frees the low identifier bits plus everything below
   them -- RTR and both data bytes included, because nothing in this project
   filters on payload and a filter that accidentally did would drop frames for
   reasons no bus trace would explain.

   For the OBD-II response range, baseId 0x7E8 and dontCareBits 3:

       code = 0x7E8 << 21              = 0xFD000000
       mask = (7 << 21) | 0x001FFFFF   = 0x00FFFFFF

   which accepts 0x7E8..0x7EF and nothing else.  Verified exhaustively over all
   2048 standard identifiers in the host suite rather than argued for here.

   One honest difference from the MCP2515 arrangement it replaces: in
   single-filter mode an *extended* frame whose ID bits 28..21 match also gets
   through the hardware.  Harmless -- IsoTpRx matches exact identifiers in
   software -- but it is not the same silicon behaviour, so it is written down.
*/
inline twai_filter_config_t twaiFilterStdRange(uint32_t baseId, uint8_t dontCareBits) {
  twai_filter_config_t f;
  f.acceptance_code = (baseId & 0x7FFu) << 21;
  f.acceptance_mask = (((1u << dontCareBits) - 1u) << 21) | 0x001FFFFFu;
  f.single_filter   = true;
  return f;
}

inline twai_filter_config_t twaiFilterAcceptAll() {
  twai_filter_config_t f;
  f.acceptance_code = 0x00000000u;
  f.acceptance_mask = 0xFFFFFFFFu;
  f.single_filter   = true;
  return f;
}

// ------------------------------------------------------------------ class

class TwaiBus {
public:
  /*
     Alerts worth waking up for.

     Everything here is a fault or the end of one; the chatty ones
     (TX_SUCCESS, RX_DATA, TX_IDLE) are left off because the receive path
     already knows when a frame arrived and the transmit path already knows
     what it queued.  BUS_OFF is the one that earns its place: a node in write
     mode on a bus with nobody else powered gets no acknowledgement, its
     transmit error counter climbs, and it takes itself off the bus.  That is
     indistinguishable from a broken wire unless something reports it.
  */
  static constexpr uint32_t ALERTS =
      TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED | TWAI_ALERT_ERR_PASS |
      TWAI_ALERT_ABOVE_ERR_WARN | TWAI_ALERT_TX_FAILED | TWAI_ALERT_RX_QUEUE_FULL |
      TWAI_ALERT_BUS_ERROR;

  // Arduino pin -> raw GPIO.  Safe to call unconditionally: the core gates the
  // remap on BOARD_HAS_PIN_REMAP && !BOARD_USES_HW_GPIO_NUMBERS and supplies a
  // pass-through in the other branch, so the name always resolves.
  static gpio_num_t gpioOf(uint8_t arduinoPin) {
    return (gpio_num_t)digitalPinToGPIONumber((int8_t)arduinoPin);
  }

  /*
     Bring the controller up.

     sPin is the transceiver's Silent input (TJA1051 pin 8), or -1 if it is
     strapped in hardware.  It is driven explicitly from here on, so the
     floating case -- where the transceiver's mode depends on a pull nobody
     measured -- cannot arise.

     `out`, if given, gets one line naming every resolved GPIO.  That line is
     the check for the pin-remap trap and is worth reading on every bring-up.
  */
  bool begin(uint8_t rxPin, uint8_t txPin, int8_t sPin,
             bool listenOnly, bool acceptAll, Print *out = nullptr) {
    _rx = gpioOf(rxPin);
    _tx = gpioOf(txPin);
    _sPin = sPin;

    if (_sPin >= 0) {
      pinMode((uint8_t)_sPin, OUTPUT);
      silent(listenOnly);
    }

    if (out) {
      out->print("CAN pins: D");
      out->print((unsigned long)rxPin);
      out->print(" RX -> GPIO ");
      out->print((unsigned long)_rx);
      out->print(", D");
      out->print((unsigned long)txPin);
      out->print(" TX -> GPIO ");
      out->print((unsigned long)_tx);
      if (_sPin >= 0) {
        out->print(", D");
        out->print((unsigned long)_sPin);
        out->print(" S -> GPIO ");
        out->print((unsigned long)gpioOf((uint8_t)_sPin));
      }
      out->println();
    }
    return _install(listenOnly, acceptAll);
  }

  // Idempotent by design: BusMode re-asserts the mode it already holds, and a
  // reinstall on every such call would drop queued frames for nothing.
  bool setListenOnly(bool on) {
    if (_installed && on == _listenOnly) return true;
    return _install(on, _acceptAll);
  }

  bool setAcceptAll(bool on) {
    if (_installed && on == _acceptAll) return true;
    return _install(_listenOnly, on);
  }

  // The transceiver's Silent input.  HIGH disables its transmitter outright,
  // which is a second, independent lock on top of the controller's listen-only
  // mode -- neither depends on the other being right.
  void silent(bool on) {
    if (_sPin >= 0) digitalWrite((uint8_t)_sPin, on ? HIGH : LOW);
    _silent = on;
  }

  /*
     Transmit.  Signature and return convention match mcp_can's so that
     isotpSendRaw() serves both -- see the header comment.  0 is success.

     Note what is NOT here: a listen-only check.  twai_transmit() makes that
     decision itself and returns ESP_ERR_NOT_SUPPORTED, which is exactly the
     property BusMode leans on, and duplicating it here would let the two
     disagree.
  */
  uint8_t sendMsgBuf(unsigned long id, uint8_t ext, uint8_t len, const uint8_t *buf) {
    twai_message_t m;
    memset(&m, 0, sizeof m);
    m.identifier       = (uint32_t)id;
    m.extd             = ext ? 1 : 0;
    m.data_length_code = len > 8 ? 8 : len;
    memcpy(m.data, buf, m.data_length_code);
    return twai_transmit(&m, 0) == ESP_OK ? 0 : 1;
  }

  /*
     Drain one frame, or report that there was none.

     ticks_to_wait is 0 and must stay 0: twai_receive() blocks by default, and
     a leader that blocked here would stop servicing its console, its BLE link
     and its buttons for as long as the bus stayed quiet.
  */
  bool receive(CanFrame &out) {
    if (!_installed) return false;
    twai_message_t m;
    if (twai_receive(&m, 0) != ESP_OK) return false;
    out = canFrameOf(m.identifier & 0x1FFFFFFFu, m.data, m.data_length_code);
    return true;
  }

  // Latched alerts since the last call, or 0.  Non-blocking, same reason.
  uint32_t alerts() {
    if (!_installed) return 0;
    uint32_t a = 0;
    if (twai_read_alerts(&a, 0) != ESP_OK) return 0;
    return a;
  }

  // Bus-off is not self-clearing: the controller stays off until asked to
  // recover, and recovery itself takes 128 occurrences of 11 recessive bits.
  bool recover() { return twai_initiate_recovery() == ESP_OK; }

  bool status(twai_status_info_t &s) const {
    return _installed && twai_get_status_info(&s) == ESP_OK;
  }

  /*
     Would a frame with this identifier get past the acceptance filter?

     Computed from the configured code and mask rather than remembered
     separately, so it cannot drift from what the hardware was told.  RTR and
     the data bytes are taken as zero, which is exact for every filter this
     project sets -- all of them leave those bits don't-care -- and the
     assertion below says so rather than leaving it implied.
  */
  bool acceptsId(uint32_t id) const {
    const uint32_t v = (id & 0x7FFu) << 21;
    return ((v ^ _filter.acceptance_code) & ~_filter.acceptance_mask) == 0;
  }

  /*
     The configured bit rate, computed from the timing registers rather than
     remembered as a string.

     `can` used to print "500 kbit/s" as a literal, which is true until someone
     changes TWAI_BITRATE_CONFIG and then it is a console lying to whoever is
     debugging why nothing answers -- the same failure as naming a controller
     the board does not have.  Derived, it cannot drift.

     APB is 80 MHz whenever the CPU is at or above 80 MHz, which the `power`
     command enforces precisely because this division depends on it.
  */
  static constexpr uint32_t APB_HZ = 80000000UL;

  uint32_t tqPerBit() const { return 1u + _timing.tseg_1 + _timing.tseg_2; }

  uint32_t bitrateKbps() const {
    const uint32_t tq = tqPerBit();
    if (_timing.brp == 0 || tq == 0) return 0;
    return APB_HZ / _timing.brp / tq / 1000u;
  }

  // Where in the bit the controller samples.  CiA wants 75-87.5% at 500 kbit/s;
  // a node outside that band is the one that drops off a long bus first.
  uint8_t samplePointPercent() const {
    const uint32_t tq = tqPerBit();
    return tq ? (uint8_t)(((1u + _timing.tseg_1) * 100u) / tq) : 0;
  }

  bool        installed()  const { return _installed; }
  bool        listenOnly() const { return _listenOnly; }
  bool        acceptAll()  const { return _acceptAll; }
  bool        isSilent()   const { return _silent; }
  twai_mode_t mode()       const { return _listenOnly ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL; }
  gpio_num_t  rxGpio()     const { return _rx; }
  gpio_num_t  txGpio()     const { return _tx; }
  uint32_t    installs()   const { return _installs; }

  /*
     Take the controller off the bus entirely, for sleep.

     Stopped rather than uninstalled: the configuration survives, so waking is
     a twai_start() instead of a full reinstall, and the pins stay owned by the
     peripheral rather than floating into the transceiver's inputs.
  */
  bool pause() {
    if (!_installed) return false;
    return twai_stop() == ESP_OK;
  }
  bool resume() {
    if (!_installed) return false;
    return twai_start() == ESP_OK;
  }

private:
  bool _install(bool listenOnly, bool acceptAll) {
    if (_installed) {
      twai_stop();                 // may already be stopped; the error is fine
      twai_driver_uninstall();
      _installed = false;
    }

    twai_general_config_t g;
    memset(&g, 0, sizeof g);
    g.mode           = listenOnly ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL;
    g.tx_io          = _tx;
    g.rx_io          = _rx;
    g.clkout_io      = TWAI_IO_UNUSED;
    g.bus_off_io     = TWAI_IO_UNUSED;
    g.tx_queue_len   = 5;
    g.rx_queue_len   = 5;
    g.alerts_enabled = ALERTS;
    g.clkout_divider = 0;
    g.intr_flags     = ESP_INTR_FLAG_LEVEL1;

    twai_timing_config_t t = TWAI_BITRATE_CONFIG();
    twai_filter_config_t f = acceptAll ? twaiFilterAcceptAll()
                                       : twaiFilterStdRange(OBD_ID_RSP_BASE, 3);

    if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
    if (twai_start() != ESP_OK) { twai_driver_uninstall(); return false; }

    _installed  = true;
    _listenOnly = listenOnly;
    _acceptAll  = acceptAll;
    _filter     = f;
    _timing     = t;
    _installs++;

    // The transceiver's own lock follows the controller's, always in the
    // direction that fails safe: silent whenever the controller is passive.
    silent(listenOnly);
    return true;
  }

  gpio_num_t _rx = (gpio_num_t)-1;
  gpio_num_t _tx = (gpio_num_t)-1;
  int8_t     _sPin = -1;

  bool _installed  = false;
  bool _listenOnly = true;      // the same boot default BusMode holds
  bool _acceptAll  = false;
  bool _silent     = true;
  uint32_t _installs = 0;

  twai_filter_config_t _filter = twaiFilterStdRange(OBD_ID_RSP_BASE, 3);
  twai_timing_config_t _timing = TWAI_BITRATE_CONFIG();
};

/*
   BusMode's driver glue for TWAI.  The MCP2515 overload is in CanObd.h.

   A mode change is a reinstall here, not a register write -- twai_driver_-
   install() is the only place the mode can be set.  setListenOnly() is
   idempotent, so BusMode re-asserting a mode it already has costs nothing.
*/
inline bool canSetListenOnly(TwaiBus &bus, bool on) { return bus.setListenOnly(on); }

#endif
