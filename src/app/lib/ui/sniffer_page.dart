import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/material.dart';

import '../ble/leader_link.dart';
import '../sniffer/capture.dart';
import '../sniffer/capture_store.dart';
import '../sniffer/frame_table.dart';
import '../sniffer/replay.dart';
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
/// The screen has two sources. Live, it is fed by the leader's sniffer feed
/// over BLE. In replay it is fed by a capture file instead, and the feed is
/// disconnected — see [_enterReplay]. Both push the same [SniffEvent]s into
/// the same [FrameTable], which is what makes replay behave identically to
/// live: same row aggregation, same tags, same noise filter.
///
/// REPLAY NEVER TRANSMITS. A capture file is a record of a car, not a script
/// for one. Nothing on the replay path reaches [LeaderLink] at all, beyond
/// taking the board *off* the bus while a recording is being watched.
///
/// Mac only, and the reason is the table: eight fixed byte columns plus an ID
/// and a tag, read at a glance while your other hand is on a control. That
/// wants a desk. Capture volume is the second reason — the phone build has no
/// business holding a few thousand records in memory.
class SnifferPage extends StatefulWidget {
  const SnifferPage({
    super.key,
    required this.link,
    required this.tags,
    this.captures = const FileCaptureStore(),
  });

  final LeaderLink link;
  final TagLibrary tags;

  /// Where captures are written and read. Injectable so a test can drive the
  /// capture and replay controls without a macOS file panel.
  final CaptureStore captures;

  @override
  State<SnifferPage> createState() => _SnifferPageState();
}

class _SnifferPageState extends State<SnifferPage> {
  /// How long a changed byte stays lit before it is back to the neutral ground.
  static const Duration fade = Duration(seconds: 3);

  final FrameTable _table = FrameTable();
  final CaptureRecorder _recorder = CaptureRecorder();
  StreamSubscription<SniffEvent>? _sub;
  Timer? _repaint;

  /// The clock behind the recording readout. Separate from [_repaint], which
  /// stops as soon as the grid settles — a recording that is running should
  /// keep counting even if the bus has gone quiet, because a stalled timer
  /// next to a red dot reads as a stalled recording.
  Timer? _recordClock;

  /// Non-null exactly while the grid is showing a capture rather than the bus.
  ReplayPlayer? _player;

  /// A stopped recording that has not been written anywhere yet.
  ///
  /// Held rather than dropped when the save panel is cancelled. A capture can
  /// be minutes of somebody sitting in a car pressing buttons, and losing it
  /// to a mis-aimed Escape key would be a poor trade for the few lines this
  /// costs.
  CaptureFile? _unsaved;

  /// Where the scrubber thumb is being dragged to, while a drag is in flight.
  /// Null the rest of the time, when the thumb simply reports the playhead.
  double? _scrubbing;

  @override
  void initState() {
    super.initState();
    _sub = widget.link.sniffEvents.listen(_onLiveEvent);
    _table.addListener(_onModel);
    _recorder.addListener(_onModel);
    widget.link.addListener(_onModel);
    widget.tags.addListener(_onModel);
    // The board is not sniffing until it is told to, and the acceptance filters
    // it opens to do it are not something to leave open — so this screen owns
    // the session for exactly as long as it is on screen.
    widget.link.setSniffing(true);
  }

  /// One event off the wire.
  ///
  /// Dropped while a capture is playing. The grid is a fold over its input, so
  /// letting live frames land in the middle of a replay would silently corrupt
  /// what the user is looking at with rows from a different moment — and the
  /// one thing this screen must never be is ambiguous about which it is
  /// showing.
  void _onLiveEvent(SniffEvent event) {
    if (_player != null) return;
    _table.handle(event);
    _recorder.add(event);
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
    _recordClock?.cancel();
    _player?.dispose();
    _sub?.cancel();
    _table.removeListener(_onModel);
    _recorder.removeListener(_onModel);
    widget.link.removeListener(_onModel);
    widget.tags.removeListener(_onModel);
    widget.link.setSniffing(false);
    _recorder.dispose();
    _table.dispose();
    super.dispose();
  }

