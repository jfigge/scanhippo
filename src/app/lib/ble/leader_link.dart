import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';

import '../sniffer/sniff_event.dart';

/// Result codes the board reports for a control write.
///
/// These exist because an ATT error does not. The ESP32 BLE wrapper answers a
/// write with ESP_GATT_OK from inside the stack, *before* it hands the bytes to
/// the firmware — so every application-level refusal still succeeds at the
/// protocol level, and the verdict has to come back out of band.
const Map<int, String> accessResultNames = <int, String>{
  0: 'ok',
  1: 'value out of range',
  2: 'would evict a bonded phone — forget one first',
  3: 'no bond at that index',
  4: 'malformed request',
  5: 'the CAN controller refused the mode change',
};

/// What the board reports about its own access control.
///
/// The board has no display, so this is the only way to confirm that an arm or
/// cancel sequence registered, or that a control write was accepted.
@immutable
class AccessState {
  const AccessState({
    required this.bondsUsed,
    required this.maxBonds,
    required this.armed,
    required this.pairingOpen,
    required this.generation,
    required this.lastResult,
    required this.lastResultSeq,
    required this.busModeWrite,
    required this.busModeKnown,
    required this.accessoryOn,
    required this.accessoryKnown,
    required this.known,
  });

  final int bondsUsed;
  final int maxBonds;
  final bool armed;
  final bool pairingOpen;

  /// Bumped on every change to the bond list. A "forget peer" write carries an
  /// index into a list whose order shifts after any removal, so a client that
  /// acts on a stale list is deleting the wrong phone.
  final int generation;

  final int lastResult;
  final int lastResultSeq;

  /// False means listen-only: the board's CAN controller is in MCP2515
  /// listen-only mode and drives nothing at all — no frames, no ACK bits, no
  /// error frames. It is the board's state on every power-up and is never
  /// persisted, so this reads false again after any reboot.
  final bool busModeWrite;

  /// Whether the board reported a bus mode at all.
  ///
  /// Kept apart from [busModeWrite] rather than folded into it, because
  /// firmware from before this feature sends a seven-byte packet and the
  /// eighth byte is simply absent. Defaulting that to "listen-only" would draw
  /// a confident safe state the app never actually heard — which is the one
  /// failure a read-only indicator must not have.
  final bool busModeKnown;

  /// Whether the car's accessory line is live — the ignition/ACC sense the
  /// board reads on D8, debounced by the firmware over a full second so that
  /// cranking, which drops the line for a few hundred milliseconds, does not
  /// register as the car being switched off.
  ///
  /// This is the line itself, not the board's parked state. The two differ on
  /// purpose: a connected phone holds the node awake, so it is unparked with
  /// the accessories off far more often than not.
  final bool accessoryOn;

  /// Whether the board reported an accessory state at all.
  ///
  /// Apart from [accessoryOn] for the same reason [busModeKnown] is apart from
  /// [busModeWrite] — firmware from before this feature sends an eight-byte
  /// packet with no ninth byte to read. The indicator draws nothing at all
  /// rather than a confident "off".
  final bool accessoryKnown;

  /// False before the board has reported anything, so the UI can say "unknown"
  /// rather than draw a confident zero.
  final bool known;

  static const AccessState unknown = AccessState(
    bondsUsed: 0,
    maxBonds: 0,
    armed: false,
    pairingOpen: false,
    generation: 0,
    lastResult: 0,
    lastResultSeq: 0,
    busModeWrite: false,
    busModeKnown: false,
    accessoryOn: false,
    accessoryKnown: false,
    known: false,
  );

  /// Nine bytes, laid out by BleAccess.h — eight from firmware that predates
  /// the accessory line, seven from before the bus mode. A packet shorter than
  /// seven is treated as no packet: a partial read would otherwise render as
  /// "0 of 0 bonds", which reads as a wiped board.
  ///
  /// Every field past the seventh byte is guarded on length rather than
  /// defaulted, which is the whole reason the packet can grow by appending.
  static AccessState? parse(List<int> v) {
    if (v.length < 7) return null;
    return AccessState(
      bondsUsed: v[0],
      maxBonds: v[1],
      armed: v[2] != 0,
      pairingOpen: v[3] != 0,
      generation: v[4],
      lastResult: v[5],
      lastResultSeq: v[6],
      busModeWrite: v.length > 7 && v[7] != 0,
      busModeKnown: v.length > 7,
      accessoryOn: v.length > 8 && v[8] != 0,
      accessoryKnown: v.length > 8,
      known: true,
    );
  }
}

