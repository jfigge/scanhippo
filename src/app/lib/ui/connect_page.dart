import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';

import '../ble/leader_link.dart';
import '../sniffer/tag_library.dart';
import '../theme.dart';
import 'console_page.dart';
import 'settings_page.dart';

/// Finds the board and hands off to the console.
///
/// It reports the number of devices it rejected as well as the ones it kept.
/// That single number separates the two failures that otherwise look identical
/// from the sofa: "Bluetooth is not really scanning" and "scanning fine, the
/// board is not advertising".
class ConnectPage extends StatefulWidget {
  const ConnectPage({super.key});

  @override
  State<ConnectPage> createState() => _ConnectPageState();
}

class _ConnectPageState extends State<ConnectPage> {
  final LeaderLink _link = LeaderLink();

  /// Opened once, here, and handed down — never per screen.
  ///
  /// It is a file on disk with debounced writes, so two instances would be two
  /// writers racing for the same path. Null on the phone builds: the tag
  /// library exists for the sniffer grid, and the grid is Mac-only.
  TagLibrary? _tags;

  StreamSubscription<List<ScanResult>>? _scanSub;
  StreamSubscription<BluetoothAdapterState>? _adapterSub;
  StreamSubscription<bool>? _scanningSub;

  BluetoothAdapterState _adapter = BluetoothAdapterState.unknown;
  List<ScanResult> _found = const [];
  int _otherDevices = 0;
  bool _scanning = false;
  bool _supported = true;

  @override
  void initState() {
    super.initState();
    _link.addListener(_onLink);
    _init();
  }

  Future<void> _init() async {
    if (isDesktopBuild) {
      // Failing to open it must not stop the app finding the board: a console
      // that works without a tag library is far better than neither.
      try {
        final tags = await TagLibrary.open();
        if (mounted) setState(() => _tags = tags);
      } on Exception catch (e) {
        debugPrint('scanhippo: could not open the tag library: $e');
      }
    }

    // isSupported does not return false when there is no platform
    // implementation at all — it throws UnsupportedError. A desktop build
    // without the plugin, or a test harness, lands here, and an uncaught Error
    // in initState takes the whole screen down. Any failure to interrogate the
    // radio means the same thing to the user, so treat them alike.
    try {
      _supported = await FlutterBluePlus.isSupported;
    } catch (_) {
      _supported = false;
    }
    if (!mounted) return;
    if (!_supported) {
      setState(() {});
      return;
    }

    _adapterSub = FlutterBluePlus.adapterState.listen((s) {
      if (!mounted) return;
      setState(() => _adapter = s);
      if (s == BluetoothAdapterState.on && _found.isEmpty && !_scanning) {
        _startScan();
      }
    });

    _scanningSub = FlutterBluePlus.isScanning.listen((v) {
      if (mounted) setState(() => _scanning = v);
    });

    _scanSub = FlutterBluePlus.onScanResults.listen((results) {
      if (!mounted) return;
      final ours = results.where(LeaderLink.looksLikeLeader).toList()
        ..sort((a, b) => b.rssi.compareTo(a.rssi));
      setState(() {
        _found = ours;
        _otherDevices = results.length - ours.length;
      });
    });
  }

  void _onLink() => setState(() {});

  Future<void> _startScan() async {
    setState(() {
      _found = const [];
      _otherDevices = 0;
    });
    try {
      // Scanning unfiltered and sifting in Dart, rather than passing
      // withServices: a 128-bit UUID and a device name together overflow the
      // 31-byte advertising packet, so on some stacks the board turns up
      // carrying only one of the two things worth matching on.
      await FlutterBluePlus.startScan(timeout: const Duration(seconds: 12));
    } on Exception catch (e) {
      if (mounted) _snack('Scan failed: $e');
    }
  }

  void _snack(String msg) => ScaffoldMessenger.of(context)
      .showSnackBar(SnackBar(content: Text(msg)));

