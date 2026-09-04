/*
   BleAccess.h -- who is allowed to talk to this board, and how they get back in.

   The console this sits in front of can clear stored faults, send arbitrary
   request bytes and drive service 08 on a live vehicle bus.  Until now it was
   reachable by anything within radio range.  This module is the door.

   Three things it does, in order of how badly each one goes wrong:

     1. PAIRING.  Static passkey, MITM, LE Secure Connections, bonded.  Every
        characteristic that carries CAN data is ENC_MITM at the attribute level,
        so an unauthenticated link does not get a partial view -- it gets an
        empty one.
     2. LOCKDOWN.  Once maxBonds phones are enrolled the board stops advertising
        to anything that is not one of them, and refuses further pairing.
     3. RECOVERY.  A device that lives behind a dash with no display and no
        buttons will eventually be holding a bond for a phone that no longer
        exists.  There are two ways back: the fob/ignition sequence in
        ResetTrigger.h, and a pin held to ground.

   Recovery is the part worth being paranoid about, because every failure in 1
   and 2 lands there.  The design rule throughout is that a lockdown mistake
   must be recoverable and an access mistake must not be possible -- so the
   whitelist is treated as a discoverability control that is allowed to fail,
   and the attribute permissions are treated as the thing that must not.

   OWNERSHIP.  BLEDevice::createServer() is not idempotent -- it increments an
   app id and hands back a second gatts_if, which splits the database in a way
   that reads as a phone bug.  BLEServer::setCallbacks() has one slot, and so
   does BLEDevice::setSecurityCallbacks().  So this module owns the stack and
   brings the console up as a passenger, rather than the other way round as it
   was before.  begin() is the only entry point the sketch needs.

   FOUR TRAPS IN THE ESP32 BLE WRAPPER (core 2.0.18-arduino.5).  All four are
   silent, all four were read out of the installed core, and all four are in the
   spirit of the mcp_can traps documented in CanObd.h:

     1. BLESecurity::setStaticPIN() finishes by calling
        setAuthenticationMode(ESP_LE_AUTH_REQ_SC_ONLY) -- no MITM bit and no
        BOND bit.  Its own header comment says "call it first".  Set it first
        and override the auth mode afterwards, or pairing quietly becomes
        non-bonding and every reboot asks for the passkey again.
     2. BLEDevice::whiteListAdd() hardcodes BLE_WL_ADDR_TYPE_PUBLIC -- the
        source literally comments it "HACK!!!".  A bonded iPhone's identity
        address is random-static, so that entry never matches anything.  Call
        esp_ble_gap_update_whitelist() directly with the type from the bond.
     3. Attribute permissions are captured when the service starts, not when the
        attribute is written: BLEService::start() calls executeCreate(), which
        reads m_permissions and hands it to esp_ble_gatts_add_char().  A
        setAccessPermissions() after start() is a no-op against an attribute
        already in the database.
     4. A write is answered with ESP_GATT_OK *before* onWrite() is invoked, so
        no application-level ATT error is reachable.  Every rejection here is
        therefore reported through the state characteristic, with a sequence
        number so a client can tell "refused" from "never arrived".

   And one that is not the wrapper's fault: ESP_GATT_PERM_READ_ENC_MITM on the
   console's TX characteristic does nothing, because TX is notify-only and read
   permissions are never consulted for a notification the server pushes.  The
   CCCD's *write* permission is the entire gate on the board-to-phone path.

   Off ESP32 this compiles to a stub, so leader.ino needs no conditionals and
   the host suite still builds the sketch.
*/

#ifndef CANOBD_BLEACCESS_H
#define CANOBD_BLEACCESS_H

#include <Arduino.h>
#include "BleConsole.h"

// ---------------------------------------------------------------- protocol

// A private service, discovered after connecting.  It is deliberately not
// advertised: a 128-bit UUID plus the name already overflows the 31-byte
// advertisement, and nothing should be shopping for this service anyway.
#define BLE_ACCESS_SERVICE    "7A9C0001-1E2B-4C3D-9F60-5B8A2D4E6F01"
#define BLE_ACCESS_STATE_CHAR "7A9C0002-1E2B-4C3D-9F60-5B8A2D4E6F01"
#define BLE_ACCESS_CTRL_CHAR  "7A9C0003-1E2B-4C3D-9F60-5B8A2D4E6F01"

// Control characteristic: two bytes, { opcode, argument }.
#define BLE_ACCESS_OP_SET_MAX_BONDS 0x01
#define BLE_ACCESS_OP_FORGET_PEER   0x02
#define BLE_ACCESS_OP_SET_BUS_MODE  0x03   // arg: 0 listen-only, 1 write

// Result codes, reported in the state characteristic.  See trap 4 above.
#define BLE_ACCESS_OK               0x00
#define BLE_ACCESS_ERR_OUT_OF_RANGE 0x01
#define BLE_ACCESS_ERR_WOULD_EVICT  0x02
#define BLE_ACCESS_ERR_NO_SUCH_PEER 0x03
#define BLE_ACCESS_ERR_BAD_REQUEST  0x04
#define BLE_ACCESS_ERR_MODE_REFUSED 0x05   // the CAN controller did not take it

/*
   State characteristic layout.

   Grown 7 -> 8 -> 9 by appending, never by reordering: a phone running last
   week's build parses the bytes it knows exactly as before and simply does not
   see the ones after them.  That is the whole compatibility story, and it costs
   nothing as long as nobody ever renumbers.

   The app reads a short packet as "this firmware has nothing to say about that
   field" rather than as a zero.  A 7-byte packet is not "listen-only" and an
   8-byte packet is not "accessories off" -- a UI that draws a confident state
   it never actually heard is the one failure this whole feature exists to
   avoid.  For the bus mode that means a question mark; for the accessory line
   it means no icon at all.
*/
#define BLE_ACCESS_STATE_LEN     9
#define BLE_ACCESS_ST_BONDS      0
#define BLE_ACCESS_ST_MAXBONDS   1
#define BLE_ACCESS_ST_ARMED      2
#define BLE_ACCESS_ST_PAIRING    3
#define BLE_ACCESS_ST_GENERATION 4
#define BLE_ACCESS_ST_RESULT     5
#define BLE_ACCESS_ST_RESULT_SEQ 6
#define BLE_ACCESS_ST_BUSMODE    7
#define BLE_ACCESS_ST_ACCESSORY  8

