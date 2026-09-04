/*
   BleAccess.h -- who is allowed to talk to this board, and how they get back in.

   The console this sits in front of can clear stored faults, send arbitrary
   request bytes and drive service 08 on a live vehicle bus.  Until now it was
   reachable by anything within radio range.  This module is the door.

   Three things it does, in order of how badly each one goes wrong:

     1. PAIRING.  Static passkey, MITM, LE Secure Connections, bonded.  Every
        characteristic that carries CAN data requires an encrypted and
        authenticated link at the attribute level, so an unauthenticated link
        does not get a partial view -- it gets an empty one.
     2. LOCKDOWN.  Once maxBonds phones are enrolled the board stops advertising
        to anything that is not one of them, and refuses further connections.
     3. RECOVERY.  A device that lives behind a dash with no display and no
        buttons will eventually be holding a bond for a phone that no longer
        exists.  There are two ways back: the fob/ignition sequence in
        ResetTrigger.h, and a pin held to ground.

   Recovery is the part worth being paranoid about, because every failure in 1
   and 2 lands there.  The design rule throughout is that a lockdown mistake
   must be recoverable and an access mistake must not be possible.

   OWNERSHIP.  The server has one callbacks slot and advertising has to follow a
   bond count, so exactly one module can hold each -- and it has to be the one
   enforcing the policy.  This module owns the stack and brings the console up
   as a passenger, rather than the other way round.  begin() is the only entry
   point the sketch needs.

   ---------------------------------------------------------------------------
   WHY THIS FILE IS NOT BLUEDROID ANY MORE, AND WHY THE RADIO IS NEVER TORN DOWN

   A parked node light-sleeps between five-second ticks, and light sleep powers
   the radio down whether the stack agrees or not: this core is built with
   CONFIG_BT_CTRL_MODEM_SLEEP unset and CONFIG_PM_ENABLE unset, so there is no
   modem sleep to coordinate with and no ESP_PM_NO_LIGHT_SLEEP lock to stop the
   sleep happening under the controller.

   The obvious response is to tear the stack down on the way into the sleep and
   build it again on the way out, so that no half-open link, subscription or
   controller state ever crosses a tick.  That is what this file used to do, and
   it is written down here because it is the first thing anyone will think of
   again.  IT DOES NOT WORK ON NIMBLE-ARDUINO 1.4.3.  Parked and idle it ran 68
   cycles clean with a flat heap; a phone connecting during the advertising
   window crashed it every time, through three separate fixes, and each crash
   landed hard enough on the bond store that the phone came back with "failed to
   encrypt the connection" and had to be re-paired.  A cycle that only survives
   while nobody connects is no use on a node whose purpose is being connected to.

   Three distinct faults sat behind that, all of them consequences of calling
   init()/deinit() on a five-second loop rather than once:

     - The host task deletes itself.  nimble_port_run() releases the caller's
       semaphore before it breaks, so deinit() returns with host_task_h still
       set; light sleep then freezes the task one line short of clearing it, and
       the next init() overwrites the handle -- so the stale task's own
       vTaskDelete(host_task_h) kills its replacement.
     - deinit() racing an inbound connection.  Guarding the window on link
       occupancy narrowed it and did not close it.
     - NimBLEDevice::init() calls nvs_flash_init() and, on NO_FREE_PAGES,
       ESP_ERROR_CHECK(nvs_flash_erase()) -- a full wipe of the partition the
       bonds live in.  A panic during a pairing write is enough to reach it.

   So the stack stays built and light sleep takes the radio on its own.  What
   crosses a tick is a GATT database and a bond store, both of which are meant
   to.  Advertising is put back on air after every wake by advertisingRestart(),
   because whether the controller resumes by itself is not documented anywhere
   and two GAP round trips cost a few milliseconds.

   NIMBLE IS STILL THE RIGHT STACK, for a plainer reason than the lifecycle it
   was chosen for: half the flash and 14 KB less static RAM than the core's
   built-in Bluedroid wrapper, and three of that wrapper's four documented traps
   simply do not exist here.  The built-in library could not have done the
   teardown either -- BLEServer and BLEService have no destructors at all, so
   every rebuild leaked about 3.5 KB and the heap was gone in four minutes.

   ---------------------------------------------------------------------------
   FOUR BLUEDROID TRAPS, AND WHAT BECAME OF THEM

   The previous revision of this file documented four silent bugs in the core's
   BLE wrapper.  Three are gone; one survives, and the port added two more.
   Written down because a reader coming from the old file will otherwise assume
   the workarounds were dropped by accident.

     1. GONE.  BLESecurity::setStaticPIN() finished by clearing the MITM and
        BOND bits, so the call order was load-bearing.  NimBLE's
        setSecurityAuth(), setSecurityPasskey() and setSecurityIOCap() are
        independent writes to ble_hs_cfg and order does not matter.
     2. GONE.  BLEDevice::whiteListAdd() hardcoded BLE_WL_ADDR_TYPE_PUBLIC --
        its own source called it "HACK!!!" -- so a bonded iPhone's random-static
        identity address was filed as an entry matching nothing.  NimBLE copies
        the type off the address (wlAddr.type = it.getType()), and
        getBondedAddress() already hands back the resolved identity address, so
        the whole workaround collapses to one call.
     3. GONE.  Attribute permissions were captured at BLEService::start(), so a
        setAccessPermissions() afterwards was a no-op against an attribute
        already in the database.  NimBLE takes permissions as property flags at
        characteristic creation; there is no window in which to get it wrong.
     4. SURVIVES.  A write is acknowledged before the application sees it, and
        NimBLECharacteristicCallbacks::onWrite() returns void -- so no
        application-level ATT error is reachable here either.  Every rejection
        is therefore still reported through the state characteristic, with a
        sequence number so a client can tell "refused" from "never arrived".

   And two the port introduced, both of which are live:

     5. THE NOTIFY GATE MOVED.  Under Bluedroid the CCCD's write permission was
        the whole gate on the board-to-phone path and the characteristic's read
        permission was inert.  NimBLE is the reverse: the CCCD cannot be created
        by hand (NimBLECharacteristic.cpp asserts on 0x2902) and the one the
        stack makes is registered BLE_ATT_F_READ | BLE_ATT_F_WRITE with no
        security at all -- ble_gatts_clt_cfg_access_locked() checks the flag bits
        and the length and nothing else, so anyone may subscribe.  What stops a
        stranger getting anything is notify() itself, which skips subscribers
        whose link is not encrypted, but only when the characteristic carries
        READ_ENC or READ_AUTHEN.  Those flags went from decorative to
        load-bearing.  See BleConsole.h, which has the same problem on TX.
     6. BOTH CALLBACK OVERLOADS FIRE.  NimBLEServer.cpp:368-369 calls
        onConnect(s) then onConnect(s, desc) for one connection, and
        NimBLECharacteristic.cpp:322-323 does the same for onWrite.  Bluedroid
        double-fired the first but not the second, so the write case is new:
        hooking both would run every control command twice, which for
        BLE_ACCESS_OP_FORGET_PEER means forgetting two phones on one request.
        Only the desc-carrying overload is hooked anywhere in this file.
   LOCKDOWN LOST ITS ENFORCEMENT POINT, AND GAINED A BETTER ONE.  The old file
   said refusing onSecurityRequest() "is not one enforcement point among
   several; it is the enforcement point", because without it Bluedroid's GAP
   handler auto-accepted every pairing request.  NimBLE 1.4.3 has no
   onSecurityRequest callback at all -- it is commented out in the header.  So
   lockdown moved down a layer: the controller refuses the connection outright
   via setScanFilter(true, true), and anything that still arrives while locked
   down and unbonded is disconnected in poll().  That is strictly earlier than
   refusing to pair, but it promotes the whitelist from a discoverability
   control that was allowed to fail into a primary one -- which is why the
   empty-whitelist refusal in _applyPolicy() is the most important branch in
   this file.  A filter configured against an empty controller list does not
   fail open, it fails invisible.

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
   DisplayOnly is a claim about the protocol rather than about the hardware, and
   the number has to reach the owner some other way.  It is logged to the USB
   serial console at boot and *only* there -- once this module is running, the
   BLE console is behind an encrypted characteristic, so a first-time user
   cannot read the passkey over the air before pairing.  USB is the bootstrap.

   Range is 0..999999; the stack silently truncates anything wider.
*/
#define BLE_ACCESS_PASSKEY 726388