  Future<void> _connect(BluetoothDevice device) async {
    await FlutterBluePlus.stopScan();
    await _link.connect(device);
    if (!mounted) return;

    if (_link.isReady) {
      await Navigator.of(context).push(
        MaterialPageRoute<void>(
          builder: (_) => ConsolePage(link: _link, tags: _tags),
        ),
      );
      // Back from the console: the user disconnected, so look again.
      if (mounted && _adapter == BluetoothAdapterState.on) _startScan();
    } else {
      _snack(_link.error ?? 'Could not connect');
    }
  }

  @override
  void dispose() {
    _scanSub?.cancel();
    _adapterSub?.cancel();
    _scanningSub?.cancel();
    _link.removeListener(_onLink);
    _link.dispose();
    _tags?.dispose();
    FlutterBluePlus.stopScan();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);

    return Scaffold(
      appBar: AppBar(
        title: const Text('scanhippo'),
        actions: [
          if (_scanning)
            const Padding(
              padding: EdgeInsets.only(right: 18),
              child: Center(
                child: SizedBox(
                  width: 16,
                  height: 16,
                  child: CircularProgressIndicator(strokeWidth: 2),
                ),
              ),
            )
          else
            IconButton(
              onPressed: _adapter == BluetoothAdapterState.on ? _startScan : null,
              icon: const Icon(Icons.refresh),
              tooltip: 'Scan again',
            ),
        ],
      ),
      body: _body(p),
    );
  }

  Widget _body(ScanPalette p) {
    if (!_supported) {
      return _message(p, Icons.bluetooth_disabled, 'No Bluetooth LE',
          'This device has no BLE radio the app can use.');
    }
    if (_adapter == BluetoothAdapterState.off) {
      return _message(p, Icons.bluetooth_disabled, 'Bluetooth is off',
          'Turn Bluetooth on to find the leader board.');
    }
    if (_adapter == BluetoothAdapterState.unauthorized) {
      return _message(p, Icons.lock_outline, 'Permission needed',
          'Allow Bluetooth for scanhippo in system settings, then scan again.');
    }

    if (_found.isEmpty) {
      return _message(
        p,
        Icons.radar,
        _scanning ? 'Looking for the board' : 'Board not found',
        _otherDevices > 0
            ? 'Saw $_otherDevices other BLE device${_otherDevices == 1 ? '' : 's'}, '
                'none of them advertising the scanhippo console. '
                'Check the board is powered and not already connected to something else.'
            : 'Nothing on the air yet. The board advertises as "scanhippo" '
                'about every 100 ms once it has booted.',
      );
    }

    return ListView.separated(
      padding: const EdgeInsets.symmetric(vertical: 8),
      itemCount: _found.length,
      separatorBuilder: (_, _) => Divider(height: 1, color: p.rule),
      itemBuilder: (context, i) {
        final r = _found[i];
        final name = r.device.platformName.isNotEmpty
            ? r.device.platformName
            : (r.advertisementData.advName.isNotEmpty
                ? r.advertisementData.advName
                : 'Unnamed device');
        final connecting = _link.state == LinkState.connecting ||
            _link.state == LinkState.discovering;

        return ListTile(
          leading: Icon(Icons.memory, color: p.accent),
          title: Text(name),
          subtitle: Text(
            '${r.device.remoteId.str}   ${r.rssi} dBm',
            style: TextStyle(fontFamily: kMono, fontSize: 12, color: p.muted),
          ),
          trailing: connecting
              ? const SizedBox(
                  width: 18,
                  height: 18,
                  child: CircularProgressIndicator(strokeWidth: 2))
              : const Icon(Icons.chevron_right),
          onTap: connecting ? null : () => _connect(r.device),
        );
      },
    );
  }

  Widget _message(ScanPalette p, IconData icon, String title, String body) {
    return Center(
      child: Padding(
        padding: const EdgeInsets.all(32),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Icon(icon, size: 44, color: p.muted),
            const SizedBox(height: 18),
            Text(title,
                style: TextStyle(
                    fontSize: 19, fontWeight: FontWeight.w600, color: p.ink)),
            const SizedBox(height: 10),
            Text(body,
                textAlign: TextAlign.center,
                style: TextStyle(fontSize: 14.5, height: 1.5, color: p.muted)),
          ],
        ),
      ),
    );
  }
}
