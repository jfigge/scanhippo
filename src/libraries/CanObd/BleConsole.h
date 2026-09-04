/*
   BleConsole.h -- the leader's console, over BLE instead of USB.

   The leader already speaks a line-based command protocol and already sends
   everything it says through a single `Print *`.  So the phone link is not a
   new protocol: it is the same console with a different pipe, which means the
   serial monitor and the app are testing identical firmware paths.

   The pipe is the Nordic UART Service -- the de-facto standard for "a serial
   port over BLE".  Two characteristics, one each way:

     RX  6E400002  phone -> leader,  write
     TX  6E400003  leader -> phone,  notify

   Choosing NUS over a bespoke service costs a little efficiency (text rather
   than packed binary) and buys a lot during bring-up: any generic BLE terminal
   on any phone can drive the board, so a failure can be localised to the app or
   the firmware without guessing.  A packed service is the right move later,
   once the wire format stops changing.

   THIS MODULE NO LONGER OWNS THE STACK.  BleAccess.h does: it initialises
   NimBLEDevice, creates the one server, configures pairing, and owns
   advertising.  That is not tidiness.  The server has a single callbacks slot
   and advertising now has to follow a bond count -- so exactly one module can
   hold each of those, and it has to be the one enforcing the policy.  begin()
   therefore takes the server it is to attach to, and the old unconditional
   re-advertise on disconnect is gone: it was a straight lockdown bypass.

   WHY NIMBLE, AND THE ONE THING IT MOVED.  Under Bluedroid, both
   characteristics were ENC_MITM and the comment here said the permission on TX
   was inert -- read permissions are never consulted for a notification the
   server pushes, so the CCCD's *write* permission was the whole gate on the
   board-to-phone path.  NimBLE is the exact reverse, and porting the old
   reasoning across would have opened the hole it was written to close:

     - The CCCD cannot be created by hand at all (NimBLECharacteristic.cpp
       asserts on 0x2902) and the one NimBLE creates is registered with
       BLE_ATT_F_READ | BLE_ATT_F_WRITE -- no encryption, no authentication.
       ble_gatts_clt_cfg_access_locked() checks the flag bits and the length and
       nothing else, so an unauthenticated central *can* subscribe.
     - What stops it getting anything is notify() itself.  If the characteristic
       carries READ_ENC or READ_AUTHEN it looks up each subscriber's connection
       and skips any whose sec_state is not encrypted.

   So the flags on TX went from decorative to load-bearing, and subscribing
   stopped being the thing worth guarding.  Note also that the stack's own check
   is on `encrypted`, not `authenticated` -- MITM is required to pair here at
   all, so an encrypted-but-unauthenticated link should not exist, but flush()
   does not take the stack's word for it.

   ONE SESSION, SEVERAL CONNECTIONS.  All bonded phones may be connected at
   once, but the console is claimed by one of them.  The alternative needs a
   receive ring, a line buffer and an MTU per connection, plus a session tag
   threaded through every outf() in the sketch -- and it would still broadcast
   one phone's answers to the other.  So a second phone can connect, reconnect
   instantly and read the access state; its console writes are ignored and
   counted.

   Off ESP32 this compiles to a stub that is never connected and discards what
   it is given, so leader.ino needs no conditionals and the host test suite
   still builds the sketch.
*/

#ifndef CANOBD_BLECONSOLE_H
#define CANOBD_BLECONSOLE_H

#include <Arduino.h>

#define BLE_NUS_SERVICE "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_RX_CHAR "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_TX_CHAR "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"

// No connection owns the console.  0xFFFF is not a conn handle the stack issues.
#define BLE_CONSOLE_NO_SESSION 0xFFFF

#if defined(ARDUINO_ARCH_ESP32)

#include <NimBLEDevice.h>

// Notifications are capped by the negotiated MTU less the 3-byte ATT header.
// 23 is the mandatory default every phone supports; most negotiate far more,
// and the callback below raises this once the real value is known.
#define BLE_DEFAULT_MTU 23
#define BLE_TX_BUFFER   244
#define BLE_RX_BUFFER   256

class BleConsoleRxCallbacks;

class BleConsole : public Print {
public:
  using Print::write;           // keep Print's other write() overloads visible

  // Attaches the NUS to a server somebody else created and will advertise.
  bool begin(NimBLEServer *server);

  bool connected() const { return _session != BLE_CONSOLE_NO_SESSION; }