/// Connection lifecycle, as the UI needs to see it. `connecting` and
/// `discovering` are kept apart because they fail for different reasons and a
/// user who is told which one stalled can actually do something about it.
enum LinkState { idle, scanning, connecting, discovering, ready, failed }

/// The link to the leader board.
///
/// The board exposes a Nordic UART Service: one characteristic each way,
/// carrying the same line-based console that the USB serial monitor drives. So
/// this class is deliberately thin — it is a pipe, not a protocol. Everything
/// that understands OBD-II lives in the firmware, which means the app cannot
/// drift out of step with the board's idea of the commands.
///
/// Notifications arrive in MTU-sized chunks that have nothing to do with line
/// boundaries, so the one real job here is reassembling them into lines.
class LeaderLink extends ChangeNotifier {
  static final Guid serviceUuid = Guid('6E400001-B5A3-F393-E0A9-E50E24DCCA9E');
  static final Guid rxUuid = Guid('6E400002-B5A3-F393-E0A9-E50E24DCCA9E');
  static final Guid txUuid = Guid('6E400003-B5A3-F393-E0A9-E50E24DCCA9E');

  /// The access-control service. Not advertised — a 128-bit UUID plus the name
  /// already overflows the 31-byte advert, and nothing should be shopping for
  /// this service. It is found after connecting, or not at all: firmware from
  /// before the security layer simply does not have it.
  static final Guid accessUuid = Guid('7A9C0001-1E2B-4C3D-9F60-5B8A2D4E6F01');
  static final Guid accessStateUuid = Guid('7A9C0002-1E2B-4C3D-9F60-5B8A2D4E6F01');
  static final Guid accessCtrlUuid = Guid('7A9C0003-1E2B-4C3D-9F60-5B8A2D4E6F01');

  static const int opSetMaxBonds = 0x01;
  static const int opForgetPeer = 0x02;
  static const int opSetBusMode = 0x03;

  static const String advertisedName = 'scanhippo';

  /// How many console lines to keep. A `mon` session produces a few lines a
  /// second indefinitely, so this has to be bounded or the list view is the
  /// thing that eventually fails.
  static const int maxLines = 2000;

  LinkState _state = LinkState.idle;
  LinkState get state => _state;

  String? _error;
  String? get error => _error;

  BluetoothDevice? _device;
  BluetoothDevice? get device => _device;

  BluetoothCharacteristic? _write;
  bool _writeWithoutResponse = false;
  int _mtu = 23;
  int get mtu => _mtu;

  final List<String> _lines = <String>[];
  List<String> get lines => List.unmodifiable(_lines);

  String _partial = '';

  BluetoothCharacteristic? _ctrl;

  AccessState _access = AccessState.unknown;
  AccessState get access => _access;

  /*
     The sniffer feed.

     A stream rather than another field on this notifier, because the two have
     opposite shapes: the console is a list somebody scrolls, and this is a
     firehose that only matters to whoever is currently looking at the grid. A
     broadcast stream with no listeners drops its events, which is exactly the
     right behaviour for frames nobody is displaying — and it keeps the sniffer
     out of the console page's rebuild path entirely.
  */
  final StreamController<SniffEvent> _sniff =
      StreamController<SniffEvent>.broadcast();
  Stream<SniffEvent> get sniffEvents => _sniff.stream;

  bool _sniffing = false;
  bool get sniffing => _sniffing;

  /// The VIN, once the board has read one.
  ///
  /// Read over standard OBD-II mode 09 PID 02, which is a *request* — so it
  /// needs write mode, and a session that stays listen-only never sees one.
  /// That is why the tag library can also be pointed at a VIN typed in by hand:
  /// the sniffer grid is a listen-mode tool and must not need write access to
  /// be useful.
  String? _vin;
  String? get vin => _vin;

  StreamSubscription<List<int>>? _notifySub;
  StreamSubscription<List<int>>? _accessSub;
  StreamSubscription<BluetoothConnectionState>? _connSub;

  bool get isReady => _state == LinkState.ready;

  void _set(LinkState s, {String? error}) {
    _state = s;
    _error = error;
    notifyListeners();
  }

