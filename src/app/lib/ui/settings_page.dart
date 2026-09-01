import 'dart:io' show Platform;

import 'package:flutter/material.dart';

import '../ble/leader_link.dart';
import '../sniffer/tag_library.dart';
import '../sniffer/vin.dart';
import '../theme.dart';

/// Settings.
///
/// One switch matters here more than everything else on the screen: whether the
/// board is allowed to transmit. Everything about how it is presented follows
/// from two facts that are easy to design past —
///
///   1. the board decides, not the app. The switch reflects what the board
///      reported, never what was asked for;
///   2. the board forgets. Write mode is not persisted anywhere, so it is gone
///      after a reboot, a brown-out or an ignition cycle, and the switch has to
///      visibly go back to read-only when that happens rather than showing a
///      remembered preference.
class SettingsPage extends StatefulWidget {
  const SettingsPage({super.key, required this.link, this.tags});

  final LeaderLink link;

  /// Absent on iOS: the tag library belongs to the sniffer grid, which is a
  /// Mac-only screen.
  final TagLibrary? tags;

  @override
  State<SettingsPage> createState() => _SettingsPageState();
}

class _SettingsPageState extends State<SettingsPage> {
  bool _busy = false;

  @override
  void initState() {
    super.initState();
    widget.link.addListener(_onChange);
    widget.tags?.addListener(_onChange);
  }

  void _onChange() {
    if (mounted) setState(() {});
  }

  @override
  void dispose() {
    widget.link.removeListener(_onChange);
    widget.tags?.removeListener(_onChange);
    super.dispose();
  }