  VehicleIdentity? get _vehicle =>
      decodeVin(widget.link.vin ?? widget.tags.lastVin);

  bool get _replaying => _player != null;

  // ---------------------------------------------------------------- capture

  void _startRecording() {
    _recorder.start();
    // A recording is one of the two things on this screen that keeps running
    // when the bus goes quiet, so it gets a clock of its own.
    _recordClock ??= Timer.periodic(const Duration(seconds: 1), (_) {
      if (mounted) setState(() {});
    });
  }

  Future<void> _stopRecording() async {
    _recordClock?.cancel();
    _recordClock = null;

    // The VIN as it stands *now*, not as it stood when recording started: a
    // session often reads the VIN partway through, and the file should say
    // which car it is whenever the app knows.
    final capture = _recorder.stop(vin: widget.link.vin ?? widget.tags.lastVin);
    if (capture.records.isEmpty) {
      _toast('Nothing was recorded — the bus said nothing while it ran.');
      return;
    }
    setState(() => _unsaved = capture);
    await _saveUnsaved();
  }

  Future<void> _saveUnsaved() async {
    final capture = _unsaved;
    if (capture == null) return;

    final path = await widget.captures.save(
      capture,
      suggestedName: capture.suggestedFileName,
    );
    if (!mounted) return;

    if (path == null) {
      // Kept, not dropped. The toolbar keeps offering it until it is saved or
      // deliberately thrown away.
      _toast('Capture not saved. It is still here — use Save capture.');
      return;
    }
    setState(() => _unsaved = null);
    _toast('Saved ${capture.frameCount} frames to ${_baseName(path)}');
  }

  void _discardUnsaved() {
    setState(() => _unsaved = null);
    _toast('Capture discarded.');
  }

  // ----------------------------------------------------------------- replay

  Future<void> _openReplay() async {
    final capture = await widget.captures.open();
    if (!mounted || capture == null) return;

    if (capture.records.isEmpty) {
      _toast('That file holds no frames this version can read.');
      return;
    }
    _enterReplay(capture);
  }

  void _enterReplay(CaptureFile capture) {
    // Off the bus for the duration. Sniffing holds the acceptance filters
    // open, and there is no reason to leave a car's bus wide open to a screen
    // that has stopped looking at it.
    widget.link.setSniffing(false);

    // The grid is holding live rows from a different car at a different
    // moment. They do not belong under a replay banner.
    _table.clear();

    final player = ReplayPlayer(capture: capture, sink: _table.handle);
    player.addListener(_onModel);
    setState(() => _player = player);
    player.play();
  }

  void _returnToLive() {
    final player = _player;
    if (player == null) return;
    player.pause();
    player.removeListener(_onModel);
    player.dispose();
    setState(() => _player = null);
    _table.clear();
    widget.link.setSniffing(true);
  }

  void _toast(String message) {
    if (!mounted) return;
    ScaffoldMessenger.of(context)
      ..hideCurrentSnackBar()
      ..showSnackBar(SnackBar(content: Text(message)));
  }

  static String _baseName(String path) => path.split('/').last;