  void _log(String line) {
    _lines.add(line);
    if (_lines.length > maxLines) {
      _lines.removeRange(0, _lines.length - maxLines);
    }
    notifyListeners();
  }

  /// True for anything worth offering as "the board". The service UUID is the
  /// real test; the name is a fallback because a 128-bit UUID plus a name does
  /// not always fit in a 31-byte advertising packet, and when it does not it is
  /// the UUID that survives in the advert and the name in the scan response.
  static bool looksLikeLeader(ScanResult r) {
    if (r.advertisementData.serviceUuids.contains(serviceUuid)) return true;
    return r.advertisementData.advName == advertisedName ||
        r.device.platformName == advertisedName;
  }

  Future<void> connect(BluetoothDevice target) async {
    await disconnect();

    _device = target;
    _set(LinkState.connecting);

    try {
      // The board stops advertising once connected, so autoConnect would fight
      // the explicit reconnect the UI offers. Keep it manual and visible.
      //
      // NOTE ON THE LICENCE: flutter_blue_plus is not BSD any more. Since v2 it
      // ships under the FlutterBluePlus License, which is free for personal,
      // educational and nonprofit use and *requires a paid commercial licence
      // for any for-profit use*. `License.nonprofit` is the honest declaration
      // while this is a personal project. If scanhippo is ever sold, or shipped
      // by a company, this has to become License.commercial and be paid for —
      // or the package has to be swapped for a permissively licensed one
      // (universal_ble is BSD-3, bluetooth_low_energy is MIT). Deciding that
      // now is much cheaper than deciding it the week before submission.
      await target.connect(
        license: License.nonprofit,
        timeout: const Duration(seconds: 15),
        mtu: 247,
      );

      _connSub = target.connectionState.listen((s) {
        if (s == BluetoothConnectionState.disconnected && _state != LinkState.idle) {
          _log('-- disconnected --');
          _teardownStreams();
          _set(LinkState.idle);
        }
      });

      _set(LinkState.discovering);

      // connect() above asks for 247; what actually got agreed is worth
      // showing in the UI, because a stack that quietly held the line at the
      // 23-byte default explains any sluggishness on its own.
      _mtu = target.mtuNow;

      final services = await target.discoverServices();
      final service = services.where((s) => s.uuid == serviceUuid).firstOrNull;
      if (service == null) {
        throw StateError('device does not expose the scanhippo console service');
      }

      final notify =
          service.characteristics.where((c) => c.uuid == txUuid).firstOrNull;
      final write =
          service.characteristics.where((c) => c.uuid == rxUuid).firstOrNull;
      if (notify == null || write == null) {
        throw StateError('console service is missing a characteristic');
      }

      _write = write;
      // Firmware dropped write-without-response from this characteristic when
      // it became encrypted: under ENC_MITM an unauthenticated WNR is discarded
      // with no ATT error at all, so a phone that had not paired would see a
      // healthy connection that silently ignored every command. This will now
      // read false against current firmware, and stays honest against old.
      _writeWithoutResponse = write.properties.writeWithoutResponse;

      // Pair before touching anything encrypted. On Android this raises the
      // system passkey dialog deterministically; on iOS createBond is not
      // available and the dialog appears on first encrypted access instead,
      // which is what the retry below is for.
      await _ensureBonded(target);

      _notifySub = notify.onValueReceived.listen(_onBytes);
      await _withPairingRetry(() => notify.setNotifyValue(true),
          'subscribe to the console');

      await _attachAccess(services);

      _set(LinkState.ready);
    } on Exception catch (e) {
      _teardownStreams();
      _set(LinkState.failed, error: e.toString());
    } on StateError catch (e) {
      _teardownStreams();
      _set(LinkState.failed, error: e.message);
    }
  }

  /// Android can be told to pair up front. iOS cannot, and throws for it.
  Future<void> _ensureBonded(BluetoothDevice target) async {
    if (defaultTargetPlatform != TargetPlatform.android) return;
    try {
      final current = await target.bondState.first;
      if (current == BluetoothBondState.bonded) return;
      _log('-- pairing: enter the passkey shown on the board\'s USB console --');
      await target.createBond();
    } on Exception catch (e) {
      // Not fatal. If bonding really is required, the encrypted access below
      // fails and says so in terms the user can act on.
      _log('-- pairing: $e --');
    }
  }