#define BLE_ACCESS_DEFAULT_MAX_BONDS 2
#define BLE_ACCESS_MIN_BONDS         1
#define BLE_ACCESS_MAX_BONDS         2

// CONFIG_BT_NIMBLE_MAX_CONNECTIONS is 3 by default in nimconfig.h, so three
// strangers can be parked on links at once even with every attribute locked.
// Bluedroid's equivalent was 4; the number moved with the stack.
#define BLE_ACCESS_MAX_PEERS 3

/*
   How long an unauthenticated link is left alone before it is dropped.

   Generous on purpose.  A stranger holding a link can do nothing -- every
   attribute needs an authenticated connection -- so being slow to evict one
   costs a connection slot and some connection events.  Being *fast* to evict,
   on the other hand, risks throwing off a bonded phone that reconnected with
   its stored key, which is the difference between untidy and broken.

   It is also longer than a park window, deliberately.  A stranger that connects
   during a window is disconnected by the radio going down at the end of it
   anyway, so the grace period only ever runs to completion on a node that is
   awake -- which is the case where a slow eviction costs nothing.
*/
#define BLE_ACCESS_STRANGER_GRACE_MS 30000UL

/*
   How long the recovery pin must be held.  Level-and-hold rather than an edge,
   because the alternative is a chafed wire erasing somebody's bonds on a
   speed bump.

   This is now the primary way back in, not the backstop it was when the fob
   sequence in ResetTrigger.h was expected to carry that load -- the button is
   reachable with the module installed, and it depends on no frame ids anybody
   still has to capture.

   Five seconds rather than three: a deliberate, awkward gesture with an
   irreversible result.

   The hold is only counted while the accessory line is live -- see
   _pollResetPin() -- which is a security rule first and makes the timing safe
   second.  A parked node runs poll() for about a tenth of each tick, and a
   release falling inside a sleep is invisible to it, so two brief taps five
   seconds apart would otherwise read as one five-second hold.  Requiring the
   ignition means this is only ever measured on a node that is awake
   continuously.
*/
#define BLE_ACCESS_RESET_HOLD_MS 5000UL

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

#include <NimBLEDevice.h>
#include <Preferences.h>

// ---------------------------------------------------------------- storage

