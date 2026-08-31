/*
   BleConsole.h -- the leader's console, over BLE instead of USB.

   The leader already speaks a line-based command protocol and already sends
   everything it says through a single `Print *`.  So the phone link is not a
   new protocol: it is the same console with a different pipe, which means the
   serial monitor and the app are testing identical firmware paths.

   The pipe is the Nordic UART Service -- the de-facto standard for "a serial
   port over BLE".  Two characteristics, one each way:

     RX  6E400002  phone -> leader,  write / write-without-response
     TX  6E400003  leader -> phone,  notify

   Choosing NUS over a bespoke service costs a little efficiency (text rather
   than packed binary) and buys a lot during bring-up: any generic BLE terminal
   on any phone can drive the board, so a failure can be localised to the app or
   the firmware without guessing.  A packed service is the right move later,
   once the wire format stops changing.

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
  bool begin(const char *deviceName);

  bool connected() const { return _connected; }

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
  void _onConnect();
  void _onDisconnect();
  void _onWrite(const uint8_t *data, size_t n);
  void _onMtu(uint16_t mtu) { _mtu = mtu; }

private:
  BLECharacteristic *_txChar = nullptr;
  BLEServer         *_server = nullptr;

  volatile bool _connected = false;
  uint16_t      _mtu       = BLE_DEFAULT_MTU;

  uint8_t  _tx[BLE_TX_BUFFER];
  uint16_t _txLen = 0;

  volatile uint8_t  _rx[BLE_RX_BUFFER];
  volatile uint16_t _rxHead = 0, _rxTail = 0;
};

// --------------------------------------------------------------- callbacks

class BleConsoleServerCallbacks : public BLEServerCallbacks {
public:
  explicit BleConsoleServerCallbacks(BleConsole *c) : _c(c) {}
  void onConnect(BLEServer *s) override { (void)s; _c->_onConnect(); }
  void onDisconnect(BLEServer *s) override {
    _c->_onDisconnect();
    // Without this the board becomes invisible after the first disconnect,
    // which reads as a dead device rather than a closed session.
    s->startAdvertising();
  }
  void onMtuChanged(BLEServer *s, esp_ble_gatts_cb_param_t *param) override {
    (void)s;
    _c->_onMtu(param->mtu.mtu);
  }
private:
  BleConsole *_c;
};

class BleConsoleRxCallbacks : public BLECharacteristicCallbacks {
public:
  explicit BleConsoleRxCallbacks(BleConsole *c) : _c(c) {}
  void onWrite(BLECharacteristic *ch) override {
    // getData()/getLength(), not getValue(): getValue()'s return type changed
    // from std::string to String between ESP32 core 2.x and 3.x, so a sketch
    // written against either fails to build on the other. These two have been
    // stable across both, and they avoid the copy as well.
    size_t n = ch->getLength();
    if (n) _c->_onWrite(ch->getData(), n);
  }
private:
  BleConsole *_c;
};

// --------------------------------------------------------------- inline impl

inline bool BleConsole::begin(const char *deviceName) {
  BLEDevice::init(deviceName);

  // Every dBm of transmit power is paid for on every connection event, and a
  // dongle and a phone in the same car are never more than a metre apart.
  // -12 dBm keeps a comfortable link at roughly two thirds of the peak current
  // of the 0 dBm default (datasheet: 176 mA at 0 dBm, 116 mA at -15 dBm).
  BLEDevice::setPower(ESP_PWR_LVL_N12);

  _server = BLEDevice::createServer();
  _server->setCallbacks(new BleConsoleServerCallbacks(this));

  BLEService *svc = _server->createService(BLE_NUS_SERVICE);

  _txChar = svc->createCharacteristic(BLE_NUS_TX_CHAR, BLECharacteristic::PROPERTY_NOTIFY);
  _txChar->addDescriptor(new BLE2902());

  BLECharacteristic *rxChar = svc->createCharacteristic(
      BLE_NUS_RX_CHAR,
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rxChar->setCallbacks(new BleConsoleRxCallbacks(this));

  svc->start();

  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(BLE_NUS_SERVICE);
  adv->setScanResponse(true);
  // Advertising is the standing cost while nobody is connected.  160 * 0.625 ms
  // = 100 ms, slow enough to be cheap and fast enough that the app finds the
  // board in well under a second.
  adv->setMinInterval(160);
  adv->setMaxInterval(160);
  BLEDevice::startAdvertising();

  return true;
}

inline void BleConsole::_onConnect() {
  _connected = true;
  _mtu       = BLE_DEFAULT_MTU;
}

inline void BleConsole::_onDisconnect() {
  _connected = false;
  _txLen     = 0;
}

inline void BleConsole::_onWrite(const uint8_t *data, size_t n) {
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
  if (!_connected) return 1;                  // nobody listening; drop it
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
  if (!_connected || _txLen == 0 || _txChar == nullptr) { _txLen = 0; return; }
  _txChar->setValue(_tx, _txLen);
  _txChar->notify();
  _txLen = 0;
}

#else   // ---------------------------------------------------- host / AVR stub

class BleConsole : public Print {
public:
  using Print::write;
  bool   begin(const char *) { return false; }
  bool   connected() const { return false; }
  int    available() const { return 0; }
  int    read() { return -1; }
  size_t write(uint8_t) override { return 1; }
  void   flush() override {}
};

#endif
#endif
