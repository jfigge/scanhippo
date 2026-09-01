import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/material.dart';

import '../ble/leader_link.dart';
import '../sniffer/frame_table.dart';
import '../sniffer/sniff_event.dart';
import '../sniffer/tag_library.dart';
import '../sniffer/vin.dart';
import '../theme.dart';

/// The CAN sniffer grid — one row per message ID, updated in place.
///
/// A reverse-engineering tool rather than a diagnostic one: it exists so that
/// somebody can quieten the bus, press a pedal, and see which ID answered. It
/// works entirely in the board's default listen-only state; nothing on this
/// screen transmits.
///
/// Mac only, and the reason is the table: eight fixed byte columns plus an ID
/// and a tag, read at a glance while your other hand is on a control. That
/// wants a desk.
class SnifferPage extends StatefulWidget {
  const SnifferPage({super.key, required this.link, required this.tags});

  final LeaderLink link;
  final TagLibrary tags;

  @override
  State<SnifferPage> createState() => _SnifferPageState();
}

class _SnifferPageState extends State<SnifferPage> {
  /// How long a changed byte stays lit before it is back to the neutral ground.
  static const Duration fade = Duration(seconds: 3);

  final FrameTable _table = FrameTable();
  StreamSubscription<SniffEvent>? _sub;
  Timer? _repaint;

  @override
  void initState() {
    super.initState();
    _sub = widget.link.sniffEvents.listen((e) => _table.handle(e));
    _table.addListener(_onModel);
    widget.link.addListener(_onModel);
    widget.tags.addListener(_onModel);
    // The board is not sniffing until it is told to, and the acceptance filters
    // it opens to do it are not something to leave open — so this screen owns
    // the session for exactly as long as it is on screen.
    widget.link.setSniffing(true);
  }

  void _onModel() {
    if (!mounted) return;
    setState(() {});
    _ensureRepainting();
  }

  /*
     The fade is time-based, so something has to repaint while nothing is
     arriving.

     Only while there is something to fade, though. A 20 Hz timer that runs for
     the life of the screen would keep a laptop awake to redraw a table that has
     not moved in ten minutes; this one stops as soon as the last highlight has
     gone out and restarts on the next change.
  */
  void _ensureRepainting() {
    if (_repaint != null) return;
    _repaint = Timer.periodic(const Duration(milliseconds: 50), (t) {
      final last = _table.lastChange;
      if (last == null || DateTime.now().difference(last) > fade) {
        t.cancel();
        _repaint = null;
      }
      if (mounted) setState(() {});
    });
  }

  @override
  void dispose() {
    _repaint?.cancel();
    _sub?.cancel();
    _table.removeListener(_onModel);
    widget.link.removeListener(_onModel);
    widget.tags.removeListener(_onModel);
    widget.link.setSniffing(false);
    _table.dispose();
    super.dispose();
  }

