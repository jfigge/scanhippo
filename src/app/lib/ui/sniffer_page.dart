import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/material.dart';

import '../ble/leader_link.dart';
import '../sniffer/byte_class.dart';
import '../sniffer/capture.dart';
import '../sniffer/capture_store.dart';
import '../sniffer/frame_table.dart';
import '../sniffer/replay.dart';
import '../sniffer/sniff_event.dart';
import '../sniffer/tag_library.dart';
import '../sniffer/vin.dart';
import '../theme.dart';
import 'id_detail_page.dart';

/// The CAN sniffer grid — one row per distinct payload a message ID has held.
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
/// live: same row aggregation, same tags, same class filters.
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
    // Manual classifications come from the library for whichever car is
    // identified. The table is handed a lookup rather than the library itself,
    // so it stays free of vehicles and storage.
    _table.overrideLookup = (id, index) =>
        widget.tags.classFor(_vehicle, id, index);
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
    final vin = _vehicle?.vin;
    if (vin != _seededVin) {
      // Set first: reapplyOverrides notifies, which lands back here.
      _seededVin = vin;
      _table.reapplyOverrides();
    }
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
      if (last == null || _now.difference(last) > fade) {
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

  /*
     Now, as the grid understands it.

     During replay that is the capture's own clock, not the wall clock.  The
     grid ages payload states out and fades cells on a timer, and a replay
     delivers an hour of bus traffic in whatever wall time the playback takes --
     so measuring either against the wall would make a replayed row age at a
     completely different rate from the live row it is a recording of.  Seek
     makes it starker still: it re-pushes thousands of records as fast as the
     loop runs, in no wall time at all.
  */
  DateTime get _now => _player?.streamNow ?? DateTime.now();

  /// The VIN the table's manual classifications are currently seeded from.
  /// Re-seeding on any other change would undo overrides made without a VIN,
  /// which cannot be persisted and live only in the table.
  String? _seededVin;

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

    final player = ReplayPlayer(
      capture: capture,
      // The record's own moment in the capture, not the moment it is being
      // delivered — see [_now] and ReplaySink.
      sink: (event, at) => _table.handle(event, now: at),
    );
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
    final now = _now;
    final rows = _table.rowsAt(now);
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
          // Two bars, because the class filters are the primary control on
          // this screen and would otherwise be scrolled off the side of it by
          // the capture buttons.
          preferredSize: Size.fromHeight(_replaying ? 138 : 90),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              if (player != null) _replayBanner(p, player),
              _toolbar(p),
              _filterBar(p),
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
                    Expanded(child: _grid(p, rows, now)),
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
                _clock(
                  Duration(milliseconds: (_scrubbing ?? at.toDouble()).round()),
                ),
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
              Text(
                _clock(player.duration),
                style: TextStyle(
                  fontFamily: kMono,
                  fontSize: 12,
                  color: p.muted,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _toolbar(ScanPalette p) {
    final now = _now;
    final rows = _table.rowsAt(now).length;
    final suppressed = _table.suppressedAt(now);

    return SingleChildScrollView(
      scrollDirection: Axis.horizontal,
      padding: const EdgeInsets.fromLTRB(14, 0, 14, 8),
      child: Row(
        children: [
          _sourceChip(p),
          const SizedBox(width: 8),
          Tooltip(
            message:
                'A row is one distinct payload an identifier has been seen '
                'holding. Two that differ only in bytes you have hidden are the '
                'same row, so hiding a behaviour collapses them together.',
            child: Text(
              '${_table.idCount} id${_table.idCount == 1 ? '' : 's'}'
              ',  $rows row${rows == 1 ? '' : 's'}'
              '${suppressed > 0 ? ',  $suppressed collapsed' : ''}',
              style: TextStyle(fontFamily: kMono, fontSize: 12, color: p.muted),
            ),
          ),
          const SizedBox(width: 20),
          _captureControls(p),
          const SizedBox(width: 28),
          _vehicleChip(p),
        ],
      ),
    );
  }

  /*
     The class filters, one chip per behaviour.

     Chips rather than a master switch with classes under it, and lit means
     shown.  Nothing is hidden until the user hides it, which is the opposite of
     the old noise filter and is the point of the rewrite: the previous control
     was something you switched on to drain the bus, and its failure mode was
     draining away the row you were looking for.

     The workflow this is for is subtractive.  Watch for a few seconds; switch
     off the behaviours that have already explained themselves; press the
     control on the car.  What answers either stops matching its own
     classification -- and is forced back on screen for three seconds whatever
     these chips say -- or takes a value that puts it in a class you have left
     showing.
  */
  Widget _filterBar(ScanPalette p) {
    final counts = _table.classCounts();
    final anyHidden = _table.hiddenClasses.isNotEmpty;

    return SingleChildScrollView(
      scrollDirection: Axis.horizontal,
      padding: const EdgeInsets.fromLTRB(14, 0, 14, 6),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          for (final c in ByteClass.values) ...[
            Tooltip(
              message:
                  '${c.label} — ${c.explanation}\n\n'
                  '${counts[c]} byte column${counts[c] == 1 ? '' : 's'} on this '
                  'bus read as ${c.label} right now.',
              child: FilterChip(
                label: Text(
                  '${c.label}  ${counts[c]}',
                  style: const TextStyle(fontSize: 12),
                ),
                visualDensity: VisualDensity.compact,
                materialTapTargetSize: MaterialTapTargetSize.shrinkWrap,
                showCheckmark: false,
                selected: !_table.isHidden(c),
                onSelected: (shown) => _table.toggleClass(c, !shown),
              ),
            ),
            const SizedBox(width: 6),
          ],
          TextButton.icon(
            onPressed: anyHidden ? _table.showAllClasses : null,
            icon: const Icon(Icons.undo, size: 16),
            label: const Text('Show all'),
          ),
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
          Text(
            'REPLAY',
            style: TextStyle(
              fontFamily: kMono,
              fontSize: 12,
              fontWeight: FontWeight.w800,
              color: p.warn,
            ),
          ),
        ],
      );
    }
    return Icon(
      widget.link.sniffing ? Icons.sensors : Icons.sensors_off,
      size: 18,
      color: widget.link.sniffing ? p.accent : p.muted,
    );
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
            message:
                '${unsaved.frameCount} frames recorded and not yet '
                'written to a file.',
            child: TextButton.icon(
              onPressed: _saveUnsaved,
              icon: Icon(Icons.save_outlined, size: 16, color: p.warn),
              label: Text(
                'Save capture (${unsaved.frameCount})',
                style: TextStyle(color: p.warn, fontWeight: FontWeight.w600),
              ),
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
          Icon(
            Icons.directions_car_outlined,
            size: 16,
            color: v == null ? p.muted : p.accent,
          ),
          const SizedBox(width: 6),
          Text(
            v?.label ?? 'no VIN',
            style: TextStyle(
              fontSize: 12.5,
              color: v == null ? p.muted : p.inkSoft,
            ),
          ),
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
            SizedBox(
              width: _byteWidth,
              child: Center(child: _headText('$i', p)),
            ),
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

  Widget _grid(ScanPalette p, List<GridRow> rows, DateTime now) {
    if (rows.isEmpty) {
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(40),
          child: Text(
            _table.idCount == 0
                ? 'Listening. Rows appear as IDs turn up on the bus.'
                : 'Every byte on the bus belongs to a behaviour you have '
                      'switched off.\nPress a control on the car — anything that '
                      'breaks its own pattern comes back on its own.',
            textAlign: TextAlign.center,
            style: TextStyle(color: p.muted, fontSize: 14),
          ),
        ),
      );
    }

    return ListView.builder(
      itemCount: rows.length,
      itemBuilder: (context, i) => _row(p, rows[i], now, i.isOdd),
    );
  }

  void _openDetail(int id) {
    Navigator.of(context).push(
      MaterialPageRoute<void>(
        builder: (_) => IdDetailPage(
          table: _table,
          id: id,
          link: widget.link,
          tags: widget.tags,
        ),
      ),
    );
  }

  Widget _row(ScanPalette p, GridRow row, DateTime now, bool striped) {
    final tag = widget.tags.tagFor(_vehicle, row.id);
    final override = widget.tags.isOverride(_vehicle, row.id);

    return InkWell(
      // The identifier is the link, and the whole row is its hit area. Naming
      // and classifying both belong to the identifier rather than to one of its
      // payload states, so they live on the page this opens.
      onTap: () => _openDetail(row.id),
      child: Container(
        color: row.forced
            // Held on screen by a violation. Tinted, so a row that came back
            // against the filters is not mistaken for one that was never gone.
            ? p.warn.withValues(alpha: 0.10)
            : striped
            ? p.surface
            : Colors.transparent,
        padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 5),
        child: Row(
          children: [
            SizedBox(
              width: _idWidth,
              child: Text(
                canIdLabel(row.id),
                style: TextStyle(
                  fontFamily: kMono,
                  fontSize: 13,
                  fontWeight: FontWeight.w600,
                  color: p.accent,
                  decoration: TextDecoration.underline,
                  decorationColor: p.accent.withValues(alpha: 0.35),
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
                  if (row.collapsed > 1) ...[
                    Tooltip(
                      message:
                          '${row.collapsed} payload states read the same '
                          'once the hidden bytes are taken out.',
                      child: Text(
                        '×${row.collapsed}',
                        style: TextStyle(
                          fontFamily: kMono,
                          fontSize: 11.5,
                          color: p.muted,
                        ),
                      ),
                    ),
                    const SizedBox(width: 8),
                  ],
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
                      message:
                          'Saved against this VIN, overriding the shared '
                          'vehicle-type library',
                      child: Icon(
                        Icons.push_pin_outlined,
                        size: 12,
                        color: p.muted,
                      ),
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

  /// One byte, in one of three states.
  ///
  /// Lit green in proportion to how recently it moved, as before — per byte
  /// rather than per row, because knowing *which* column answered the pedal is
  /// most of the information.
  ///
  /// Dimmed to a dot when its behaviour is switched off. The value is removed
  /// rather than greyed, because it is the removal that makes two rows read as
  /// the same row and collapse; a byte you can still read is a byte still
  /// telling rows apart.
  ///
  /// Amber when it is breaking its own classification. That is the moment the
  /// whole screen exists for, and it outranks the filters — a byte in a hidden
  /// class is shown anyway for as long as it is misbehaving.
  Widget _byteCell(ScanPalette p, GridRow row, int index, DateTime now) {
    if (index >= row.cells.length) return const SizedBox.shrink();

    final value = row.cells[index];
    if (value == null) {
      return Center(
        child: Text(
          '·',
          style: TextStyle(fontFamily: kMono, fontSize: 13, color: p.rule),
        ),
      );
    }

    final violated = row.violating.contains(index);
    final changed = row.state.changedAt(index);
    var heat = 0.0;
    if (changed != null) {
      final age = now.difference(changed).inMilliseconds / fade.inMilliseconds;
      heat = (1.0 - age).clamp(0.0, 1.0);
    }

    return Container(
      margin: const EdgeInsets.symmetric(horizontal: 1),
      padding: const EdgeInsets.symmetric(vertical: 2),
      decoration: BoxDecoration(
        color: violated
            ? p.warn.withValues(alpha: 0.45)
            : p.accent.withValues(alpha: 0.42 * heat),
        borderRadius: BorderRadius.circular(3),
      ),
      child: Center(
        child: Text(
          value.toRadixString(16).toUpperCase().padLeft(2, '0'),
          style: TextStyle(
            fontFamily: kMono,
            fontSize: 13,
            color: p.ink,
            fontWeight: violated || heat > 0.05
                ? FontWeight.w700
                : FontWeight.w400,
          ),
        ),
      ),
    );
  }
}