// ---------------------------------------------------------------- policy

/*
   The passkey.  One constant, changed in one place.

   It is a shared secret, not a displayed one: this board has no display, so
   ESP_IO_CAP_OUT is a claim about the protocol rather than about the hardware,
   and the number has to reach the owner some other way.  It is logged to the
   USB serial console at boot and *only* there -- once this module is running,
   the BLE console is behind an encrypted characteristic, so a first-time user
   cannot read the passkey over the air before pairing.  USB is the bootstrap.

   Range is 0..999999; the stack silently truncates anything wider.
*/
#define BLE_ACCESS_PASSKEY 726388

#define BLE_ACCESS_DEFAULT_MAX_BONDS 2
#define BLE_ACCESS_MIN_BONDS         1
#define BLE_ACCESS_MAX_BONDS         2

// CONFIG_BT_ACL_CONNECTIONS is 4 in this core's sdkconfig, so four strangers
// can be parked on links at once even with every attribute locked.
#define BLE_ACCESS_MAX_PEERS 4

/*
   How long an unauthenticated link is left alone before it is dropped.

   Generous on purpose.  A stranger holding a link can do nothing -- every
   attribute is ENC_MITM -- so being slow to evict one costs an ACL slot and
   some connection events.  Being *fast* to evict, on the other hand, risks
   throwing off a bonded phone that reconnected with its stored key, which is
   the difference between untidy and broken.  See _dropStrangers().
*/
#define BLE_ACCESS_STRANGER_GRACE_MS 30000UL

// How long the recovery pin must be held.  Level-and-hold rather than an edge,
// because the alternative is a chafed wire erasing somebody's bonds on a
// speed bump.
#define BLE_ACCESS_RESET_HOLD_MS 3000UL

// NVS.  Namespace and keys are within the 15-character limit.
#define BLE_ACCESS_NVS_NAME  "scanhippo"
#define BLE_ACCESS_KEY_MAX   "maxBonds"
#define BLE_ACCESS_KEY_SLOTS "bondSlots"
#define BLE_ACCESS_KEY_ARMED "armed"

// 0 is not a legal maxBonds, which makes it usable as "this key has never been
// written" without a separate first-boot flag.
inline uint8_t bleAccessClampBonds(uint8_t v) {
  if (v < BLE_ACCESS_MIN_BONDS) return BLE_ACCESS_MIN_BONDS;
  if (v > BLE_ACCESS_MAX_BONDS) return BLE_ACCESS_MAX_BONDS;
  return v;
}

#if defined(ARDUINO_ARCH_ESP32)

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <BLESecurity.h>
#include <Preferences.h>
#include <esp_gap_ble_api.h>

// ---------------------------------------------------------------- storage

/*
   The persisted half.  Also satisfies ResetTrigger's Store concept -- armed()
   and setArmed() are the two methods it asks for -- which is why the trigger
   needs no knowledge of NVS and stays host-testable.
*/
class BleAccessNvs {
public:
  void begin() {
    _p.begin(BLE_ACCESS_NVS_NAME, false);
    // First boot writes the firmware default; every read after that comes from
    // NVS, so a runtime change survives a power cycle.
    if (_p.getUChar(BLE_ACCESS_KEY_MAX, 0) == 0) {
      _p.putUChar(BLE_ACCESS_KEY_MAX, BLE_ACCESS_DEFAULT_MAX_BONDS);
    }
  }

  // Clamped on the way out as well as the way in: a corrupted or hand-edited
  // NVS value must not be able to widen the limit.
  uint8_t maxBonds() { return bleAccessClampBonds(_p.getUChar(BLE_ACCESS_KEY_MAX,
                                                  BLE_ACCESS_DEFAULT_MAX_BONDS)); }

  // Rejects rather than clamps: a client asking for 7 has misunderstood
  // something, and silently giving it 2 hides that.
  bool setMaxBonds(uint8_t v) {
    if (v < BLE_ACCESS_MIN_BONDS || v > BLE_ACCESS_MAX_BONDS) return false;
    _p.putUChar(BLE_ACCESS_KEY_MAX, v);
    return true;
  }

  uint8_t slots()            { return _p.getUChar(BLE_ACCESS_KEY_SLOTS, 0); }
  void    setSlots(uint8_t v){ _p.putUChar(BLE_ACCESS_KEY_SLOTS, v); }

  bool armed()               { return _p.getBool(BLE_ACCESS_KEY_ARMED, false); }
  void setArmed(bool v)      { _p.putBool(BLE_ACCESS_KEY_ARMED, v); }

private:
  Preferences _p;
};

// ---------------------------------------------------------------- access

class BleAccess {
public:
  /*
     The whole bring-up.  Brings the console up too, and starts advertising
     last -- otherwise a fast central can connect and discover a half-populated
     database, and nothing here configures a Service Changed indication to fix
     that up afterwards.

     resetPin is an int8_t passed at runtime, not a #define tested with #if.
     On this core Dn is a `static constexpr uint8_t`, not a macro, so the
     preprocessor cannot see it -- and worse, its value differs between the two
     Nano ESP32 pin mappings (D7 is GPIO 7 under Arduino's core and GPIO 10
     under Espressif's).  A #define would compile clean and drive a different
     pin.  -1 means no recovery pin is fitted.
  */
  bool begin(const char *deviceName, BleAccessNvs &nvs, BleConsole &console,
             int8_t resetPin = -1);

  // Every policy decision lives here, never in a callback.  The stock server
  // counters are off by one in both directions -- m_connectedCount is
  // incremented after onConnect returns and decremented after onDisconnect --
  // and a flash write on the BLE task would stall the radio.
  void poll();

  BLEServer *server() const { return _server; }

  uint8_t bondCount() const;
  uint8_t maxBonds()  const { return _maxBonds; }
  bool    pairingOpen() const { return _pairingOpen; }

  // Recovery, and stage 2 of the CAN trigger, are the same act.
  void eraseAllBonds(const char *why);
  bool forgetPeer(uint8_t index);

  void setArmedFlag(bool v);          // mirrored into the state characteristic
  bool armedFlag() const { return _armed; }