/*
   The persisted half.  Also satisfies ResetTrigger's Store concept -- armed()
   and setArmed() are the two methods it asks for -- which is why the trigger
   needs no knowledge of NVS and stays host-testable.

   Untouched by the radio lifecycle.  Preferences opens a handle on the NVS
   partition, which has nothing to do with the Bluetooth controller, so this
   survives every teardown and is the one place state is *meant* to cross a
   park tick.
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

class BleAccessServerCallbacks;
class BleAccessCtrlCallbacks;

class BleAccess {
public:
  /*
     Boot-time bring-up.  Everything that must happen exactly once: NVS, the
     recovery pin, the cached policy, and the one allocation of the callback
     objects, and then builds the stack.  Called once; nothing tears it down
     again, so there is no second entry point to keep in step with this one.

     resetPin is an int8_t passed at runtime, not a #define tested with #if.
     On this core Dn is a `static constexpr uint8_t`, not a macro, so the
     preprocessor cannot see it -- and worse, its value differs between the two
     Nano ESP32 pin mappings (D7 is GPIO 7 under Arduino's core and GPIO 10
     under Espressif's).  A #define would compile clean and drive a different
     pin.  -1 means no recovery pin is fitted.
  */
  bool begin(const char *deviceName, BleAccessNvs &nvs, BleConsole &console,
             int8_t resetPin = -1);

  /*
     Advertising interval, in 0.625 ms units.

     Stored as well as applied, because start() re-reads the parameters and
     advertisingRestart() runs after every wake -- so the value has to outlive
     any single stop/start rather than being written onto the advertiser once.

     A parked node wants a much shorter interval than a live one: the window is
     half a second and a connection needs two advertisements inside it.  See
     PARK_ADV_MIN in leader.ino for the arithmetic.
  */
  void setAdvertisingInterval(uint16_t minUnits, uint16_t maxUnits);

  /*
     Put advertising back on air after a light sleep.

     Light sleep takes the radio's clocks whether the controller agrees or not
     -- this core has no modem sleep to coordinate with -- and nothing documents
     whether the controller resumes advertising by itself on the far side.  So
     this is unconditional: two GAP round trips, a few milliseconds, and no
     dependence on an answer nobody has written down.

     Cheap enough to be the whole park cycle.  A full teardown and rebuild costs
     28 ms and, more to the point, cannot survive a phone connecting during the
     window it exists to open.
  */
  void advertisingRestart();

  // Every policy decision lives here, never in a callback.  A flash write or a
  // bond removal on the BLE task would stall the radio, and a decision taken
  // there is one nobody can reconstruct from a console log afterwards.
  void poll();

  NimBLEServer *server() const { return _server; }

  /*
     Link occupancy -- not the same question BleConsole::connected() answers.

     The console reports who owns the pipe.  This reports whether anybody is on
     a link at all, which is what a park window has to test before deciding to
     sleep: a phone that has connected but not yet finished pairing owns no
     session and would otherwise be slept through mid-handshake.

     Not NimBLEServer::getConnectedCount() -- that is a counter maintained
     around the same double-firing callbacks as trap 6, and it has no way to
     distinguish a peer that authenticated from one that merely arrived.
  */
  uint8_t peerCount() const;
  uint8_t authenticatedPeerCount() const;

  /*
     Is the stack holding a link, whatever our own bookkeeping thinks?

     peerCount() counts what onConnect has told us about, and that callback runs
     on the host task -- so between a central completing a connection and this
     module hearing about it there is a window where peerCount() is still zero
     and a link nonetheless exists.  Tearing the stack down in that window means
     calling deinit() on a live connection.

     So the park window asks both, and only sleeps when neither says anybody is
     there.  Costs a redundant check on the common path; saves a teardown racing
     the one event the whole window exists to catch.
  */
  bool linkActive() const;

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

     The sketch owns the CAN controller, and a mode change is a driver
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
  void _onConnect(uint16_t connHandle, const ble_addr_t &addr);
  void _onDisconnect(uint16_t connHandle);
  void _onMtu(uint16_t connHandle, uint16_t mtu);
  void _onAuth(const ble_gap_conn_desc *desc);
  void _onCtrlWrite(const uint8_t *data, size_t n);

private:
  struct Peer {
    bool       used;
    bool       authenticated;
    uint16_t   connHandle;
    uint32_t   since;             // millis() at connect, for the eviction grace
    ble_addr_t addr;              // identity address, resolved where possible
  };

  bool _bringUp();
  void _configureSecurity();
  void _buildService();
  void _applyPolicy();
  void _rebuildWhitelist(uint8_t bonds);
  void _clearWhitelist();
  void _dropStrangers();
  bool _addrIsBonded(const ble_addr_t &addr) const;
  bool _bondedAddr(int index, NimBLEAddress &out) const;
  void _pollResetPin();
  void _reconcileSlots(uint8_t bonds);
  void _publishState(uint8_t bonds);
  void _reportAuth();
  void _setResult(uint8_t r) { _result = r; _resultSeq++; _dirty = true; }
  int8_t _peerBySlot(uint16_t connHandle) const;

  BleAccessNvs         *_nvs     = nullptr;
  BleConsole           *_console = nullptr;
  NimBLEServer         *_server  = nullptr;
  NimBLECharacteristic *_stateCh = nullptr;
  NimBLEAdvertising    *_adv     = nullptr;

  /*
     Owned here, not by the server.  setCallbacks() takes a deleteCallbacks flag
     that defaults to TRUE and ~NimBLEServer honours it, which would hand a
     member of this class to delete.  Hence the explicit false in _bringUp().
  */
  BleAccessServerCallbacks *_serverCb = nullptr;
  BleAccessCtrlCallbacks   *_ctrlCb   = nullptr;   // same lifetime, same reason

  char _name[24] = {0};           // kept for the rebuild; init() needs it again

  bool     _ready = false;
  uint16_t _advMin  = 160;        // 160 * 0.625 ms = 100 ms, the awake default
  uint16_t _advMax  = 160;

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
  NimBLEAddress _wlAddr[BLE_ACCESS_MAX_BONDS];
  uint8_t       _wlCount = 0;

  // Queued from the BLE task, executed in poll().  Removing a bond and
  // committing NVS have no business running inside a GATT callback.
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
  volatile bool _authPending = false;
  volatile bool _authOk      = false;
  ble_addr_t    _authAddr    = {};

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
   Trap 6: both overloads of onConnect and onDisconnect fire for one event
   (NimBLEServer.cpp:368-369 and 400-401).  Only the desc-carrying form is
   hooked -- it is the one that knows who is on the link, which is what
   "disconnect anything that never authenticated" needs, and hooking both would
   double-count every connection into the peer table.

   NimBLE folds pairing into this class as well: there is no separate security
   callbacks object, which is why NimBLEDevice::setSecurityCallbacks() is never
   called here.  That is deliberate and load-bearing -- see the note about
   deinit(true) double-freeing it in the header comment.
