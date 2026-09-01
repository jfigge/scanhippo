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
   BLEDevice, creates the one server, configures pairing, and owns advertising.
   That is not tidiness.  BLEDevice::createServer() is not idempotent,
   BLEServer::setCallbacks() has a single slot, and advertising now has to
   follow a bond count -- so exactly one module can hold each of those, and it
   has to be the one enforcing the policy.  begin() therefore takes the server
   it is to attach to, and the old unconditional re-advertise on disconnect is
   gone: it was a straight lockdown bypass.

   Both characteristics are ENC_MITM, because everything through this pipe is
   CAN data and `raw`/`clear` are on the other end of it.  Two notes on that:

     - The permission on TX is inert.  TX is notify-only, and read permissions
       are never consulted for a notification the server pushes.  The CCCD's
       *write* permission is the entire gate on the board-to-phone direction,
       which is why the descriptor below is given permissions explicitly rather
       than left at its wide-open default.
     - RX dropped PROPERTY_WRITE_NR.  Under ENC_MITM an unauthenticated
       write-without-response is discarded with no ATT error, because there is
       no response channel to report one on -- so every command would vanish in
       silence while the app showed a healthy connection.  With write-only the
       failure arrives as an error the app can act on.

   ONE SESSION, SEVERAL CONNECTIONS.  All bonded phones may be connected at
   once, but the console is claimed by one of them.  The alternative needs a
   receive ring, a line buffer and an MTU per connection, plus a session tag
   threaded through every outf() in the sketch -- and it would still broadcast
   one phone's answers to the other.  So a second phone can connect, reconnect
   instantly and read the access state; its console writes are ignored and
   counted.  Output notifications still reach any peer that subscribed, which
   is untidy but not a leak: both are bonded and authenticated.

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

// No connection owns the console.  0xFFFF is not a conn_id the stack issues.
#define BLE_CONSOLE_NO_SESSION 0xFFFF

#if defined(ARDUINO_ARCH_ESP32)

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>

// Notifications are capped by the negotiated MTU less the 3-byte ATT header.
// 23 is the mandatory default every phone supports; most negotiate far more,
// and the callback below raises this once the real value is known.
#define BLE_DEFAULT_MTU 23
#define BLE_TX_BUFFER   244
#define BLE_RX_BUFFER   256

class BleConsole : public Print {
public:
  using Print::write;           // keep Print's other write() overloads visible

  // Attaches the NUS to a server somebody else created and will advertise.
  bool begin(BLEServer *server);

  bool connected() const { return _session != BLE_CONSOLE_NO_SESSION; }

  // --- session ------------------------------------------------------------
  bool     hasSession() const { return _session != BLE_CONSOLE_NO_SESSION; }
  uint16_t session()    const { return _session; }
  void     claimSession(uint16_t connId);
  uint32_t rejectedWrites() const { return _rejected; }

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
  void _onConnect(uint16_t connId);
  void _onDisconnect(uint16_t connId);
  void _onWrite(uint16_t connId, const uint8_t *data, size_t n);
  void _onMtu(uint16_t connId, uint16_t mtu);

private:
  BLECharacteristic *_txChar = nullptr;

  volatile uint16_t _session  = BLE_CONSOLE_NO_SESSION;
  volatile uint32_t _rejected = 0;
  uint16_t          _mtu      = BLE_DEFAULT_MTU;

  uint8_t  _tx[BLE_TX_BUFFER];
  uint16_t _txLen = 0;

  volatile uint8_t  _rx[BLE_RX_BUFFER];
  volatile uint16_t _rxHead = 0, _rxTail = 0;
};

// --------------------------------------------------------------- callbacks

class BleConsoleRxCallbacks : public BLECharacteristicCallbacks {
public:
  explicit BleConsoleRxCallbacks(BleConsole *c) : _c(c) {}
  void onWrite(BLECharacteristic *ch, esp_ble_gatts_cb_param_t *param) override {
    // getData()/getLength(), not getValue(): getValue()'s return type changed
    // from std::string to String between ESP32 core 2.x and 3.x, so a sketch
    // written against either fails to build on the other. These two have been
    // stable across both, and they avoid the copy as well.
    size_t n = ch->getLength();
    if (n) _c->_onWrite(param->write.conn_id, ch->getData(), n);
  }
private:
  BleConsole *_c;
};

// --------------------------------------------------------------- inline impl

inline bool BleConsole::begin(BLEServer *server) {
  if (!server) return false;

  BLEService *svc = server->createService(BLE_NUS_SERVICE);

  const esp_gatt_perm_t perm =
      (esp_gatt_perm_t)(ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM);

  _txChar = svc->createCharacteristic(BLE_NUS_TX_CHAR, BLECharacteristic::PROPERTY_NOTIFY);
  _txChar->setAccessPermissions(perm);

  // The descriptor, not the characteristic, is the gate on this direction.
  // Left at its default it is ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE, and an
  // unauthenticated central could subscribe to the console output.
  BLE2902 *cccd = new BLE2902();
  cccd->setAccessPermissions(perm);
  _txChar->addDescriptor(cccd);

  BLECharacteristic *rxChar = svc->createCharacteristic(
      BLE_NUS_RX_CHAR, BLECharacteristic::PROPERTY_WRITE);
  rxChar->setAccessPermissions(perm);
  rxChar->setCallbacks(new BleConsoleRxCallbacks(this));

  // Permissions are captured here.  Anything set after this call is a no-op
  // against an attribute the stack has already published.
  svc->start();
  return true;
}

inline void BleConsole::claimSession(uint16_t connId) {
  _session = connId;
  _mtu     = BLE_DEFAULT_MTU;   // per session: the last peer's MTU is not ours
  _txLen   = 0;
  _rxHead  = _rxTail = 0;       // no half-typed line from the previous owner
}

inline void BleConsole::_onConnect(uint16_t connId) {
  if (_session == BLE_CONSOLE_NO_SESSION) claimSession(connId);
}

inline void BleConsole::_onDisconnect(uint16_t connId) {
  // Only the session owner leaving closes the console.  The old code cleared a
  // single `connected` flag on any disconnect, so with two phones attached the
  // first one to leave silently muted the board for the other.
  if (connId != _session) return;
  _session = BLE_CONSOLE_NO_SESSION;
  _txLen   = 0;
}

inline void BleConsole::_onMtu(uint16_t connId, uint16_t mtu) {
  if (connId == _session) _mtu = mtu;
}

inline void BleConsole::_onWrite(uint16_t connId, const uint8_t *data, size_t n) {
  if (connId != _session) { _rejected++; return; }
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
  // notify() goes to every peer that subscribed, not only the session owner.
  // Sizing against the session's MTU is still right: it is the connection whose
  // commands are being answered, and every peer here is bonded.
  _txChar->setValue(_tx, _txLen);
  _txChar->notify();
  _txLen = 0;
}

#else   // ---------------------------------------------------- host / AVR stub

class BLEServer;

class BleConsole : public Print {
public:
  using Print::write;
  bool     begin(BLEServer *) { return false; }
  bool     connected() const { return false; }
  bool     hasSession() const { return false; }
  uint16_t session() const { return BLE_CONSOLE_NO_SESSION; }
  void     claimSession(uint16_t) {}
  uint32_t rejectedWrites() const { return 0; }
  int      available() const { return 0; }
  int      read() { return -1; }
  size_t   write(uint8_t) override { return 1; }
  void     flush() override {}
};

#endif
#endif