  /*
     Bus mode: carried, not owned.

     The sketch owns the CAN controller, and a mode change is an SPI
     transaction -- which has no business happening on the BLE task inside a
     GATT callback, for the same reason bond removal and NVS commits do not.
     So a write lands here, waits, and is handed to the sketch's own loop;
     the sketch applies it and reports back what the controller actually did.

     That round trip is also what makes the app honest: what it renders is the
     state the silicon confirmed, never the state a phone asked for.
  */
  bool takeBusModeRequest(uint8_t &want);
  void reportBusMode(uint8_t mode);
  void setCommandResult(uint8_t r) { _setResult(r); }

  /*
     The car's accessory line, mirrored the same way and for the same reason:
     the sketch owns the pin and the debounce, this module owns the packet.

     One-way only, unlike the bus mode.  There is no request to take -- an app
     cannot turn a car on -- so this is a mirror and nothing else.
  */
  void reportAccessory(uint8_t on);

  // Bench visibility.  The whitelist is the single most likely thing here to
  // behave differently on real hardware, so being able to read back what was
  // actually filed -- and with which address type -- is one line rather than a
  // sniffer session.
  void report(Print &out);
  void reportWhitelist(Print &out);

  // --- called from the BLE stack's own task -------------------------------
  void _onConnect(uint16_t connId, esp_bd_addr_t addr);
  void _onDisconnect(uint16_t connId);
  void _onMtu(uint16_t connId, uint16_t mtu);
  void _onAuth(esp_bd_addr_t addr, bool success, uint8_t failReason);
  bool _onSecurityRequest();
  void _onCtrlWrite(const uint8_t *data, size_t n);

private:
  struct Peer {
    bool          used;
    bool          authenticated;
    uint16_t      connId;
    uint32_t      since;          // millis() at connect, for the eviction grace
    esp_bd_addr_t addr;
  };

  void _configureSecurity();
  void _buildService();
  void _applyPolicy();
  void _rebuildWhitelist(uint8_t bonds);
  void _clearWhitelist();
  void _dropStrangers();
  bool _addrIsBonded(const esp_bd_addr_t addr) const;
  void _pollResetPin();
  void _reconcileSlots(uint8_t bonds);
  void _publishState(uint8_t bonds);
  void _reportAuth();
  void _setResult(uint8_t r) { _result = r; _resultSeq++; _dirty = true; }
  int8_t _peerBySlot(uint16_t connId) const;

  BleAccessNvs      *_nvs     = nullptr;
  BleConsole        *_console = nullptr;
  BLEServer         *_server  = nullptr;
  BLECharacteristic *_stateCh = nullptr;
  BLEAdvertising    *_adv     = nullptr;

  uint8_t _maxBonds    = BLE_ACCESS_DEFAULT_MAX_BONDS;
  bool    _pairingOpen = true;
  bool    _lockedDown  = false;
  bool    _armed       = false;
  uint8_t _generation  = 0;
  uint8_t _result      = BLE_ACCESS_OK;
  uint8_t _resultSeq   = 0;

  volatile bool _dirty = true;

  Peer _peers[BLE_ACCESS_MAX_PEERS] = {};

  // What we actually put in the controller's whitelist, so it can be taken out
  // again.  Kept here rather than re-derived, because the bond list it came
  // from may already have changed by the time we need to undo it.
  esp_bd_addr_t          _wlAddr[BLE_ACCESS_MAX_BONDS];
  esp_ble_wl_addr_type_t _wlType[BLE_ACCESS_MAX_BONDS];
  uint8_t                _wlCount = 0;

  // Queued from the BLE task, executed in poll().  esp_ble_remove_bond_device()
  // and an NVS commit have no business running inside a GATT callback.
  volatile bool    _cmdPending = false;
  volatile uint8_t _cmdOp      = 0;
  volatile uint8_t _cmdArg     = 0;

  /*
     The last authentication result, latched for poll() to report.

     Same discipline as the queue above, for a weaker but real version of the
     same reason: this is written on the BLE task, and the report it produces
     walks the bond list -- a stack call, not a field read.

     One slot, last writer wins.  poll() runs every loop pass and authentication
     events are seconds apart, so a second completion landing on an unconsumed
     first is not reachable in practice; if it ever were, the recent one is the
     one worth seeing.
  */
  volatile bool    _authPending = false;
  volatile bool    _authOk      = false;
  volatile uint8_t _authReason  = 0;
  esp_bd_addr_t    _authAddr    = {};

  // Listen-only, mirrored from the sketch.  0 rather than a "not yet known"
  // sentinel because it is the boot state of the thing being mirrored: the
  // controller is passive before this module has even been constructed.
  uint8_t _busMode     = 0;
  uint8_t _busModeWant = 0;
  bool    _busModeReq  = false;

  // The accessory line, mirrored from the sketch.  0 for the same reason the
  // bus mode is: a board that has not read the pin yet has not been told the
  // car is on, and "off" is the safe thing to claim in the meantime.
  uint8_t _accessory   = 0;

  int8_t   _resetPin   = -1;
  bool     _resetHeld  = false;
  bool     _resetFired = false;
  uint32_t _resetSince = 0;
};

// --------------------------------------------------------------- callbacks

/*
   Both onConnect overloads fire, and so do both onDisconnect overloads
   (BLEServer.cpp invokes the 1-arg then the 2-arg form back to back).  Only the
   2-arg form is hooked here: it is the one that carries remote_bda and conn_id,
   and conn_status_t has no address field, so without it there is no way to know
   who is on a link -- which is what "disconnect anything that never
   authenticated" needs.  Hooking both would double-count every event.
*/
class BleAccessServerCallbacks : public BLEServerCallbacks {
public:
  BleAccessServerCallbacks(BleAccess *a, BleConsole *c) : _a(a), _c(c) {}

  void onConnect(BLEServer *s) override { (void)s; }
  void onConnect(BLEServer *s, esp_ble_gatts_cb_param_t *param) override {
    (void)s;
    _a->_onConnect(param->connect.conn_id, param->connect.remote_bda);
    _c->_onConnect(param->connect.conn_id);
  }

  void onDisconnect(BLEServer *s) override { (void)s; }
  void onDisconnect(BLEServer *s, esp_ble_gatts_cb_param_t *param) override {
    (void)s;
    // Deliberately no startAdvertising() here.  The version of this line that
    // used to live in BleConsole re-advertised unconditionally, which is a
    // straight lockdown bypass -- and advertising policy now depends on a bond
    // count that must not be read from inside a callback.
    _a->_onDisconnect(param->disconnect.conn_id);
    _c->_onDisconnect(param->disconnect.conn_id);
  }