*/
class BleAccessServerCallbacks : public NimBLEServerCallbacks {
public:
  BleAccessServerCallbacks(BleAccess *a, BleConsole *c) : _a(a), _c(c) {}

  void onConnect(NimBLEServer *s) override { (void)s; }
  void onConnect(NimBLEServer *s, ble_gap_conn_desc *desc) override {
    (void)s;
    _a->_onConnect(desc->conn_handle, desc->peer_id_addr);
    _c->_onConnect(desc->conn_handle);
  }

  void onDisconnect(NimBLEServer *s) override { (void)s; }
  void onDisconnect(NimBLEServer *s, ble_gap_conn_desc *desc) override {
    (void)s;
    // Deliberately no advertising restart here.  Advertising policy depends on
    // a bond count that must not be read from inside a callback, and the
    // version of this line that used to live in BleConsole re-advertised
    // unconditionally, which was a straight lockdown bypass.
    _a->_onDisconnect(desc->conn_handle);
    _c->_onDisconnect(desc->conn_handle);
  }

  void onMTUChange(uint16_t mtu, ble_gap_conn_desc *desc) override {
    _a->_onMtu(desc->conn_handle, mtu);
    _c->_onMtu(desc->conn_handle, mtu);
  }

  uint32_t onPassKeyRequest() override { return BLE_ACCESS_PASSKEY; }

  void onAuthenticationComplete(ble_gap_conn_desc *desc) override {
    _a->_onAuth(desc);
  }

  bool onConfirmPIN(uint32_t pin) override { (void)pin; return true; }

private:
  BleAccess  *_a;
  BleConsole *_c;
};

/*
   Trap 6 again, and this half is new.  Bluedroid's BLECharacteristic called
   onWrite once; NimBLECharacteristic.cpp:322-323 calls both overloads.  Two
   deliveries of one control write means BLE_ACCESS_OP_FORGET_PEER forgetting
   two phones, or SET_MAX_BONDS applied twice against a bond count that moved in
   between.
*/
class BleAccessCtrlCallbacks : public NimBLECharacteristicCallbacks {
public:
  explicit BleAccessCtrlCallbacks(BleAccess *a) : _a(a) {}

  void onWrite(NimBLECharacteristic *ch) override { (void)ch; }

  void onWrite(NimBLECharacteristic *ch, ble_gap_conn_desc *desc) override {
    (void)desc;
    NimBLEAttValue v = ch->getValue();
    if (v.length()) _a->_onCtrlWrite(v.data(), v.length());
  }
private:
  BleAccess *_a;
};

// --------------------------------------------------------------- inline impl

static inline void bleAccessPrintAddr(Print &out, const ble_addr_t &a) {
  char b[24];
  // ble_addr_t stores the address little-endian, the way the controller sees
  // it.  Printed most-significant first so it matches what a phone's Bluetooth
  // settings and every sniffer show; a reversed address here would look like a
  // different device and send somebody hunting a bond that is right there.
  snprintf(b, sizeof b, "%02X:%02X:%02X:%02X:%02X:%02X",
           a.val[5], a.val[4], a.val[3], a.val[2], a.val[1], a.val[0]);
  out.print(b);
  out.print(a.type == BLE_ADDR_PUBLIC ? " (public)" : " (random)");
}

static inline bool bleAccessAddrEq(const ble_addr_t &a, const ble_addr_t &b) {
  return a.type == b.type && memcmp(a.val, b.val, 6) == 0;
}

inline bool BleAccess::begin(const char *deviceName, BleAccessNvs &nvs,
                             BleConsole &console, int8_t resetPin) {
  _nvs      = &nvs;
  _console  = &console;
  _resetPin = resetPin;

  snprintf(_name, sizeof _name, "%s", deviceName ? deviceName : "scanhippo");

  _nvs->begin();
  _maxBonds = _nvs->maxBonds();
  _armed    = _nvs->armed();

  if (_resetPin >= 0) pinMode((uint8_t)_resetPin, INPUT_PULLUP);

  // Once, not once per wake.  See the deleteCallbacks note on _serverCb.
  if (!_serverCb) _serverCb = new BleAccessServerCallbacks(this, _console);

  // The only place this number is ever printed, and never over the air.
  Serial.printf("BLE passkey %06u -- USB only; it is not readable over BLE\r\n",
                (unsigned)BLE_ACCESS_PASSKEY);

  return _bringUp();
}