  // --- session ------------------------------------------------------------
  bool     hasSession() const { return _session != BLE_CONSOLE_NO_SESSION; }
  uint16_t session()    const { return _session; }
  void     claimSession(uint16_t connHandle);
  void     releaseSession();
  uint32_t rejectedWrites() const { return _rejected; }

  /*
     Whether the session owner has authenticated, mirrored from BleAccess.

     The stack's own notify gate tests sec_state.encrypted.  This one exists
     because the module that knows what "allowed" means here is the one holding
     the bond policy, not the one holding the pipe -- and because an access
     mistake must not be possible even if the stack's test is the weaker of the
     two.  Cleared by releaseSession(), so it cannot survive a peer.
  */
  void setSessionAuthenticated(bool v) { _sessionAuth = v; }
  bool sessionAuthenticated() const { return _sessionAuth; }

  // Stream-ish half, so the sketch's console reader treats this exactly as it
  // treats Serial.
  int  available() const { return (int)((_rxHead - _rxTail) & (BLE_RX_BUFFER - 1)); }
  int  read();

  // Print half.  Bytes accumulate until a newline or a full packet, because one
  // notification per character would spend a whole connection event on a byte.
  size_t write(uint8_t c) override;
  size_t write(const uint8_t *buf, size_t n) override;
  void   flush() override;

  // --- called from the BLE stack's own task, not from loop() -------------
  // Forwarded by BleAccess, which owns the server's single callbacks slot.
  void _onConnect(uint16_t connHandle);
  void _onDisconnect(uint16_t connHandle);
  void _onWrite(uint16_t connHandle, const uint8_t *data, size_t n);
  void _onMtu(uint16_t connHandle, uint16_t mtu);

private:
  NimBLECharacteristic  *_txChar = nullptr;
  BleConsoleRxCallbacks *_rxCb   = nullptr;   // owned here, outlives every server

  volatile uint16_t _session     = BLE_CONSOLE_NO_SESSION;
  volatile bool     _sessionAuth = false;
  volatile uint32_t _rejected    = 0;
  uint16_t          _mtu         = BLE_DEFAULT_MTU;

  uint8_t  _tx[BLE_TX_BUFFER];
  uint16_t _txLen = 0;

  volatile uint8_t  _rx[BLE_RX_BUFFER];
  volatile uint16_t _rxHead = 0, _rxTail = 0;
};

// --------------------------------------------------------------- callbacks

/*
   Only the 2-arg overload is hooked, and that is not a style choice.
   NimBLECharacteristic.cpp:322-323 invokes onWrite(chr) and then
   onWrite(chr, desc) back to back for the same write.  Hook both and every
   console line arrives twice -- which on this console means `raw` sent twice
   to a live ECU, and `clear` wiping fault codes on a bus the user only asked
   about once.  The 2-arg form is also the only one carrying the connection, so
   it is the only one that can tell the session owner from a second phone.

   Bluedroid did not do this; its BLECharacteristic called onWrite once.  So
   this is a trap the port introduced rather than one it inherited.
*/
class BleConsoleRxCallbacks : public NimBLECharacteristicCallbacks {
public:
  explicit BleConsoleRxCallbacks(BleConsole *c) : _c(c) {}

  void onWrite(NimBLECharacteristic *ch) override { (void)ch; }

  void onWrite(NimBLECharacteristic *ch, ble_gap_conn_desc *desc) override {
    NimBLEAttValue v = ch->getValue();
    if (v.length()) _c->_onWrite(desc->conn_handle, v.data(), v.length());
  }
private:
  BleConsole *_c;
};

// --------------------------------------------------------------- inline impl

inline bool BleConsole::begin(NimBLEServer *server) {
  if (!server) return false;

  NimBLEService *svc = server->createService(BLE_NUS_SERVICE);

  /*
     READ_ENC | READ_AUTHEN on a notify-only characteristic.

     Under Bluedroid this combination was inert and the CCCD carried the gate.
     Here it is the gate: notify() tests these three flags to decide whether to
     look up each subscriber's security state, and drops the flags entirely if
     none of them is set.  Remove them and the console output goes to anything
     that subscribed, which on this pipe is the whole vehicle bus in plain text.
  */
  _txChar = svc->createCharacteristic(
      BLE_NUS_TX_CHAR,
      NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN);

  /*
     Write, not write-without-response.  An unauthenticated write-without-
     response is dropped with no ATT error at all, because there is no response
     channel to report one on -- so every command would vanish in silence while
     the app showed a healthy connection.  With write-only the failure arrives
     as an error the app can act on.
  */
  NimBLECharacteristic *rxChar = svc->createCharacteristic(
      BLE_NUS_RX_CHAR,
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN);

  // Owned here, not by the characteristic: ~NimBLECharacteristic deletes its
  // descriptors and nothing else, so a `new` on this line would never be freed.
  if (!_rxCb) _rxCb = new BleConsoleRxCallbacks(this);
  rxChar->setCallbacks(_rxCb);

  svc->start();
  return true;
}

