import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';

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

  StreamSubscription<List<int>>? _notifySub;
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
      _writeWithoutResponse = write.properties.writeWithoutResponse;

      _notifySub = notify.onValueReceived.listen(_onBytes);
      await notify.setNotifyValue(true);

      _set(LinkState.ready);
    } on Exception catch (e) {
      _teardownStreams();
      _set(LinkState.failed, error: e.toString());
    } on StateError catch (e) {
      _teardownStreams();
      _set(LinkState.failed, error: e.message);
    }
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
      _log(line);
    }
    // A very long line with no terminator would otherwise grow without limit.
    if (_partial.length > 4096) _partial = '';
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
    _connSub?.cancel();
    _connSub = null;
    _write = null;
    _partial = '';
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
    super.dispose();
  }
}

extension _FirstOrNull<T> on Iterable<T> {
  T? get firstOrNull => isEmpty ? null : first;
}