// --------------------------------------------------------------- lifecycle

inline bool BleAccess::_bringUp() {
  if (_ready) return true;

  NimBLEDevice::init(_name);

  // Unchanged from the console's own bring-up, and load-bearing: every dBm is
  // paid for on every connection event, and the phone is a metre away.
  NimBLEDevice::setPower(ESP_PWR_LVL_N12);

  _configureSecurity();

  _server = NimBLEDevice::createServer();
  // false: this object is a member of this class, not the server's to free.
  _server->setCallbacks(_serverCb, false);

  /*
     Advertising is not restarted on disconnect.

     NimBLE does this by default, and here it would be a lockdown bypass in the
     same shape as the one deleted from BleConsole: a stranger disconnecting
     would put the radio back on air without the policy below being consulted.
     _applyPolicy() is the only thing that starts advertising in this file.
  */
  _server->advertiseOnDisconnect(false);

  _buildService();
  _console->begin(_server);           // the console is a passenger on this server
  _server->start();

  _adv = NimBLEDevice::getAdvertising();
  _adv->addServiceUUID(BLE_NUS_SERVICE);
  _adv->setScanResponse(true);
  _adv->setMinInterval(_advMin);
  _adv->setMaxInterval(_advMax);

  _ready = true;

  // Advertising starts here and nowhere else, after the whole database exists.
  // A fast central that connects to a half-populated database reads as a phone
  // bug, and nothing here configures a Service Changed indication to fix it up.
  _dirty = false;
  _applyPolicy();
  return true;
}

inline void BleAccess::_configureSecurity() {
  /*
     Three independent writes to ble_hs_cfg, in any order.

     This is trap 1 gone.  Bluedroid's BLESecurity::setStaticPIN() finished by
     setting SC_ONLY -- clearing the MITM and BOND bits it had just been given
     -- so the call order was load-bearing and getting it wrong produced pairing
     that succeeded, prompted for the passkey, and stored no bond: every reboot
     asked again and lockdown never engaged.  Nothing here has that property.
  */
  NimBLEDevice::setSecurityAuth(true, true, true);      // bonding, MITM, SC
  NimBLEDevice::setSecurityPasskey(BLE_ACCESS_PASSKEY);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);

  /*
     ID key in both directions, not just the initiator's.

     It is what makes the peer distribute its IRK, and the IRK is the only thing
     that lets the controller resolve a phone's rotating address back to the
     identity address sitting in the whitelist.  Without it, lockdown locks out
     the owner.  NimBLE's defaults already ask for ENC|ID both ways; stated
     explicitly because the whitelist depends on it and a default is not a
     promise.
  */
  ble_hs_cfg.sm_our_key_dist   = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
  ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
}

inline void BleAccess::_buildService() {
  NimBLEService *svc = _server->createService(BLE_ACCESS_SERVICE);

  /*
     READ_ENC | READ_AUTHEN is the gate, not decoration -- see trap 5.

     On the state characteristic these flags do two jobs: the ATT layer consults
     them for the read, and notify() consults them to decide whether to check
     each subscriber's link is encrypted before pushing an update.  Drop them
     and the CCCD lets anyone subscribe to the bond count, the pairing state and
     the accessory line, which together say whether the car is occupied.
  */
  _stateCh = svc->createCharacteristic(
      BLE_ACCESS_STATE_CHAR,
      NIMBLE_PROPERTY::READ   | NIMBLE_PROPERTY::NOTIFY |
      NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN);

  // Write, not write-without-response.  An unauthenticated write-without-
  // response is dropped with no ATT error at all, which looks from the phone
  // like a working link that ignores you.
  NimBLECharacteristic *ctrl = svc->createCharacteristic(
      BLE_ACCESS_CTRL_CHAR,
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN);
  // Owned here for the same reason as _serverCb: ~NimBLECharacteristic frees
  // its descriptors and never its callbacks.
  if (!_ctrlCb) _ctrlCb = new BleAccessCtrlCallbacks(this);
  ctrl->setCallbacks(_ctrlCb);

  svc->start();
}

// --------------------------------------------------------------- bonds

inline uint8_t BleAccess::bondCount() const {
  if (!_ready) return 0;
  int n = NimBLEDevice::getNumBonds();
  return (n < 0) ? 0 : (uint8_t)n;
}

/*
   getBondedAddress() with the two things wrong with it handled.

   Its bounds test is `index > num_peers` where it means `>=`, so asking for the
   last index plus one reads one past the end of a stack array and hands back
   whatever was there.  And on any failure it returns a default-constructed
   address, which is all zeroes -- a value that would compare equal to another
   failed lookup and let two unknown peers match each other.

   So the count is re-read here rather than trusted from the caller, and an
   all-zero result is rejected outright.
*/
inline bool BleAccess::_bondedAddr(int index, NimBLEAddress &out) const {
  if (!_ready) return false;
  int n = NimBLEDevice::getNumBonds();
  if (index < 0 || n <= 0 || index >= n) return false;

  out = NimBLEDevice::getBondedAddress(index);
  const uint8_t *v = out.getNative();
  for (int i = 0; i < 6; i++) if (v[i]) return true;
  return false;                       // all-zero: the lookup failed
}