inline void BleConsole::claimSession(uint16_t connHandle) {
  _session     = connHandle;
  _sessionAuth = false;         // earned per session, never inherited
  _mtu         = BLE_DEFAULT_MTU;   // the last peer's MTU is not ours
  _txLen       = 0;
  _rxHead      = _rxTail = 0;   // no half-typed line from the previous owner
}

inline void BleConsole::releaseSession() {
  _session     = BLE_CONSOLE_NO_SESSION;
  _sessionAuth = false;
  _txLen       = 0;
  _rxHead      = _rxTail = 0;
}

inline void BleConsole::_onConnect(uint16_t connHandle) {
  if (_session == BLE_CONSOLE_NO_SESSION) claimSession(connHandle);
}

inline void BleConsole::_onDisconnect(uint16_t connHandle) {
  // Only the session owner leaving closes the console.  The old code cleared a
  // single `connected` flag on any disconnect, so with two phones attached the
  // first one to leave silently muted the board for the other.
  if (connHandle != _session) return;
  releaseSession();
}

inline void BleConsole::_onMtu(uint16_t connHandle, uint16_t mtu) {
  if (connHandle == _session) _mtu = mtu;
}

inline void BleConsole::_onWrite(uint16_t connHandle, const uint8_t *data, size_t n) {
  if (connHandle != _session) { _rejected++; return; }
  for (size_t i = 0; i < n; i++) {
    uint16_t next = (uint16_t)((_rxHead + 1) & (BLE_RX_BUFFER - 1));
    if (next == _rxTail) return;              // full: drop rather than corrupt
    _rx[_rxHead] = data[i];
    _rxHead = next;
  }
}

inline int BleConsole::read() {
  if (_rxTail == _rxHead) return -1;
  uint8_t c = _rx[_rxTail];
  _rxTail = (uint16_t)((_rxTail + 1) & (BLE_RX_BUFFER - 1));
  return (int)c;
}

inline size_t BleConsole::write(uint8_t c) {
  if (!connected()) return 1;                 // nobody listening; drop it
  if (_txLen < sizeof(_tx)) _tx[_txLen++] = c;

  uint16_t packet = (uint16_t)(_mtu > 3 ? _mtu - 3 : 20);
  if (packet > sizeof(_tx)) packet = sizeof(_tx);
  if (c == '\n' || _txLen >= packet) flush();
  return 1;
}

inline size_t BleConsole::write(const uint8_t *buf, size_t n) {
  for (size_t i = 0; i < n; i++) write(buf[i]);
  return n;
}

inline void BleConsole::flush() {
  if (!connected() || _txLen == 0 || _txChar == nullptr) { _txLen = 0; return; }

  /*
     Two gates, and the second one is ours.

     notify() skips any subscriber whose link is not encrypted, which is the
     stack's answer and a good one.  But it tests encryption rather than
     authentication, and this pipe carries the answers to `raw` and `sniff` on a
     live vehicle bus.  So a session that has not completed authentication is
     given nothing, and the bytes are dropped rather than held: a buffer kept
     across an unauthenticated session would be delivered to whoever authenticates
     next.
  */
  if (!_sessionAuth) { _txLen = 0; return; }

  _txChar->setValue(_tx, _txLen);
  _txChar->notify();
  _txLen = 0;
}

#else   // ---------------------------------------------------- host / AVR stub

class NimBLEServer;

class BleConsole : public Print {
public:
  using Print::write;
  bool     begin(NimBLEServer *) { return false; }
  bool     connected() const { return false; }
  bool     hasSession() const { return false; }
  uint16_t session() const { return BLE_CONSOLE_NO_SESSION; }
  void     claimSession(uint16_t) {}
  void     releaseSession() {}
  void     setSessionAuthenticated(bool) {}
  bool     sessionAuthenticated() const { return false; }
  uint32_t rejectedWrites() const { return 0; }
  int      available() const { return 0; }
  int      read() { return -1; }
  size_t   write(uint8_t) override { return 1; }
  void     flush() override {}
};

#endif
#endif