  Future<void> _setReadOnly(bool readOnly) async {
    setState(() => _busy = true);
    final problem = await widget.link.setBusMode(!readOnly);
    if (!mounted) return;
    setState(() => _busy = false);
    if (problem != null) {
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(content: Text('The board refused: $problem')),
      );
    }
  }

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);

    return Scaffold(
      appBar: AppBar(title: const Text('Settings')),
      body: ListView(
        padding: const EdgeInsets.symmetric(vertical: 8),
        children: [
          _sectionTitle('Bus access', p),
          _readOnlyTile(p),
          if (widget.tags != null) ...[
            const SizedBox(height: 8),
            Divider(height: 1, color: p.rule),
            _sectionTitle('Tag library', p),
            ..._tagLibrarySection(p, widget.tags!),
          ],
        ],
      ),
    );
  }

  Widget _sectionTitle(String text, ScanPalette p) => Padding(
        padding: const EdgeInsets.fromLTRB(20, 18, 20, 6),
        child: Text(
          text.toUpperCase(),
          style: TextStyle(
            fontSize: 11,
            letterSpacing: 1.1,
            fontWeight: FontWeight.w700,
            color: p.muted,
          ),
        ),
      );

  Widget _readOnlyTile(ScanPalette p) {
    final a = widget.link.access;
    final connected = widget.link.isReady;

    // The switch shows the board's state and nothing else. There is no local
    // "intended" value to fall back on, which is precisely what makes it reset
    // itself on reconnect instead of appearing to remember the last session.
    final readOnly = !a.busModeWrite;
    final live = connected && a.busModeKnown;

    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        SwitchListTile(
          value: readOnly,
          onChanged: live && !_busy ? _setReadOnly : null,
          title: const Text('Read-only mode'),
          subtitle: Text(
            switch ((connected, a.busModeKnown)) {
              (false, _) => 'Not connected — reconnect to change this',
              (true, false) =>
                'This board is running firmware from before the bus mode and '
                    'cannot report or change it',
              (true, true) when readOnly =>
                'The board is listening only. It transmits nothing: no frames, '
                    'no ACK bits, no error frames.',
              (true, true) =>
                'The board can transmit on the bus. Scans, fault clearing and '
                    'raw requests all work.',
            },
            style: TextStyle(color: readOnly ? p.muted : p.warn, fontSize: 12.5),
          ),
          secondary: _busy
              ? const SizedBox(
                  width: 20, height: 20,
                  child: CircularProgressIndicator(strokeWidth: 2))
              : Icon(readOnly ? Icons.visibility_outlined : Icons.bolt,
                  color: readOnly ? p.muted : p.warn),
        ),
        Padding(
          padding: const EdgeInsets.fromLTRB(20, 0, 20, 14),
          child: Text(
            'The board comes up read-only on every power-up and never remembers '
            'anything else, so this goes back on by itself after a reboot or an '
            'ignition cycle. What you see here is what the board reported, not '
            'what was last asked for.',
            style: TextStyle(color: p.muted, fontSize: 12, height: 1.45),
          ),
        ),
      ],
    );
  }

  // ------------------------------------------------------------- tag library

  List<Widget> _tagLibrarySection(ScanPalette p, TagLibrary tags) {
    final vehicle = decodeVin(widget.link.vin ?? tags.lastVin);

    return [
      _vehicleTile(p, tags, vehicle),
      RadioGroup<TagScope>(
        groupValue: tags.scope,
        onChanged: (v) => tags.scope = v ?? tags.scope,
        child: Column(
          children: [
            RadioListTile<TagScope>(
              value: TagScope.vin,
              title: const Text('Unique by VIN'),
              subtitle: Text('Tags apply to this exact car only.',
                  style: TextStyle(color: p.muted, fontSize: 12.5)),
            ),
            RadioListTile<TagScope>(
              value: TagScope.vehicleType,
              title: const Text('Unique by vehicle type'),
              subtitle: Text(
                vehicle == null
                    ? 'Tags are shared by every car built to the same pattern.'
                    : 'Shared by every car matching ${vehicle.typeKey} — same '
                        'model, year and trim.',
                style: TextStyle(color: p.muted, fontSize: 12.5),
              ),
            ),
          ],
        ),
      ),
      Padding(
        padding: const EdgeInsets.fromLTRB(20, 4, 20, 16),
        child: Text(
          'This only picks where a new tag goes first; you can still file any '
          'single tag at the other scope. A tag saved against this VIN always '
          'wins over one inherited from the vehicle type, so a car with an '
          'extra module can be corrected without touching the shared library.',
          style: TextStyle(color: p.muted, fontSize: 12, height: 1.45),
        ),
      ),
    ];
  }

  Widget _vehicleTile(ScanPalette p, TagLibrary tags, VehicleIdentity? vehicle) {
    return ListTile(
      leading: Icon(Icons.directions_car_outlined,
          color: vehicle == null ? p.muted : p.accent),
      title: Text(vehicle == null ? 'No vehicle identified' : vehicle.label),
      subtitle: Text(
        vehicle == null
            ? 'Tagging needs a VIN. Turn read-only off and the app will read '
                'one over mode 09, or enter it by hand.'
            : '${vehicle.vin}'
                '${vehicle.checkDigitValid ? '' : '   ·  check digit does not match'}',
        style: TextStyle(
          fontFamily: kMono,
          fontSize: 12,
          color: vehicle != null && !vehicle.checkDigitValid ? p.warn : p.muted,
        ),
      ),
      trailing: Wrap(
        spacing: 4,
        children: [
          IconButton(
            tooltip: 'Read the VIN from the car',
            icon: const Icon(Icons.download_outlined),
            // Mode 09 PID 02 is a request, so it needs write mode. Disabled
            // rather than hidden: the reason it is unavailable is a setting on
            // this same screen, two rows up.
            onPressed: widget.link.isReady && widget.link.access.busModeWrite
                ? widget.link.readVin
                : null,
          ),
          IconButton(
            tooltip: 'Enter a VIN',
            icon: const Icon(Icons.keyboard_outlined),
            onPressed: () => _askForVin(tags),
          ),
        ],
      ),
    );
  }

  /// Typing the VIN off the windscreen.
  ///
  /// The escape hatch that keeps the promise the sniffer grid makes: it is a
  /// listen-mode tool, and none of it should need write access. Reading the VIN
  /// automatically is a convenience, not the only way in.
  Future<void> _askForVin(TagLibrary tags) async {
    final controller = TextEditingController(text: widget.link.vin ?? tags.lastVin ?? '');
    final entered = await showDialog<String>(
      context: context,
      builder: (ctx) => AlertDialog(
        title: const Text('Enter the VIN'),
        content: TextField(
          controller: controller,
          autofocus: true,
          textCapitalization: TextCapitalization.characters,
          maxLength: 17,
          style: const TextStyle(fontFamily: kMono),
          decoration: const InputDecoration(
            hintText: '17 characters, from the windscreen or the door pillar',
          ),
          onSubmitted: (v) => Navigator.of(ctx).pop(v),
        ),
        actions: [
          TextButton(onPressed: () => Navigator.of(ctx).pop(), child: const Text('Cancel')),
          FilledButton(
            onPressed: () => Navigator.of(ctx).pop(controller.text),
            child: const Text('Use it'),
          ),
        ],
      ),
    );
    controller.dispose();
    if (entered == null || !mounted) return;

    final vehicle = decodeVin(entered);
    if (vehicle == null) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(
          content: Text('That is not a 17-character VIN. I, O and Q never appear in one.'),
        ),
      );
      return;
    }
    widget.link.setVin(vehicle.vin);
    tags.lastVin = vehicle.vin;
    if (!vehicle.checkDigitValid) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(
          content: Text(
            'Saved, but the check digit does not match — worth re-reading it. '
            'Not every VIN outside North America carries one.',
          ),
        ),
      );
    }
  }
}

/// Whether this build gets the Mac-only parts: the sniffer grid and the tag
/// library that goes with it.
///
/// The grid is a wide, dense table with eight byte columns and a tag column,
/// scanned by eye while somebody presses pedals — it wants a desk, not a phone
/// held in one hand under a dashboard.
bool get isDesktopBuild => Platform.isMacOS;