  void onMtuChanged(BLEServer *s, esp_ble_gatts_cb_param_t *param) override {
    (void)s;
    _a->_onMtu(param->mtu.conn_id, param->mtu.mtu);
    _c->_onMtu(param->mtu.conn_id, param->mtu.mtu);
  }

private:
  BleAccess  *_a;
  BleConsole *_c;
};

/*
   Without these registered, BLEDevice's GAP handler answers every pairing
   request with esp_ble_gap_security_rsp(..., true) -- it auto-accepts.  So
   onSecurityRequest() returning false is not one enforcement point among
   several; it is the enforcement point.
*/
class BleAccessSecurityCallbacks : public BLESecurityCallbacks {
public:
  explicit BleAccessSecurityCallbacks(BleAccess *a) : _a(a) {}

  uint32_t onPassKeyRequest() override { return BLE_ACCESS_PASSKEY; }

  // Serial only.  The BLE console is behind an encrypted characteristic by the
  // time anyone could read this, so putting it on the air would either be
  // useless or a hole.
  void onPassKeyNotify(uint32_t pass_key) override {
    Serial.printf("BLE passkey: %06u\r\n", (unsigned)pass_key);
  }

  bool onSecurityRequest() override { return _a->_onSecurityRequest(); }

  void onAuthenticationComplete(esp_ble_auth_cmpl_t cmpl) override {
    // fail_reason is only meaningful when success is false, and the struct is
    // not cleared on success -- so it is forwarded either way and _onAuth is
    // the one place that decides whether to look at it.
    _a->_onAuth(cmpl.bd_addr, cmpl.success, cmpl.fail_reason);
  }

  bool onConfirmPIN(uint32_t pin) override { (void)pin; return true; }

private:
  BleAccess *_a;
};

class BleAccessCtrlCallbacks : public BLECharacteristicCallbacks {
public:
  explicit BleAccessCtrlCallbacks(BleAccess *a) : _a(a) {}
  void onWrite(BLECharacteristic *ch, esp_ble_gatts_cb_param_t *param) override {
    (void)param;
    // getData()/getLength(), not getValue(): getValue()'s return type changed
    // between core 2.x and 3.x, these two did not.
    size_t n = ch->getLength();
    if (n) _a->_onCtrlWrite(ch->getData(), n);
  }
private:
  BleAccess *_a;
};


// --------------------------------------------------------------- inline impl

static inline void bleAccessPrintAddr(Print &out, const uint8_t *a) {
  char b[18];
  snprintf(b, sizeof b, "%02X:%02X:%02X:%02X:%02X:%02X",
           a[0], a[1], a[2], a[3], a[4], a[5]);
  out.print(b);
}

inline bool BleAccess::begin(const char *deviceName, BleAccessNvs &nvs,
                             BleConsole &console, int8_t resetPin) {
  _nvs      = &nvs;
  _console  = &console;
  _resetPin = resetPin;

  _nvs->begin();
  _maxBonds = _nvs->maxBonds();
  _armed    = _nvs->armed();

  if (_resetPin >= 0) pinMode((uint8_t)_resetPin, INPUT_PULLUP);

  BLEDevice::init(deviceName);
  // Unchanged from the console's own bring-up, and load-bearing: every dBm is
  // paid for on every connection event, and the phone is a metre away.
  BLEDevice::setPower(ESP_PWR_LVL_N12);

  _configureSecurity();

  _server = BLEDevice::createServer();
  _server->setCallbacks(new BleAccessServerCallbacks(this, _console));

  _buildService();
  _console->begin(_server);           // the console is a passenger on this server

  _adv = BLEDevice::getAdvertising();
  _adv->addServiceUUID(BLE_NUS_SERVICE);
  _adv->setScanResponse(true);
  _adv->setMinInterval(160);          // 160 * 0.625 ms = 100 ms
  _adv->setMaxInterval(160);

  // The only place this number is ever printed, and never over the air.
  Serial.printf("BLE passkey %06u -- USB only; it is not readable over BLE\r\n",
                (unsigned)BLE_ACCESS_PASSKEY);

  // Advertising starts here and nowhere else, after the whole database exists.
  _dirty = false;
  _applyPolicy();
  return true;
}

inline void BleAccess::_configureSecurity() {
  // Without this the stack answers every pairing request with
  // esp_ble_gap_security_rsp(..., true).  Registering it is what makes
  // onSecurityRequest() a decision rather than a formality.
  BLEDevice::setSecurityCallbacks(new BleAccessSecurityCallbacks(this));

  BLESecurity *sec = new BLESecurity();

  // Trap 1.  setStaticPIN() finishes by setting SC_ONLY -- no MITM bit, no BOND
  // bit -- so it goes first and the auth mode is re-stated after it.  Reverse
  // these two lines and pairing still succeeds, still shows a passkey prompt,
  // and stores no bond: every reboot asks again and lockdown never engages.
  sec->setStaticPIN(BLE_ACCESS_PASSKEY);
  sec->setCapability(ESP_IO_CAP_OUT);                       // DisplayOnly
  sec->setAuthenticationMode(ESP_LE_AUTH_REQ_SC_MITM_BOND);
  sec->setKeySize(16);

  // ID_KEY on both sides, not just the initiator's.  It is what makes the peer
  // distribute its IRK, and the IRK is the only thing that lets the controller
  // resolve a phone's rotating address back to the identity address sitting in
  // the whitelist.  Without it, lockdown locks out the owner.
  sec->setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
  sec->setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
}