  VehicleIdentity? get _vehicle =>
      decodeVin(widget.link.vin ?? widget.tags.lastVin);

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);
    final rows = _table.visible;

    return Scaffold(
      appBar: AppBar(
        title: const Text('CAN sniffer'),
        bottom: PreferredSize(
          preferredSize: const Size.fromHeight(48),
          child: _toolbar(p),
        ),
      ),
      /*
         Header and rows scroll horizontally together, inside one viewport.

         The columns are fixed widths on purpose — a changing byte is only
         obvious if byte 3 is in the same place on every row — so the table has
         a minimum width it cannot be squeezed below. Narrow the window past it
         and the table scrolls sideways rather than the columns creeping out of
         alignment or the tag column collapsing to nothing.
      */
      body: LayoutBuilder(
        builder: (context, constraints) {
          final width = math.max(constraints.maxWidth, _minGridWidth);
          return SingleChildScrollView(
            scrollDirection: Axis.horizontal,
            child: SizedBox(
              width: width,
              child: Column(
                children: [
                  _header(p),
                  Divider(height: 1, color: p.rule),
                  Expanded(child: _grid(p, rows)),
                ],
              ),
            ),
          );
        },
      ),
    );
  }

  Widget _toolbar(ScanPalette p) {
    final hidden = _table.hiddenCount;

    return SingleChildScrollView(
      scrollDirection: Axis.horizontal,
      padding: const EdgeInsets.fromLTRB(14, 0, 14, 8),
      child: Row(
        children: [
          Icon(widget.link.sniffing ? Icons.sensors : Icons.sensors_off,
              size: 18, color: widget.link.sniffing ? p.accent : p.muted),
          const SizedBox(width: 8),
          Text(
            '${_table.rowCount} id${_table.rowCount == 1 ? '' : 's'}'
            '${hidden > 0 ? ',  $hidden hidden' : ''}',
            style: TextStyle(fontFamily: kMono, fontSize: 12, color: p.muted),
          ),
          const SizedBox(width: 24),

          // The noise filter. Labelled for what it does to the grid rather than
          // for what it does to the data, because what it does to the grid is
          // the whole workflow.
          Switch(
            value: _table.hideChanging,
            onChanged: (v) => _table.hideChanging = v,
          ),
          const SizedBox(width: 6),
          Tooltip(
            message: 'While this is on, any message whose bytes move is hidden, '
                'so the constant chatter drains away.\n'
                'Turn it off and the hidden rows stay hidden — that is the '
                'point: now press the pedal and watch what appears.\n'
                'Restore brings them all back.',
            child: Text('Hide changing messages',
                style: TextStyle(fontSize: 13, color: p.inkSoft)),
          ),
          const SizedBox(width: 16),
          TextButton.icon(
            onPressed: hidden == 0 ? null : _table.restoreHidden,
            icon: const Icon(Icons.undo, size: 16),
            label: Text(hidden == 0 ? 'Restore hidden' : 'Restore hidden ($hidden)'),
          ),
          const SizedBox(width: 28),
          _vehicleChip(p),
        ],
      ),
    );
  }

  Widget _vehicleChip(ScanPalette p) {
    final v = _vehicle;
    final scope = widget.tags.scope == TagScope.vin ? 'this car' : 'this model';
    return Tooltip(
      message: v == null
          ? 'Tagging needs a VIN. Settings can read one over mode 09, or take '
              'one typed in.'
          : 'Tags are being saved against $scope.\nVIN ${v.vin}\n'
              'Type key ${v.typeKey}',
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(Icons.directions_car_outlined,
              size: 16, color: v == null ? p.muted : p.accent),
          const SizedBox(width: 6),
          Text(v?.label ?? 'no VIN',
              style: TextStyle(fontSize: 12.5, color: v == null ? p.muted : p.inkSoft)),
        ],
      ),
    );
  }

  Widget _header(ScanPalette p) {
    return Container(
      color: p.surfaceAlt,
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 7),
      child: Row(
        children: [
          SizedBox(width: _idWidth, child: _headText('ID', p)),
          for (var i = 0; i < 8; i++)
            SizedBox(width: _byteWidth, child: Center(child: _headText('$i', p))),
          const SizedBox(width: 12),
          Expanded(child: _headText('TAG', p)),
        ],
      ),
    );
  }

  Widget _headText(String s, ScanPalette p) => Text(
        s,
        style: TextStyle(
          fontFamily: kMono,
          fontSize: 11,
          letterSpacing: 0.8,
          fontWeight: FontWeight.w700,
          color: p.muted,
        ),
      );

  static const double _idWidth = 66;
  static const double _byteWidth = 34;

  // ID + eight byte columns + a tag column wide enough to read a label in.
  static const double _minGridWidth = _idWidth + 8 * _byteWidth + 12 + 180;

  Widget _grid(ScanPalette p, List<FrameRow> rows) {
    if (rows.isEmpty) {
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(40),
          child: Text(
            _table.rowCount == 0
                ? 'Listening. Rows appear as IDs turn up on the bus.'
                : 'Every row is hidden by the noise filter.\n'
                    'Press a control on the car, or restore them.',
            textAlign: TextAlign.center,
            style: TextStyle(color: p.muted, fontSize: 14),
          ),
        ),
      );
    }

    final now = DateTime.now();
    return ListView.builder(
      itemCount: rows.length,
      itemBuilder: (context, i) => _row(p, rows[i], now, i.isOdd),
    );
  }

  Widget _row(ScanPalette p, FrameRow row, DateTime now, bool striped) {
    final tag = widget.tags.tagFor(_vehicle, row.id);
    final override = widget.tags.isOverride(_vehicle, row.id);

    return InkWell(
      onTap: () => _editTag(row),
      child: Container(
        color: striped ? p.surface : Colors.transparent,
        padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 5),
        child: Row(
          children: [
            SizedBox(
              width: _idWidth,
              child: Text(
                SniffFrame(id: row.id, bytes: const []).idLabel,
                style: TextStyle(
                  fontFamily: kMono,
                  fontSize: 13,
                  fontWeight: FontWeight.w600,
                  color: p.ink,
                ),
              ),
            ),
            // Eight columns, always, whatever the DLC. A byte that is not
            // present reads as blank in a column that stays where it was, so a
            // frame that shortens is visible as a gap rather than as the whole
            // row shuffling left.
            for (var i = 0; i < 8; i++)
              SizedBox(width: _byteWidth, child: _byteCell(p, row, i, now)),
            const SizedBox(width: 12),
            Expanded(
              child: Row(
                children: [
                  if (tag != null)
                    Flexible(
                      child: Text(
                        tag,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(fontSize: 13, color: p.ink),
                      ),
                    )
                  else
                    Text('—', style: TextStyle(fontSize: 13, color: p.rule)),
                  if (override) ...[
                    const SizedBox(width: 6),
                    Tooltip(
                      message: 'Saved against this VIN, overriding the shared '
                          'vehicle-type library',
                      child: Icon(Icons.push_pin_outlined, size: 12, color: p.muted),
                    ),
                  ],
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }

  /// One byte, lit green in proportion to how recently it moved.
  ///
  /// Per byte rather than per row: a row is eight columns wide, and knowing
  /// *which* of them answered the pedal is most of the information.
  Widget _byteCell(ScanPalette p, FrameRow row, int index, DateTime now) {
    if (index >= row.bytes.length) return const SizedBox.shrink();

    final changed = row.changedAt(index);
    var heat = 0.0;
    if (changed != null) {
      final age = now.difference(changed).inMilliseconds / fade.inMilliseconds;
      heat = (1.0 - age).clamp(0.0, 1.0);
    }

    return Container(
      margin: const EdgeInsets.symmetric(horizontal: 1),
      padding: const EdgeInsets.symmetric(vertical: 2),
      decoration: BoxDecoration(
        color: p.accent.withValues(alpha: 0.42 * heat),
        borderRadius: BorderRadius.circular(3),
      ),
      child: Center(
        child: Text(
          row.bytes[index].toRadixString(16).toUpperCase().padLeft(2, '0'),
          style: TextStyle(
            fontFamily: kMono,
            fontSize: 13,
            color: p.ink,
            fontWeight: heat > 0.05 ? FontWeight.w700 : FontWeight.w400,
          ),
        ),
      ),
    );
  }

  Future<void> _editTag(FrameRow row) async {
    final vehicle = _vehicle;
    if (vehicle == null) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(
          content: Text(
            'Tags are saved against a vehicle. Set a VIN in Settings first — '
            'read it from the car, or type it in.',
          ),
        ),
      );
      return;
    }

    final existing = widget.tags.tagFor(vehicle, row.id) ?? '';
    final inherited = widget.tags.inheritedTag(vehicle, row.id);
    final controller = TextEditingController(text: existing);
    var scope = widget.tags.scope;

    final saved = await showDialog<bool>(
      context: context,
      builder: (ctx) => StatefulBuilder(
        builder: (ctx, setLocal) => AlertDialog(
          title: Text('Tag ${SniffFrame(id: row.id, bytes: const []).idLabel}'),
          content: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              TextField(
                controller: controller,
                autofocus: true,
                decoration: const InputDecoration(
                  hintText: 'brakes, left indicator, …',
                ),
                onSubmitted: (_) => Navigator.of(ctx).pop(true),
              ),
              const SizedBox(height: 16),
              // Both scopes are always offered, whatever the setting says.
              // The setting picks the default; being able to correct one car
              // without editing the shared library is the point of having two.
              RadioGroup<TagScope>(
                groupValue: scope,
                onChanged: (v) => setLocal(() => scope = v ?? scope),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    RadioListTile<TagScope>(
                      dense: true,
                      contentPadding: EdgeInsets.zero,
                      value: TagScope.vin,
                      title: const Text('Just this car'),
                      subtitle: Text(vehicle.vin,
                          style: const TextStyle(fontFamily: kMono, fontSize: 11)),
                    ),
                    RadioListTile<TagScope>(
                      dense: true,
                      contentPadding: EdgeInsets.zero,
                      value: TagScope.vehicleType,
                      title: const Text('Every car of this type'),
                      subtitle: Text(vehicle.typeKey,
                          style: const TextStyle(fontFamily: kMono, fontSize: 11)),
                    ),
                  ],
                ),
              ),
              if (inherited != null && scope == TagScope.vin)
                Padding(
                  padding: const EdgeInsets.only(top: 8),
                  child: Text(
                    'Overrides the shared tag "$inherited", which stays as it is '
                    'for every other car.',
                    style: const TextStyle(fontSize: 11.5),
                  ),
                ),
            ],
          ),
          actions: [
            TextButton(
                onPressed: () => Navigator.of(ctx).pop(false),
                child: const Text('Cancel')),
            FilledButton(
                onPressed: () => Navigator.of(ctx).pop(true),
                child: const Text('Save')),
          ],
        ),
      ),
    );

    final text = controller.text;
    controller.dispose();
    if (saved != true) return;
    widget.tags.setTag(vehicle, row.id, text, at: scope);
  }
}