inline void BleAccess::eraseAllBonds(const char *why) {
  if (!_ready) {
    Serial.println("BLE bonds NOT erased: the radio is down");
    return;
  }
  NimBLEDevice::deleteAllBonds();
  _clearWhitelist();
  if (_nvs) _nvs->setSlots(0);
  _generation++;
  Serial.printf("BLE bonds erased -- %s\r\n", why ? why : "no reason given");
  _dirty = true;
}

inline bool BleAccess::forgetPeer(uint8_t index) {
  NimBLEAddress a;
  if (!_bondedAddr((int)index, a)) return false;
  if (!NimBLEDevice::deleteBond(a)) return false;

  _generation++;
  _dirty = true;
  return true;
}

inline void BleAccess::_reconcileSlots(uint8_t bonds) {
  /*
     The counter required by the specification, demoted to a mirror.

     The stack will cheerfully store more bonds than policy allows -- this
     module is the only gate, and a gate that reads a cached number can be
     walked around by a power cut landing between the stack writing a bond and
     us committing the count.  So every decision reads the live bond count and
     this only keeps the record straight.
  */
  if (!_nvs) return;
  uint8_t cached = _nvs->slots();
  if (cached == bonds) return;
  Serial.printf("BLE slot counter %u -> %u (stack is authoritative)\r\n",
                (unsigned)cached, (unsigned)bonds);
  _nvs->setSlots(bonds);
}

// --------------------------------------------------------------- whitelist

/*
   Drain, not forget.

   NimBLE keeps its own mirror of the whitelist alongside the controller's, and
   whiteListAdd() silently succeeds without doing anything for an address
   already in that mirror.  So dropping our own count and leaving the mirror
   populated would mean a later rebuild filing nothing with the controller while
   believing it filed everything -- and then advertising with a whitelist filter
   against an empty list, which is a node invisible to every phone rather than
   one that fails loudly.  Hence walking the entries out one at a time.
*/
inline void BleAccess::_clearWhitelist() {
  for (uint8_t i = 0; i < _wlCount; i++) NimBLEDevice::whiteListRemove(_wlAddr[i]);
  _wlCount = 0;
}

inline void BleAccess::_rebuildWhitelist(uint8_t bonds) {
  _clearWhitelist();
  if (bonds == 0) return;

  for (int i = 0; i < (int)bonds && _wlCount < BLE_ACCESS_MAX_BONDS; i++) {
    NimBLEAddress a;
    if (!_bondedAddr(i, a)) continue;

    /*
       Trap 2 gone, in one line.

       Bluedroid's whiteListAdd() filed every entry as PUBLIC -- its own source
       called it "HACK!!!" -- and a phone's identity address is almost always
       random-static, so the entry matched nothing and lockdown locked out the
       owner.  NimBLE copies the type off the address, and getBondedAddress()
       already returns the resolved identity address rather than the connection
       address, so there is nothing left to work around.
    */
    if (!NimBLEDevice::whiteListAdd(a)) continue;
    _wlAddr[_wlCount++] = a;
  }
}

/*
   Is this peer one of ours?

   Under Bluedroid this had to test the connection address and the stored
   identity address separately, because the bond list held both and a phone
   using a rotating address matched neither on its own.  NimBLE resolves the
   address before the callback sees it -- desc->peer_id_addr is the identity
   address whenever an IRK was exchanged -- so one comparison covers it.

   Returns true when it cannot tell.  The asymmetry is deliberate and matches
   _dropStrangers(): a stranger kept costs a connection slot, a bonded phone
   dropped costs the owner their car key.
*/
inline bool BleAccess::_addrIsBonded(const ble_addr_t &addr) const {
  if (!_ready) return true;
  int n = NimBLEDevice::getNumBonds();
  if (n <= 0) return false;

  NimBLEAddress want(addr);
  for (int i = 0; i < n; i++) {
    NimBLEAddress a;
    if (!_bondedAddr(i, a)) return true;      // unsure: keep it
    if (a == want) return true;
  }
  return false;
}

/*
   Evict links that are holding a slot and cannot use it.

   Three independent reasons to keep a peer, and it only takes one, because the
   asymmetry here is severe: a stranger costs a connection slot and some
   connection events, while a wrongly evicted phone is a phone that cannot stay
   connected to a device sealed behind a dash.

     - it authenticated on this link
     - its address is in the bond list
     - it has not been here long enough to have finished trying

   The middle test exists because the first depends on the authentication
   callback firing when a *bonded* central reconnects and encrypts with its
   stored key rather than pairing afresh.  NimBLE does raise it there, but the
   cost of being wrong about that is exactly the failure above -- so the grace
   period and the address check make it survivable either way.  If a paired
   phone is ever seen dropping about thirty seconds after it reconnects, this is
   the comment to come back to: it means only the first test was ever true.
*/
inline void BleAccess::_dropStrangers() {
  if (!_ready || !_server) return;
  uint32_t now = millis();
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
    if (!_peers[i].used || _peers[i].authenticated) continue;
    if ((uint32_t)(now - _peers[i].since) < BLE_ACCESS_STRANGER_GRACE_MS) continue;
    if (_addrIsBonded(_peers[i].addr)) continue;

    Serial.print("BLE dropping an unauthenticated link: ");
    bleAccessPrintAddr(Serial, _peers[i].addr);
    Serial.print("\r\n");
    _server->disconnect(_peers[i].connHandle);
  }
}