inline void BleAccess::_buildService() {
  BLEService *svc = _server->createService(BLE_ACCESS_SERVICE);

  const esp_gatt_perm_t perm =
      (esp_gatt_perm_t)(ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM);

  _stateCh = svc->createCharacteristic(
      BLE_ACCESS_STATE_CHAR,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  _stateCh->setAccessPermissions(perm);

  // The CCCD defaults to ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE -- wide open.
  // For a notify-only characteristic this descriptor is the whole gate, because
  // read permissions are never consulted for a notification the server pushes.
  BLE2902 *cccd = new BLE2902();
  cccd->setAccessPermissions(perm);
  _stateCh->addDescriptor(cccd);

  // Write, not write-without-response.  Under ENC_MITM an unauthenticated
  // write-without-response is dropped with no ATT error at all, which looks
  // from the phone like a working link that ignores you.
  BLECharacteristic *ctrl = svc->createCharacteristic(
      BLE_ACCESS_CTRL_CHAR, BLECharacteristic::PROPERTY_WRITE);
  ctrl->setAccessPermissions(perm);
  ctrl->setCallbacks(new BleAccessCtrlCallbacks(this));

  // Trap 3: start() is where permissions are captured.  Nothing above this line
  // can be changed after it.
  svc->start();
}

// --------------------------------------------------------------- bonds

inline uint8_t BleAccess::bondCount() const {
  int n = esp_ble_get_bond_device_num();
  return (n < 0) ? 0 : (uint8_t)n;
}

inline void BleAccess::eraseAllBonds(const char *why) {
  // Batched, and repeated: the list buffer is sized to policy rather than to
  // CONFIG_BT_SMP_MAX_BONDS, so a store that somehow holds more than we allow
  // still ends up empty rather than half-cleared.
  for (uint8_t pass = 0; pass < 4; pass++) {
    esp_ble_bond_dev_t list[BLE_ACCESS_MAX_BONDS + 2];
    int num = (int)(sizeof(list) / sizeof(list[0]));
    if (esp_ble_get_bond_device_list(&num, list) != ESP_OK || num <= 0) break;
    for (int i = 0; i < num; i++) esp_ble_remove_bond_device(list[i].bd_addr);
  }

  _clearWhitelist();
  if (_nvs) _nvs->setSlots(0);
  _generation++;
  Serial.printf("BLE bonds erased -- %s\r\n", why ? why : "no reason given");
  _dirty = true;
}

inline bool BleAccess::forgetPeer(uint8_t index) {
  esp_ble_bond_dev_t list[BLE_ACCESS_MAX_BONDS + 2];
  int num = (int)(sizeof(list) / sizeof(list[0]));
  if (esp_ble_get_bond_device_list(&num, list) != ESP_OK) return false;
  if (num <= 0 || index >= (uint8_t)num) return false;
  if (esp_ble_remove_bond_device(list[index].bd_addr) != ESP_OK) return false;

  _generation++;
  _dirty = true;
  return true;
}

inline void BleAccess::_reconcileSlots(uint8_t bonds) {
  /*
     The counter required by the specification, demoted to a mirror.

     CONFIG_BT_SMP_MAX_BONDS is 15, so the stack will cheerfully store a third
     bond -- this module's policy is the only gate, and a gate that reads a
     cached number can be walked around by a power cut landing between the
     stack writing a bond and us committing the count.  So every decision reads
     esp_ble_get_bond_device_num() live and this only keeps the record straight.
  */
  if (!_nvs) return;
  uint8_t cached = _nvs->slots();
  if (cached == bonds) return;
  Serial.printf("BLE slot counter %u -> %u (stack is authoritative)\r\n",
                (unsigned)cached, (unsigned)bonds);
  _nvs->setSlots(bonds);
}

// --------------------------------------------------------------- whitelist

inline void BleAccess::_clearWhitelist() {
  for (uint8_t i = 0; i < _wlCount; i++)
    esp_ble_gap_update_whitelist(false, _wlAddr[i], _wlType[i]);
  _wlCount = 0;
}

inline void BleAccess::_rebuildWhitelist(uint8_t bonds) {
  _clearWhitelist();
  if (bonds == 0) return;

  esp_ble_bond_dev_t list[BLE_ACCESS_MAX_BONDS + 2];
  int num = (int)(sizeof(list) / sizeof(list[0]));
  if (esp_ble_get_bond_device_list(&num, list) != ESP_OK) return;

  for (int i = 0; i < num && _wlCount < BLE_ACCESS_MAX_BONDS; i++) {
    esp_bd_addr_t          addr;
    esp_ble_wl_addr_type_t type = BLE_WL_ADDR_TYPE_PUBLIC;

    if (list[i].bond_key.key_mask & ESP_BLE_ID_KEY_MASK) {
      // The identity address behind the rotating one.  Trap 2:
      // BLEDevice::whiteListAdd() would file this as PUBLIC whatever it is, and
      // a phone's identity address is almost always random-static -- so the
      // entry would sit in the controller matching nothing at all.
      memcpy(addr, list[i].bond_key.pid_key.static_addr, sizeof(esp_bd_addr_t));
      type = (list[i].bond_key.pid_key.addr_type == BLE_ADDR_TYPE_PUBLIC)
                 ? BLE_WL_ADDR_TYPE_PUBLIC
                 : BLE_WL_ADDR_TYPE_RANDOM;
    } else {
      // No IRK was exchanged, so there is nothing to resolve and the connection
      // address is the best we have.  A peer that rotates its address will not
      // match this, which is exactly why setRespEncryptionKey asks for ID_KEY.
      memcpy(addr, list[i].bd_addr, sizeof(esp_bd_addr_t));
    }

    if (esp_ble_gap_update_whitelist(true, addr, type) != ESP_OK) continue;
    memcpy(_wlAddr[_wlCount], addr, sizeof(esp_bd_addr_t));
    _wlType[_wlCount] = type;
    _wlCount++;
  }
}

// Does this connection address appear in the bond list as-is?  Only true for a
// peer that connects from its identity address; a phone using a rotating one
// will not match, which is why this is one test of three rather than the test.
inline bool BleAccess::_addrIsBonded(const esp_bd_addr_t addr) const {
  esp_ble_bond_dev_t list[BLE_ACCESS_MAX_BONDS + 2];
  int num = (int)(sizeof(list) / sizeof(list[0]));
  if (esp_ble_get_bond_device_list(&num, list) != ESP_OK) return true;  // unsure: keep it
  for (int i = 0; i < num; i++) {
    if (memcmp(list[i].bd_addr, addr, sizeof(esp_bd_addr_t)) == 0) return true;
    if ((list[i].bond_key.key_mask & ESP_BLE_ID_KEY_MASK) &&
        memcmp(list[i].bond_key.pid_key.static_addr, addr, sizeof(esp_bd_addr_t)) == 0)
      return true;
  }
  return false;
}

/*
   Evict links that are holding a slot and cannot use it.

   Three independent reasons to keep a peer, and it only takes one, because the
   asymmetry here is severe: a stranger costs an ACL slot and some connection
   events, while a wrongly evicted phone is a phone that cannot stay connected
   to a device sealed behind a dash.

     - it authenticated on this link
     - its address is in the bond list
     - it has not been here long enough to have finished trying

   The middle test exists because the first depends on ESP_GAP_BLE_AUTH_CMPL_EVT
   firing when a *bonded* central reconnects and encrypts with its stored key
   rather than pairing afresh.  Bluedroid does raise it there, but the cost of
   being wrong about that is exactly the failure above -- so the grace period
   and the address check make it survivable either way.  If a paired phone is
   ever seen dropping about thirty seconds after it reconnects, this is the
   comment to come back to: it means only the first test was ever true.
*/
inline void BleAccess::_dropStrangers() {
  uint32_t now = millis();
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
    if (!_peers[i].used || _peers[i].authenticated) continue;
    if ((uint32_t)(now - _peers[i].since) < BLE_ACCESS_STRANGER_GRACE_MS) continue;
    if (_addrIsBonded(_peers[i].addr)) continue;

    Serial.print("BLE dropping an unauthenticated link: ");
    bleAccessPrintAddr(Serial, _peers[i].addr);
    Serial.print("\r\n");
    esp_ble_gap_disconnect(_peers[i].addr);
  }
}