  /// Anything encrypted fails once while the OS puts its passkey dialog up.
  ///
  /// The board is DisplayOnly with a static passkey it prints to USB serial and
  /// nowhere else — it cannot be read over BLE, because the console is behind
  /// the very characteristic being subscribed to here.
  Future<void> _withPairingRetry(Future<void> Function() op, String what) async {
    Object? last;
    for (var attempt = 0; attempt < 3; attempt++) {
      try {
        await op();
        return;
      } on Exception catch (e) {
        last = e;
        if (attempt == 0) {
          _log('-- $what needs pairing; waiting for the passkey --');
        }
        await Future<void>.delayed(const Duration(seconds: 2));
      }
    }
    throw StateError('could not $what after pairing: $last');
  }

  /// The access service is optional: firmware from before the security layer
  /// does not have it, and the console still works without it.
  Future<void> _attachAccess(List<BluetoothService> services) async {
    final svc = services.where((s) => s.uuid == accessUuid).firstOrNull;
    if (svc == null) {
      _log('-- no access-control service; this is pre-security firmware --');
      return;
    }

    final state =
        svc.characteristics.where((c) => c.uuid == accessStateUuid).firstOrNull;
    _ctrl = svc.characteristics.where((c) => c.uuid == accessCtrlUuid).firstOrNull;
    if (state == null) return;

    _accessSub = state.onValueReceived.listen(_onAccessBytes);
    await _withPairingRetry(() => state.setNotifyValue(true), 'read the access state');

    // Notifications only fire on change, so take one reading now rather than
    // showing "unknown" until something happens to move.
    _onAccessBytes(await state.read());
  }

  void _onAccessBytes(List<int> v) {
    final parsed = AccessState.parse(v);
    if (parsed == null) return;
    _access = parsed;
    notifyListeners();
  }

  /// Ask the board to change its bond limit. Returns null on success, or a
  /// human-readable reason.
  Future<String?> setMaxBonds(int n) => _control(opSetMaxBonds, n);

  /// Ask the board to allow transmission, or to go back to listening.
  ///
  /// Returns null on success or a human-readable reason. The caller must not
  /// treat a null return as "the toggle is now where I put it" — the answer the
  /// UI draws is [AccessState.busModeWrite], notified by the board, because the
  /// board can also change its own mind (a reboot, a brown-out, an ignition
  /// cycle) with no write from here at all.
  Future<String?> setBusMode(bool write) => _control(opSetBusMode, write ? 1 : 0);

  /// Drop one bonded phone by its index in the board's own list.
  ///
  /// The index is only meaningful against the generation it was read at — the
  /// list reorders after any removal — so this refuses to act on a stale one.
  Future<String?> forgetPeer(int index, {int? generation}) {
    if (generation != null && generation != _access.generation) {
      return Future<String?>.value('the bond list has changed; read it again');
    }
    return _control(opForgetPeer, index);
  }

  Future<String?> _control(int op, int arg) async {
    final ch = _ctrl;
    if (ch == null || !isReady) return 'not connected to an access-capable board';
    if (arg < 0 || arg > 255) return 'value out of range';

    final before = _access.lastResultSeq;
    try {
      await ch.write(<int>[op, arg], withoutResponse: false);
    } on Exception catch (e) {
      return e.toString();
    }

    // A successful write means "delivered", not "accepted": the board answers
    // at the ATT layer before it has looked at the bytes. The verdict arrives
    // as a state notification carrying a higher sequence number, and waiting
    // for that is the only way to tell a refusal from a lost packet.
    final deadline = DateTime.now().add(const Duration(seconds: 3));
    while (DateTime.now().isBefore(deadline)) {
      if (_access.lastResultSeq != before) {
        if (_access.lastResult == 0) return null;
        return accessResultNames[_access.lastResult] ??
            'refused (code ${_access.lastResult})';
      }
      await Future<void>.delayed(const Duration(milliseconds: 50));
    }
    return 'the board did not report a result';
  }

  /// Reassembles notification chunks into whole lines. Chunk boundaries fall
  /// wherever the MTU says, so a line can span several and several can share one.
  void _onBytes(List<int> chunk) {
    _partial += utf8.decode(chunk, allowMalformed: true);
    while (true) {
      final i = _partial.indexOf('\n');
      if (i < 0) break;
      final line = _partial.substring(0, i).replaceAll('\r', '');
      _partial = _partial.substring(i + 1);
      _onLine(line);
    }
    // A very long line with no terminator would otherwise grow without limit.
    if (_partial.length > 4096) _partial = '';
  }