// --------------------------------------------------------------- policy

inline void BleAccess::_applyPolicy() {
  if (!_ready || !_adv) return;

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
    /*
       Belt and braces for the same invariant, and now the most important branch
       in the file.

       Under Bluedroid this was a second line of defence behind refusing the
       pairing request.  NimBLE has no onSecurityRequest to refuse, so the
       filter policy *is* the lockdown -- which cuts both ways: a filter
       configured against an empty controller whitelist does not fail open, it
       fails invisible.  Staying visible is far less bad.
    */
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
  if (!_ready || !_stateCh) return;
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

inline void BleAccess::setAdvertisingInterval(uint16_t minUnits, uint16_t maxUnits) {
  if (minUnits == 0 || maxUnits < minUnits) return;   // nonsense; keep what works
  _advMin = minUnits;
  _advMax = maxUnits;
  if (!_ready || !_adv) return;

  // Live change.  start() re-reads the parameters, so the interval only takes
  // effect on a stop/start -- setting it on a running advertiser changes the
  // struct and nothing on the air.
  _adv->stop();
  _adv->setMinInterval(_advMin);
  _adv->setMaxInterval(_advMax);
  _adv->start();
}

inline void BleAccess::advertisingRestart() {
  if (!_ready || !_adv) return;
  _adv->stop();
  _adv->start();
}

inline void BleAccess::setArmedFlag(bool v) { _armed = v; _dirty = true; }

inline bool BleAccess::takeBusModeRequest(uint8_t &want) {
  if (!_busModeReq) return false;
  _busModeReq = false;
  want = _busModeWant;
  return true;
}

inline void BleAccess::reportBusMode(uint8_t mode) {
  if (_busMode == mode) return;
  _busMode = mode;
  _dirty   = true;
}

inline void BleAccess::reportAccessory(uint8_t on) {
  /*
     Guarded, and the guard is the point.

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

// --------------------------------------------------------------- peers

inline uint8_t BleAccess::peerCount() const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) if (_peers[i].used) n++;
  return n;
}

inline bool BleAccess::linkActive() const {
  if (!_ready || !_server) return false;
  return _server->getConnectedCount() > 0;
}

inline uint8_t BleAccess::authenticatedPeerCount() const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++)
    if (_peers[i].used && _peers[i].authenticated) n++;
  return n;
}

// --------------------------------------------------------------- recovery pin

inline void BleAccess::_pollResetPin() {
  if (_resetPin < 0) return;

  /*
     Ignition first, button second.

     Erasing every bond is irreversible from the board's side -- the phones keep
     their copies, and the owner has to forget the device on each of them before
     they can pair again -- so it takes two independent acts by somebody who is
     actually in the car: the accessory line live, and the button held.  A
     parked car in a car park is a button anybody can reach.

     The mirror is used rather than the pin because it is the debounced value
     the parking decision is taken on, and one debounce with two readers beats a
     second one here to keep in step.  Cranking drops the line for a few hundred
     milliseconds; a recovery hold spanning that should not silently restart,
     which is why this resets the hold rather than merely pausing it -- a
     partial hold that survived an unknown gap is exactly the thing the
     level-and-hold rule exists to refuse.

     The cost, stated plainly because it is real: a board whose accessory sense
     has failed cannot be recovered through this pin at all.  That is the trade
     asked for -- the alternative was a bond wipe reachable from outside a
     locked car.
  */
  if (!_accessory) {
    _resetHeld  = false;
    _resetFired = false;
    return;
  }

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

   Every characteristic on this board needs an authenticated link, so a peer
   that fails to authenticate cannot read the BLE console -- sending the
   explanation over the pipe the failure just closed would be writing it to
   nobody.  USB is the only place it can land, which is why the passkey goes
   there and nowhere else too.

   Before this existed the board said nothing at all when a phone was turned
   away, and the two failures that actually happen -- a wrong passkey, and a
   phone still holding a key for bonds that were erased here -- were
   indistinguishable from a wiring or firmware fault.
*/
inline void BleAccess::_reportAuth() {
  if (!_authPending) return;

  const bool ok = _authOk;
  ble_addr_t addr = _authAddr;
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

  // Everything below this line talks to a stack that is not there while parked
  // between windows.  The reset pin is deliberately above it: a recovery hold
  // spanning a sleep should still be counted.
  if (!_ready) return;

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

  /*
     Lockdown, enforced here because there is no longer anywhere earlier to do
     it in software.

     Bluedroid let this module refuse the pairing request outright.  NimBLE has
     no such callback, so the controller's whitelist filter is the first line
     and this is the second: a peer that reached us while we are locked down and
     holds no bond is not going to become useful, and it is occupying one of
     three connection slots.

     Deliberately not in onConnect.  Disconnecting from inside the connect
     callback races the stack's own bookkeeping for that handle, and the bond
     list read this needs is exactly the kind of call that has no business on
     the BLE task.
  */
  if (_lockedDown) {
    for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
      if (!_peers[i].used || _peers[i].authenticated) continue;
      if (_addrIsBonded(_peers[i].addr)) continue;
      Serial.print("BLE refusing a link while locked down: ");
      bleAccessPrintAddr(Serial, _peers[i].addr);
      Serial.print("\r\n");
      if (_server) _server->disconnect(_peers[i].connHandle);
    }
  }

  // If the console's session left while another authenticated phone is still
  // attached, hand it over rather than leaving the board mute to someone who
  // is connected and typing.
  if (_console && !_console->hasSession()) {
    for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
      if (_peers[i].used && _peers[i].authenticated) {
        _console->claimSession(_peers[i].connHandle);
        _console->setSessionAuthenticated(true);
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

inline int8_t BleAccess::_peerBySlot(uint16_t connHandle) const {
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++)
    if (_peers[i].used && _peers[i].connHandle == connHandle) return (int8_t)i;
  return -1;
}

inline void BleAccess::_onConnect(uint16_t connHandle, const ble_addr_t &addr) {
  for (uint8_t i = 0; i < BLE_ACCESS_MAX_PEERS; i++) {
    if (_peers[i].used) continue;
    _peers[i].used          = true;
    _peers[i].authenticated = false;
    _peers[i].connHandle    = connHandle;
    _peers[i].since         = millis();
    _peers[i].addr          = addr;
    break;
  }
  _dirty = true;
}

inline void BleAccess::_onDisconnect(uint16_t connHandle) {
  int8_t i = _peerBySlot(connHandle);
  if (i >= 0) _peers[i].used = false;
  _dirty = true;
}

inline void BleAccess::_onMtu(uint16_t connHandle, uint16_t mtu) {
  (void)connHandle; (void)mtu;        // the console tracks its own session's MTU
}

inline void BleAccess::_onAuth(const ble_gap_conn_desc *desc) {
  if (!desc) return;

  /*
     Authenticated, not merely encrypted.

     NimBLE's own notify gate tests sec_state.encrypted, which a Just Works
     pairing would satisfy.  Pairing here demands MITM, so that combination
     should not exist -- but this flag is what the console's output gate and the
     stranger eviction both read, and neither should inherit an assumption from
     the stack about what a link proved.
  */
  const bool ok = desc->sec_state.encrypted && desc->sec_state.authenticated;

  int8_t i = _peerBySlot(desc->conn_handle);
  if (i >= 0) {
    _peers[i].authenticated = ok;
    // Refresh the stored address: an identity address only becomes known once
    // the IRK has been exchanged, so before this it may still be the rotating
    // one the peer connected from -- and the whitelist is built from identities.
    _peers[i].addr = desc->peer_id_addr;
  }

  if (_console && _console->session() == desc->conn_handle) {
    _console->setSessionAuthenticated(ok);
  }

  _authAddr    = desc->peer_id_addr;
  _authOk      = ok;
  _authPending = true;

  _generation++;                      // a bond may have just been written
  _dirty = true;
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

  out.print("bonds\r\n");
  if (!_ready) {
    out.print("  radio         down -- parked between windows; nothing to read\r\n");
    return;
  }

  uint8_t bonds = bondCount();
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
  snprintf(b, sizeof b, "  peers         %u on links, %u authenticated\r\n",
           peerCount(), authenticatedPeerCount());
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
      snprintf(b, sizeof b, "  console       held by conn %u%s\r\n",
               (unsigned)_console->session(),
               _console->sessionAuthenticated() ? "" : " (NOT authenticated -- output muted)");
    } else {
      snprintf(b, sizeof b, "  console       unclaimed\r\n");
    }
    out.print(b);
    snprintf(b, sizeof b, "  rejected      %lu console write(s) from a peer without it\r\n",
             (unsigned long)_console->rejectedWrites());
    out.print(b);
  }

  if (bonds == 0) { out.print("  no bonded devices\r\n"); return; }
  for (int i = 0; i < (int)bonds; i++) {
    NimBLEAddress a;
    snprintf(b, sizeof b, "  [%d] ", i);
    out.print(b);
    if (!_bondedAddr(i, a)) { out.print("unreadable\r\n"); continue; }
    ble_addr_t raw{};
    raw.type = a.getType();
    memcpy(raw.val, a.getNative(), 6);
    bleAccessPrintAddr(out, raw);
    out.print("\r\n");
  }
}

inline void BleAccess::reportWhitelist(Print &out) {
  char b[64];
  if (!_ready) {
    out.print("whitelist -- radio down; the controller holds nothing while parked\r\n");
    return;
  }
  snprintf(b, sizeof b, "whitelist -- %u entr%s (stack says %u)\r\n",
           _wlCount, _wlCount == 1 ? "y" : "ies",
           (unsigned)NimBLEDevice::getWhiteListCount());
  out.print(b);
  if (_wlCount == 0) {
    out.print("  empty; advertising stays open regardless of the bond count\r\n");
    return;
  }
  for (uint8_t i = 0; i < _wlCount; i++) {
    ble_addr_t raw{};
    raw.type = _wlAddr[i].getType();
    memcpy(raw.val, _wlAddr[i].getNative(), 6);
    out.print("  ");
    bleAccessPrintAddr(out, raw);
    out.print("\r\n");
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

class NimBLEServer;

class BleAccess {
public:
  bool    begin(const char *, BleAccessNvs &, BleConsole &, int8_t = -1) { return false; }
  void    setAdvertisingInterval(uint16_t, uint16_t) {}
  void    advertisingRestart() {}
  void    poll() {}
  uint8_t peerCount() const { return 0; }
  uint8_t authenticatedPeerCount() const { return 0; }
  bool    linkActive() const { return false; }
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
  void    reportAccessory(uint8_t on) { _accessory = on; }
  uint8_t lastAccessory() const { return _accessory; }

private:
  uint8_t _accessory = 0;
};

#endif
#endif