// --------------------------------------------------------------- policy

inline void BleAccess::_applyPolicy() {
  uint8_t bonds = bondCount();
  if (_nvs) _maxBonds = _nvs->maxBonds();
  _reconcileSlots(bonds);

  /*
     The anti-brick invariant, stated here rather than left to emerge from the
     1..2 clamp: no bonds always means open pairing.

     Zero bonds is the factory state and there is no secret to protect.  The
     alternative is one ignition cycle away -- erase the bonds on stage 2,
     switch the car off before pairing anything, and the board comes back
     advertising whitelist-only with an empty whitelist.  That is invisible to
     every phone forever, in a sealed box, and recoverable only by reflash.
  */
  const bool open = (bonds == 0) || (bonds < _maxBonds);

  _adv->stop();
  if (open) {
    _clearWhitelist();
    _adv->setScanFilter(false, false);
    _lockedDown  = false;
    _pairingOpen = true;
  } else {
    _rebuildWhitelist(bonds);
    // Belt and braces for the same invariant: never configure a filter policy
    // that matches nothing.  If the whitelist came back empty the entries did
    // not take, and staying visible is far less bad than disappearing.
    if (_wlCount > 0) {
      _adv->setScanFilter(true, true);
      _lockedDown = true;
    } else {
      Serial.println("BLE lockdown declined: whitelist is empty, staying visible");
      _adv->setScanFilter(false, false);
      _lockedDown = false;
    }
    _pairingOpen = false;
  }
  // start() re-reads the advertising parameters, which is why the filter change
  // has to be sandwiched in a stop/start rather than set on the fly.
  _adv->start();

  if (!open) _dropStrangers();
  _publishState(bonds);
}

inline void BleAccess::_publishState(uint8_t bonds) {
  if (!_stateCh) return;
  uint8_t s[BLE_ACCESS_STATE_LEN];
  s[BLE_ACCESS_ST_BONDS]      = bonds;
  s[BLE_ACCESS_ST_MAXBONDS]   = _maxBonds;
  s[BLE_ACCESS_ST_ARMED]      = _armed ? 1 : 0;
  s[BLE_ACCESS_ST_PAIRING]    = _pairingOpen ? 1 : 0;
  s[BLE_ACCESS_ST_GENERATION] = _generation;
  s[BLE_ACCESS_ST_RESULT]     = _result;
  s[BLE_ACCESS_ST_RESULT_SEQ] = _resultSeq;
  s[BLE_ACCESS_ST_BUSMODE]    = _busMode;
  s[BLE_ACCESS_ST_ACCESSORY]  = _accessory;
  _stateCh->setValue(s, sizeof(s));
  _stateCh->notify();
}

inline void BleAccess::setArmedFlag(bool v) { _armed = v; _dirty = true; }

// --------------------------------------------------------------- bus mode

inline bool BleAccess::takeBusModeRequest(uint8_t &want) {
  if (!_busModeReq) return false;
  _busModeReq = false;
  want        = _busModeWant;
  return true;
}

inline void BleAccess::reportBusMode(uint8_t mode) {
  // Guarded, not unconditional: _dirty drives a full advertising stop/start in
  // _applyPolicy(), and a mirror that re-dirtied itself on every loop pass
  // would restart the advert several hundred times a second.
  if (_busMode == mode) return;
  _busMode = mode;
  _dirty   = true;
}

inline void BleAccess::reportAccessory(uint8_t on) {
  /*
     The guard above was a warning.  This is the case it was warning about.

     A bus mode changes when somebody asks for one -- a handful of times in a
     session.  The accessory line is sampled on every pass of loop(), so an
     unguarded mirror here would not merely be wasteful: it would hold _dirty
     high permanently and tear the advertising down and back up several hundred
     times a second, for a byte that changes twice a day.
  */
  if (_accessory == on) return;
  _accessory = on;
  _dirty     = true;
}

// --------------------------------------------------------------- recovery pin

inline void BleAccess::_pollResetPin() {
  if (_resetPin < 0) return;

  if (digitalRead((uint8_t)_resetPin) != LOW) {
    _resetHeld  = false;
    _resetFired = false;               // released; it may fire again
    return;
  }

  if (_resetFired) return;             // one wipe per hold, not one per pass

  uint32_t now = millis();
  if (!_resetHeld) { _resetHeld = true; _resetSince = now; return; }
  if ((uint32_t)(now - _resetSince) < BLE_ACCESS_RESET_HOLD_MS) return;

  _resetFired = true;
  eraseAllBonds("recovery pin held to ground");
}