  /// `m:ss`, or `h:mm:ss` once a capture runs past an hour.
  static String _clock(Duration d) {
    final s = d.inSeconds;
    final mm = (s ~/ 60) % 60;
    final ss = s % 60;
    if (s >= 3600) {
      return '${s ~/ 3600}:${mm.toString().padLeft(2, '0')}'
          ':${ss.toString().padLeft(2, '0')}';
    }
    return '$mm:${ss.toString().padLeft(2, '0')}';
  }

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);
    final rows = _table.visible;
    final player = _player;

    return Scaffold(
      appBar: AppBar(
        title: Text(_replaying ? 'CAN sniffer — REPLAY' : 'CAN sniffer'),
        // The bar itself changes colour in replay. The banner below says it in
        // words; this says it from the corner of an eye, which is the one that
        // matters when somebody glances up mid-experiment.
        backgroundColor: _replaying ? p.warn : null,
        foregroundColor: _replaying ? Colors.white : null,
        bottom: PreferredSize(
          preferredSize: Size.fromHeight(_replaying ? 96 : 48),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              if (player != null) _replayBanner(p, player),
              _toolbar(p),
            ],
          ),
        ),
      ),
      /*
         Header and rows scroll horizontally together, inside one viewport.

         The columns are fixed widths on purpose — a changing byte is only
         obvious if byte 3 is in the same place on every row — so the table has
         a minimum width it cannot be squeezed below. Narrow the window past it
         and the table scrolls sideways rather than the columns creeping out of
         alignment or the tag column collapsing to nothing.

         The replay chrome sits outside this scroller: a banner that slides off
         the side of a window is a banner that can be missed.
      */
      body: Container(
        // A hard border around the data itself while replaying. Three separate
        // signals — bar, banner, frame — because the one thing this screen must
        // never be ambiguous about is whether these bytes came off a car just
        // now or out of a file.
        decoration: _replaying
            ? BoxDecoration(border: Border.all(color: p.warn, width: 2))
            : null,
        child: LayoutBuilder(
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
      ),
      bottomNavigationBar: player == null ? null : _scrubber(p, player),
    );
  }

  /// The replay banner: what is being shown, and where it came from.
  Widget _replayBanner(ScanPalette p, ReplayPlayer player) {
    final capture = player.capture;
    final provenance = <String>[
      if (capture.name != null) capture.name!,
      if (capture.vin != null) 'VIN ${capture.vin}' else 'no VIN recorded',
      if (capture.startedAt != null) 'captured ${capture.startedAt}',
    ].join('  ·  ');

    return Material(
      color: p.warn,
      child: Padding(
        padding: const EdgeInsets.fromLTRB(14, 6, 8, 6),
        child: Row(
          children: [
            const Icon(Icons.history, size: 18, color: Colors.white),
            const SizedBox(width: 8),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                mainAxisSize: MainAxisSize.min,
                children: [
                  const Text(
                    'REPLAY — recorded data, not the live bus',
                    style: TextStyle(
                      color: Colors.white,
                      fontWeight: FontWeight.w800,
                      fontSize: 13,
                      letterSpacing: 0.4,
                    ),
                  ),
                  Text(
                    provenance,
                    overflow: TextOverflow.ellipsis,
                    style: const TextStyle(
                      fontFamily: kMono,
                      fontSize: 11,
                      color: Colors.white70,
                    ),
                  ),
                ],
              ),
            ),
            TextButton.icon(
              onPressed: _returnToLive,
              icon: const Icon(Icons.sensors, size: 16),
              label: const Text('Return to live'),
              style: TextButton.styleFrom(foregroundColor: Colors.white),
            ),
          ],
        ),
      ),
    );
  }

  /// Play, pause and seek along the capture.
  Widget _scrubber(ScanPalette p, ReplayPlayer player) {
    final total = player.duration.inMilliseconds;
    final at = player.position.inMilliseconds.clamp(0, math.max(total, 1));

    return Material(
      color: p.surfaceAlt,
      child: SafeArea(
        top: false,
        child: Padding(
          padding: const EdgeInsets.fromLTRB(10, 4, 16, 4),
          child: Row(
            children: [
              IconButton(
                onPressed: player.togglePlay,
                tooltip: player.isPlaying ? 'Pause' : 'Play',
                icon: Icon(
                  player.isPlaying ? Icons.pause : Icons.play_arrow,
                  color: p.ink,
                ),
              ),
              Text(
                _clock(Duration(
                    milliseconds: (_scrubbing ?? at.toDouble()).round())),
                style: TextStyle(fontFamily: kMono, fontSize: 12, color: p.ink),
              ),
              Expanded(
                // Height pinned. A Slider handed an unbounded vertical
                // constraint takes every pixel it is offered, which in a
                // bottom bar means taking the grid's — the table collapses to
                // nothing and the screen looks broken.
                child: SizedBox(
                  height: 40,
                  child: Slider(
                    // While a drag is in flight the thumb follows the finger
                    // and nothing else happens. Seek rebuilds the grid from
                    // the top of the capture, so seeking on every frame of a
                    // gesture would replay the file dozens of times to land in
                    // one place; once, on release, is what was meant anyway.
                    value: _scrubbing ?? at.toDouble(),
                    max: math.max(total.toDouble(), 1),
                    onChanged: (v) => setState(() => _scrubbing = v),
                    onChangeEnd: (v) {
                      setState(() => _scrubbing = null);
                      player.seek(Duration(milliseconds: v.round()));
                    },
                  ),
                ),
              ),
              Text(_clock(player.duration),
                  style: TextStyle(fontFamily: kMono, fontSize: 12, color: p.muted)),
            ],
          ),
        ),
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
          _sourceChip(p),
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
          const SizedBox(width: 24),
          _captureControls(p),
          const SizedBox(width: 28),
          _vehicleChip(p),
        ],
      ),
    );
  }

  /// Where the rows on screen are coming from, in the leftmost position on the
  /// bar — the first thing read, and the thing most worth being sure of.
  Widget _sourceChip(ScanPalette p) {
    if (_replaying) {
      return Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(Icons.history, size: 18, color: p.warn),
          const SizedBox(width: 6),
          Text('REPLAY',
              style: TextStyle(
                fontFamily: kMono,
                fontSize: 12,
                fontWeight: FontWeight.w800,
                color: p.warn,
              )),
        ],
      );
    }
    return Icon(widget.link.sniffing ? Icons.sensors : Icons.sensors_off,
        size: 18, color: widget.link.sniffing ? p.accent : p.muted);
  }

  /// Record, open a capture, and whatever is left unsaved.
  Widget _captureControls(ScanPalette p) {
    final recording = _recorder.isRecording;
    final unsaved = _unsaved;

    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Tooltip(
          message: _replaying
              ? 'Return to live before recording.'
              : recording
                  ? 'Stop, and save what was recorded.'
                  : 'Record every frame as it arrives, to a CSV file.',
          child: TextButton.icon(
            // Recording a replay would produce a copy of a file, so the two
            // modes are exclusive rather than merely discouraged.
            onPressed: _replaying
                ? null
                : recording
                    ? _stopRecording
                    : _startRecording,
            icon: Icon(
              recording ? Icons.stop_circle : Icons.fiber_manual_record,
              size: 16,
              color: recording ? p.warn : null,
            ),
            label: Text(
              recording
                  ? 'Stop  ${_clock(_recorder.elapsed())}  '
                      '(${_recorder.frameCount})'
                  : 'Record',
              style: TextStyle(
                fontFamily: recording ? kMono : null,
                color: recording ? p.warn : null,
                fontWeight: recording ? FontWeight.w700 : null,
              ),
            ),
          ),
        ),
        const SizedBox(width: 4),
        Tooltip(
          message: recording
              ? 'Stop the recording first.'
              : 'Play a saved capture into this grid. Nothing is transmitted '
                  'to the car — replay drives the view and only the view.',
          child: TextButton.icon(
            onPressed: recording ? null : _openReplay,
            icon: const Icon(Icons.play_circle_outline, size: 16),
            label: Text(_replaying ? 'Open another…' : 'Replay…'),
          ),
        ),
        if (unsaved != null) ...[
          const SizedBox(width: 8),
          Tooltip(
            message: '${unsaved.frameCount} frames recorded and not yet '
                'written to a file.',
            child: TextButton.icon(
              onPressed: _saveUnsaved,
              icon: Icon(Icons.save_outlined, size: 16, color: p.warn),
              label: Text('Save capture (${unsaved.frameCount})',
                  style: TextStyle(color: p.warn, fontWeight: FontWeight.w600)),
            ),
          ),
          IconButton(
            onPressed: _discardUnsaved,
            tooltip: 'Discard the unsaved capture',
            icon: Icon(Icons.delete_outline, size: 16, color: p.muted),
          ),
        ],
      ],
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