  /// Sorts one console line into the console, the sniffer feed, or both.
  ///
  /// Sniffer rows ride the same pipe as everything else — the firmware has one
  /// console and tees it to USB and BLE alike, which is what stops the app ever
  /// exercising a path the bench has not. They are kept out of [lines] all the
  /// same: at 40 rows a second they would evict the last useful console output
  /// inside a minute, and nobody reads a grid as text.
  void _onLine(String line) {
    if (line.startsWith(SniffEvent.prefix)) {
      final event = SniffEvent.parse(line);
      if (event != null) _sniff.add(event);
      return;
    }

    _captureVin(line);
    _log(line);
  }

  /// Feed one console line as if it had arrived over the air.
  ///
  /// The seam the tests use. Everything interesting about this class happens
  /// between a line arriving and a listener seeing it — the routing of sniffer
  /// rows away from the console log, the VIN capture — and none of it is
  /// reachable without a board otherwise.
  @visibleForTesting
  void debugFeedLine(String line) => _onLine(line);

  /// Feed one access-state packet as if the board had notified it.
  ///
  /// The same seam, for the other pipe. Without it there is no way to reach any
  /// state but [AccessState.unknown] in a test — the field is written only by a
  /// characteristic that needs a real board — so the badges' write-mode and
  /// accessory branches would go permanently uncovered.
  @visibleForTesting
  void debugFeedAccess(List<int> bytes) => _onAccessBytes(bytes);

  /// The board prints `VIN = "..."` when mode 09 PID 02 comes back. Parsing the
  /// console rather than adding a characteristic keeps the one-protocol rule:
  /// the serial monitor sees exactly what the app does.
  void _captureVin(String line) {
    final m = RegExp(r'VIN = "([A-HJ-NPR-Z0-9]{11,17})"').firstMatch(line);
    if (m == null) return;
    final found = m.group(1);
    if (found == null || found == _vin) return;
    _vin = found;
    notifyListeners();
  }

  /// Point the board's sniffer at the bus, or take it off.
  ///
  /// `sniff on` opens the acceptance filters, so it is not something to leave
  /// running: the page that turns it on is responsible for turning it off.
  Future<void> setSniffing(bool on) async {
    if (!isReady) return;
    _sniffing = on;
    notifyListeners();
    await send(on ? 'sniff on' : 'sniff off');
  }

  /// Ask for the VIN. Needs write mode — it is a request on the bus.
  Future<void> readVin() => send('vin');

  /// Use a VIN the user typed, when write mode is not on the table.
  void setVin(String? value) {
    if (value == _vin) return;
    _vin = value;
    notifyListeners();
  }

  Future<void> send(String command) async {
    final target = _write;
    if (target == null || !isReady) return;

    final text = '${command.trim()}\n';
    _log('> ${command.trim()}');

    final bytes = utf8.encode(text);
    final chunk = (_mtu - 3).clamp(20, 512);

    for (var i = 0; i < bytes.length; i += chunk) {
      final end = (i + chunk < bytes.length) ? i + chunk : bytes.length;
      await target.write(
        bytes.sublist(i, end),
        withoutResponse: _writeWithoutResponse,
      );
    }
  }

  void clear() {
    _lines.clear();
    notifyListeners();
  }

  void _teardownStreams() {
    _notifySub?.cancel();
    _notifySub = null;
    _accessSub?.cancel();
    _accessSub = null;
    _connSub?.cancel();
    _connSub = null;
    _write = null;
    _ctrl = null;
    _access = AccessState.unknown;
    _partial = '';
    _sniffing = false;
    // Deliberately not cleared: the VIN identifies the car, not the link, and
    // the tag library wants it again the moment the board reconnects.
  }

  Future<void> disconnect() async {
    _teardownStreams();
    final d = _device;
    _device = null;
    if (d != null) {
      try {
        await d.disconnect();
      } on Exception {
        // Already gone; nothing useful to report.
      }
    }
    if (_state != LinkState.idle) _set(LinkState.idle);
  }

  @override
  void dispose() {
    _teardownStreams();
    _sniff.close();
    super.dispose();
  }
}

extension _FirstOrNull<T> on Iterable<T> {
  T? get firstOrNull => isEmpty ? null : first;
}