/*
   Why an authentication result is worth printing at all, and why to USB.

   Every characteristic on this board is ENC_MITM, so a peer that fails to
   authenticate cannot read the BLE console -- sending the explanation over the
   pipe the failure just closed would be writing it to nobody.  USB is the only
   place it can land, which is why the passkey goes there and nowhere else too.

   Before this existed the board said nothing at all when a phone was turned
   away, and the two failures that actually happen -- a wrong passkey, and a
   phone still holding a key for bonds that were erased here -- were
   indistinguishable from a wiring or firmware fault.
*/
inline void BleAccess::_reportAuth() {
  if (!_authPending) return;

  // Read then clear, matching the command queue below it.
  const bool    ok     = _authOk;
  const uint8_t reason = _authReason;
  esp_bd_addr_t addr;
  memcpy(addr, _authAddr, sizeof(esp_bd_addr_t));
  _authPending = false;

  if (ok) {
    Serial.print("BLE authenticated ");
    bleAccessPrintAddr(Serial, addr);
    Serial.print("\r\n");
    return;
  }

  Serial.print("BLE authentication FAILED for ");
  bleAccessPrintAddr(Serial, addr);
  Serial.print("\r\n");

  /*
     Raw, and deliberately not decoded into a name.

     esp_ble_auth_cmpl_t documents this field as "the HCI reason/error code",
     but Bluedroid also routes SMP Pairing Failed reasons through it, and the
     two number spaces overlap: 0x06 is "PIN or Key Missing" as an HCI code and
     "Encryption Key Size" as an SMP one.  Neither enum is in the public SDK
     headers -- only the private stack ones, which are not shipped -- so a
     lookup table here would have to guess which space the value came from and
     would print a confident wrong answer a good part of the time.  The number
     with the bond check under it is what identifies the failure.
  */
  Serial.printf("  reason 0x%02X\r\n", (unsigned)reason);

  // _addrIsBonded() answers true when it cannot tell, so this only fires when
  // the bond list was actually read and actually lacks the peer.
  if (!_addrIsBonded(addr)) {
    Serial.println("  no bond is held here for that address, so either:");
    Serial.printf("    - a new pairing was refused: the passkey is %06u, USB only\r\n",
                  (unsigned)BLE_ACCESS_PASSKEY);
    Serial.println("    - or the peer thinks it is already paired.  Bonds erased here");
    Serial.println("      do not erase its copy; forget this board in its Bluetooth");
    Serial.println("      settings and pair again.  Only it can drop the key it kept.");
  }
}

// --------------------------------------------------------------- loop

inline void BleAccess::poll() {
  _pollResetPin();
  _reportAuth();

  if (_cmdPending) {
    const uint8_t op = _cmdOp, arg = _cmdArg;
    _cmdPending = false;

    switch (op) {
      case BLE_ACCESS_OP_SET_MAX_BONDS:
        if (arg < BLE_ACCESS_MIN_BONDS || arg > BLE_ACCESS_MAX_BONDS) {
          _setResult(BLE_ACCESS_ERR_OUT_OF_RANGE);
        } else if (arg < bondCount()) {
          // Refuse rather than evict.  Shrinking below the number of enrolled
          // phones means choosing one to throw away, and there is no basis on
          // which to choose that is not "lock the owner out of their own car".
          _setResult(BLE_ACCESS_ERR_WOULD_EVICT);
        } else if (_nvs && _nvs->setMaxBonds(arg)) {
          _maxBonds = _nvs->maxBonds();
          _setResult(BLE_ACCESS_OK);
        } else {
          _setResult(BLE_ACCESS_ERR_OUT_OF_RANGE);
        }
        break;

      case BLE_ACCESS_OP_FORGET_PEER:
        _setResult(forgetPeer(arg) ? BLE_ACCESS_OK : BLE_ACCESS_ERR_NO_SUCH_PEER);
        break;

      case BLE_ACCESS_OP_SET_BUS_MODE:
        // Validated here, applied elsewhere -- and deliberately *not* given a
        // result yet.  The verdict on a mode change is whatever the CAN
        // controller says, which the sketch finds out a loop pass later; a
        // result published now would be this module guessing on the silicon's
        // behalf, and the app waits on the result sequence number to decide
        // whether the toggle took.
        if (arg > 1) { _setResult(BLE_ACCESS_ERR_OUT_OF_RANGE); break; }
        _busModeWant = arg;
        _busModeReq  = true;
        break;

      default:
        _setResult(BLE_ACCESS_ERR_BAD_REQUEST);
        break;
    }
  }

  // If the console's session left while another authenticated phone is still
  // attached, hand it over rather than leaving the board mute to someone who
  // is connected and typing.
  if (_console && !_console->hasSession()) {
    for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
      if (_peers[i].used && _peers[i].authenticated) {
        _console->claimSession(_peers[i].connId);
        break;
      }
    }
  }

  // Re-checked every pass while locked down, not only on the transition into
  // it: a stranger that connects and simply sits there produces no further
  // event to make the policy dirty, and the grace period means the transition
  // pass is usually too early to act on it anyway.
  if (_lockedDown) _dropStrangers();

  if (!_dirty) return;
  _dirty = false;
  _applyPolicy();
}

// --------------------------------------------------------------- from the BLE task

inline int8_t BleAccess::_peerBySlot(uint16_t connId) const {
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++)
    if (_peers[i].used && _peers[i].connId == connId) return (int8_t)i;
  return -1;
}

inline void BleAccess::_onConnect(uint16_t connId, esp_bd_addr_t addr) {
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
    if (_peers[i].used) continue;
    _peers[i].used          = true;
    _peers[i].authenticated = false;
    _peers[i].connId        = connId;
    _peers[i].since         = millis();
    memcpy(_peers[i].addr, addr, sizeof(esp_bd_addr_t));
    break;
  }
  _dirty = true;
}

inline void BleAccess::_onDisconnect(uint16_t connId) {
  int8_t i = _peerBySlot(connId);
  if (i >= 0) _peers[i].used = false;
  _dirty = true;
}

inline void BleAccess::_onMtu(uint16_t connId, uint16_t mtu) {
  (void)connId; (void)mtu;            // the console tracks its own session's MTU
}

inline void BleAccess::_onAuth(esp_bd_addr_t addr, bool success, uint8_t failReason) {
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
    if (!_peers[i].used) continue;
    if (memcmp(_peers[i].addr, addr, sizeof(esp_bd_addr_t)) != 0) continue;
    _peers[i].authenticated = success;
  }

  memcpy(_authAddr, addr, sizeof(esp_bd_addr_t));
  _authOk      = success;
  _authReason  = success ? 0 : failReason;
  _authPending = true;

  _generation++;                      // a bond may have just been written
  _dirty = true;
}

inline bool BleAccess::_onSecurityRequest() {
  // Live from the stack, never from the cached slot counter.  An already-bonded
  // central reconnecting encrypts with its stored key and never reaches here,
  // so this only ever answers a genuine new pairing.
  return bondCount() < _maxBonds;
}

inline void BleAccess::_onCtrlWrite(const uint8_t *data, size_t n) {
  if (n < 2) { _setResult(BLE_ACCESS_ERR_BAD_REQUEST); return; }
  // Queued, not executed: removing a bond and committing NVS have no business
  // running on the BLE task inside a GATT callback.
  _cmdOp      = data[0];
  _cmdArg     = data[1];
  _cmdPending = true;
  _dirty      = true;
}

// --------------------------------------------------------------- reporting

inline void BleAccess::report(Print &out) {
  char b[96];
  uint8_t bonds = bondCount();

  out.print("bonds\r\n");
  snprintf(b, sizeof b, "  used          %u of %u\r\n", bonds, _maxBonds);
  out.print(b);
  snprintf(b, sizeof b, "  slot counter  %u (mirror; the stack is authoritative)\r\n",
           _nvs ? _nvs->slots() : 0);
  out.print(b);
  snprintf(b, sizeof b, "  pairing       %s\r\n",
           _pairingOpen ? "open" : "closed -- bonded devices only");
  out.print(b);
  snprintf(b, sizeof b, "  advertising   %s\r\n",
           _lockedDown ? "whitelist only" : "connectable to anyone");
  out.print(b);
  snprintf(b, sizeof b, "  reset armed   %s\r\n", _armed ? "YES" : "no");
  out.print(b);
  snprintf(b, sizeof b, "  bus mode      %s (as published to the app)\r\n",
           _busMode ? "write" : "listen-only");
  out.print(b);
  snprintf(b, sizeof b, "  last result   %u (seq %u)\r\n", _result, _resultSeq);
  out.print(b);

  /*
     Who owns the console, and what has been thrown away because they do not.

     A second central can connect, read this service and change the bus mode
     while every console line it sends is discarded -- the control
     characteristic has no session check and BleConsole::_onWrite has nothing
     else.  That asymmetry is invisible from the app, which sees a healthy link
     and a board that answers some commands and ignores others, so the counter
     BleConsole has always kept is finally printed somewhere.
  */
  if (_console) {
    if (_console->hasSession()) {
      snprintf(b, sizeof b, "  console       held by conn %u\r\n",
               (unsigned)_console->session());
    } else {
      snprintf(b, sizeof b, "  console       unclaimed\r\n");
    }
    out.print(b);
    snprintf(b, sizeof b, "  rejected      %lu console write(s) from a peer without it\r\n",
             (unsigned long)_console->rejectedWrites());
    out.print(b);
  }

  esp_ble_bond_dev_t list[BLE_ACCESS_MAX_BONDS + 2];
  int num = (int)(sizeof(list) / sizeof(list[0]));
  if (esp_ble_get_bond_device_list(&num, list) != ESP_OK || num <= 0) {
    out.print("  no bonded devices\r\n");
    return;
  }
  for (int i = 0; i < num; i++) {
    snprintf(b, sizeof b, "  [%d] ", i);
    out.print(b);
    bleAccessPrintAddr(out, list[i].bd_addr);
    // Whether an identity key was exchanged decides whether this peer can be
    // matched by the whitelist at all once it starts rotating its address.
    out.print((list[i].bond_key.key_mask & ESP_BLE_ID_KEY_MASK)
                  ? "  (identity key held)\r\n"
                  : "  (NO identity key -- whitelist cannot resolve it)\r\n");
  }
}

inline void BleAccess::reportWhitelist(Print &out) {
  char b[64];
  snprintf(b, sizeof b, "whitelist -- %u entr%s\r\n",
           _wlCount, _wlCount == 1 ? "y" : "ies");
  out.print(b);
  if (_wlCount == 0) {
    out.print("  empty; advertising stays open regardless of the bond count\r\n");
    return;
  }
  for (uint8_t i = 0; i < _wlCount; i++) {
    out.print("  ");
    bleAccessPrintAddr(out, _wlAddr[i]);
    out.print(_wlType[i] == BLE_WL_ADDR_TYPE_PUBLIC ? "  public\r\n" : "  random\r\n");
  }
}

#else   // ---------------------------------------------------- host / AVR stub

class BleAccessNvs {
public:
  void    begin() {}
  uint8_t maxBonds() { return bleAccessClampBonds(_max); }
  bool    setMaxBonds(uint8_t v) {
    if (v < BLE_ACCESS_MIN_BONDS || v > BLE_ACCESS_MAX_BONDS) return false;
    _max = v;
    return true;
  }
  uint8_t slots() { return _slots; }
  void    setSlots(uint8_t v) { _slots = v; }
  bool    armed() { return _armed; }
  void    setArmed(bool v) { _armed = v; }

private:
  uint8_t _max   = BLE_ACCESS_DEFAULT_MAX_BONDS;
  uint8_t _slots = 0;
  bool    _armed = false;
};

class BleAccess {
public:
  bool    begin(const char *, BleAccessNvs &, BleConsole &, int8_t = -1) { return false; }
  void    poll() {}
  uint8_t bondCount() const { return 0; }
  uint8_t maxBonds() const { return BLE_ACCESS_DEFAULT_MAX_BONDS; }
  bool    pairingOpen() const { return true; }
  void    eraseAllBonds(const char *) {}
  bool    forgetPeer(uint8_t) { return false; }
  void    setArmedFlag(bool) {}
  bool    armedFlag() const { return false; }
  bool    takeBusModeRequest(uint8_t &) { return false; }
  void    reportBusMode(uint8_t) {}
  void    setCommandResult(uint8_t) {}
  void    report(Print &out) { out.write("bonds: not on this build\r\n"); }
  void    reportWhitelist(Print &out) { out.write("whitelist: not on this build\r\n"); }

  /*
     The one stub that records rather than swallows.

     What the accessory byte is worth testing for is *when* it moves, not what
     it contains: the sketch must report the debounced line and not the raw pin,
     or the icon blinks off every time the engine cranks.  That is a timing
     property of leader.ino, which the host integration suite already drives
     through a full debounce window -- but only if it can see what was reported.
  */
  void    reportAccessory(uint8_t on) { _accessory = on; }
  uint8_t lastAccessory() const { return _accessory; }

private:
  uint8_t _accessory = 0;
};

#endif
#endif
