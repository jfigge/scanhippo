import 'dart:convert';

import 'package:flutter/foundation.dart';

import 'sniff_event.dart';

/*
   The capture file: the sniffer feed written down, and read back.

   CSV, and the reason is the only one that matters here — somebody can open
   the file in anything, six months from now, on a machine that has never heard
   of this app, and read it straight down the column. That rules out a binary
   format, and it rules out JSONL too: a JSONL line is readable but it is not
   *scannable*, and scanning a column of hex bytes for the one that moved is
   the entire activity this file exists to support.

   The columns match the grid on screen deliberately.  IDs three hex digits
   wide, bytes two, uppercase, no `0x` — so a row in the file and a row in the
   sniffer view read as the same thing, and a value copied from one lands in
   the other without translation.

   WHAT A CAPTURE IS A RECORD OF.  The board's sniffer already collapses the
   bus: `Sniffer.h` sends a row only when its payload moves, rate limited to
   about 40 lines a second, because a 500 kbit/s bus is three orders of
   magnitude past what the BLE link carries.  So this file is a faithful record
   of *the sniffer feed* — every event that reached the app, in order, with the
   gaps it arrived with — and not of raw bus traffic.  Nothing downstream can
   recover what the board dropped, and a file read months later should not
   invite anyone to think otherwise, which is what the `source:` line in the
   preamble is for.
*/

/// The comment marker. Everything from it to the end of the line is prose.
const String _hash = '#';

/// Bumped only if a reader would get a *wrong* answer from an old file rather
/// than a partial one — new preamble keys are additive and need no bump,
/// because [CaptureFile.parse] ignores keys it does not know.
const String captureFormatVersion = '1';

const String _magic = 'ScanHippo CAN capture v$captureFormatVersion';
const String _headerRow = 'delta_ms,can_id,data';
const String _sourceNote =
    'leader sniffer feed — emitted on change, rate limited';

/// One recorded moment of the feed: an event, and how long after the first
/// frame of the capture it arrived.
@immutable
class CaptureRecord {
  const CaptureRecord({required this.deltaMs, required this.event});

  /// Milliseconds since the first frame of the capture. The first frame is 0
  /// by construction.
  final int deltaMs;

  final SniffEvent event;
}

/// A capture: its preamble, and the records under it.
@immutable
class CaptureFile {
  const CaptureFile({
    required this.records,
    this.vin,
    this.startedAt,
    this.name,
  });

  final List<CaptureRecord> records;

  /// The VIN the app held when the capture was saved, if it held one. A
  /// listen-only session never reads a VIN, since mode 09 is a request, so its
  /// absence is the ordinary case rather than a fault.
  final String? vin;

  /// Wall clock at delta 0, as written in the file: local time with its UTC
  /// offset, so a capture taken in one timezone and read in another still says
  /// when it was taken rather than when it would have been taken here.
  final String? startedAt;

  /// The file it was read from, for the replay banner. Not part of the format.
  final String? name;

  /// The length of the capture. Zero for an empty one.
  Duration get duration => records.isEmpty
      ? Duration.zero
      : Duration(milliseconds: records.last.deltaMs);

  int get frameCount => records.where((r) => r.event is SniffFrame).length;

  /// Renders the whole file, preamble included.
  String encode() {
    final b = StringBuffer()
      ..writeln('$_hash $_magic')
      ..writeln('$_hash vin: ${vin ?? 'unknown'}')
      ..writeln('$_hash started: ${startedAt ?? 'unknown'}')
      ..writeln('$_hash frames: $frameCount')
      ..writeln('$_hash duration_ms: ${duration.inMilliseconds}')
      ..writeln('$_hash source: $_sourceNote')
      ..writeln(_headerRow);
    for (final r in records) {
      b.writeln(encodeRecord(r));
    }
    return b.toString();
  }

  /// One record as its line.
  ///
  /// A reset has no ID and no payload, so it cannot be a data row without
  /// putting something in the ID column that is not an ID. It goes down as a
  /// comment carrying its delta instead: a reader that skips `#` lines still
  /// gets a clean frame list, and one that reads them replays the clear at the
  /// right moment.
  static String encodeRecord(CaptureRecord r) => switch (r.event) {
        SniffReset() => '$_hash ${r.deltaMs} reset',
        final SniffFrame f =>
          '${r.deltaMs},${f.idLabel},"${_bytesText(f.bytes)}"',
      };

  static String _bytesText(List<int> bytes) => bytes
      .map((b) => b.toRadixString(16).toUpperCase().padLeft(2, '0'))
      .join(' ');

  /// Formats a wall clock the way the preamble carries it: ISO-8601 local time
  /// with the offset spelled out. `DateTime.toIso8601String` drops the offset
  /// for a local time, which would make the one field whose whole job is
  /// saying *when* ambiguous by up to a day.
  static String formatStartedAt(DateTime when) {
    final local = when.toLocal();
    final offset = local.timeZoneOffset;
    final sign = offset.isNegative ? '-' : '+';
    final mins = offset.inMinutes.abs();
    final hh = (mins ~/ 60).toString().padLeft(2, '0');
    final mm = (mins % 60).toString().padLeft(2, '0');
    // toIso8601String on a local DateTime has no suffix of its own, so the
    // offset is simply appended.
    return '${local.toIso8601String()}$sign$hh:$mm';
  }

  /// The pre-filled save name for this capture: the car it came from and the
  /// moment it was taken — not the moment it is being saved, which is a
  /// detail of the save panel rather than of the recording.
  String get suggestedFileName => buildFileName(
        vin,
        DateTime.tryParse(startedAt ?? '')?.toLocal() ?? DateTime.now(),
      );

  /// The pre-filled save name: the car, when it is known, and the moment.
  ///
  /// Compact rather than ISO — a colon shows as `/` in Finder, so an ISO
  /// timestamp in a filename reads as a path that isn't one.
  static String buildFileName(String? vin, DateTime when) {
    final t = when.toLocal();
    String two(int n) => n.toString().padLeft(2, '0');
    final stamp = '${t.year}${two(t.month)}${two(t.day)}'
        '-${two(t.hour)}${two(t.minute)}${two(t.second)}';
    return '${vin ?? 'unknown'}-$stamp.csv';
  }

  /// Reads a capture back.
  ///
  /// Deliberately forgiving of everything except a row it would have to guess
  /// at: unknown preamble keys, a missing header, blank lines and trailing
  /// whitespace all pass, and a malformed data row is dropped rather than
  /// half-read — the same bargain [SniffEvent.parse] makes on the wire, and
  /// for the same reason.
  static CaptureFile parse(String text, {String? name}) {
    final records = <CaptureRecord>[];
    String? vin;
    String? startedAt;

    for (final raw in const LineSplitter().convert(text)) {
      final line = raw.trim();
      if (line.isEmpty) continue;

      if (line.startsWith(_hash)) {
        final body = line.substring(1).trim();

        // `<delta> reset` — the one comment that carries data.
        final reset = _resetPattern.firstMatch(body);
        if (reset != null) {
          records.add(CaptureRecord(
            deltaMs: int.parse(reset.group(1)!),
            event: const SniffReset(),
          ));
          continue;
        }

        final colon = body.indexOf(':');
        if (colon < 0) continue;
        final key = body.substring(0, colon).trim().toLowerCase();
        final value = body.substring(colon + 1).trim();
        switch (key) {
          case 'vin':
            if (value.isNotEmpty && value != 'unknown') vin = value;
          case 'started':
            if (value.isNotEmpty && value != 'unknown') startedAt = value;
        }
        continue;
      }

      if (line == _headerRow || line.startsWith('delta_ms,')) continue;

      final record = _parseRow(line);
      if (record != null) records.add(record);
    }

    return CaptureFile(
      records: records,
      vin: vin,
      startedAt: startedAt,
      name: name,
    );
  }

  /// `12480,0A0,"F6 C7 25 08"` — three columns, the third quoted.
  static CaptureRecord? _parseRow(String line) {
    final m = _rowPattern.firstMatch(line);
    if (m == null) return null;

    final delta = int.tryParse(m.group(1)!);
    final id = int.tryParse(m.group(2)!, radix: 16);
    if (delta == null || delta < 0 || id == null) return null;

    final payload = m.group(3)!.trim();
    final bytes = <int>[];
    if (payload.isNotEmpty) {
      for (final token in payload.split(RegExp(r'\s+'))) {
        final b = int.tryParse(token, radix: 16);
        // A token that is not a byte means the row was damaged, and a
        // half-read frame is worse than a missing one.
        if (b == null || b < 0 || b > 0xFF) return null;
        bytes.add(b);
      }
    }
    if (bytes.length > 8) return null;

    return CaptureRecord(
      deltaMs: delta,
      event: SniffFrame(id: id, bytes: bytes),
    );
  }
}

/// `# 12480 reset`, with the delta the clear happened at.
final RegExp _resetPattern = RegExp(r'^(\d+)\s+reset$', caseSensitive: false);

/// Three columns. The payload is quoted so a variable-length frame stays one
/// column — a DLC-3 frame leaves no empty columns trailing behind it.
final RegExp _rowPattern =
    RegExp(r'^\s*(\d+)\s*,\s*([0-9A-Fa-f]{1,8})\s*,\s*"([^"]*)"\s*$');

/// Records the live feed, so it can be written out.
///
/// Every event as it arrives, not a snapshot of the grid at the end: the point
/// of a capture is the traffic *pattern*, so an ID that reported forty times
/// gets forty lines. A deduped table would replay as one silent instant.
class CaptureRecorder extends ChangeNotifier {
  final List<CaptureRecord> _records = <CaptureRecord>[];

  DateTime? _startedAt;
  DateTime? _firstFrameAt;

  bool get isRecording => _startedAt != null;
  int get frameCount => _records.where((r) => r.event is SniffFrame).length;
  int get recordCount => _records.length;

  /// How long the recording has been running, for the toolbar readout.
  Duration elapsed({DateTime? now}) {
    final from = _firstFrameAt ?? _startedAt;
    if (from == null) return Duration.zero;
    return (now ?? DateTime.now()).difference(from);
  }

  void start({DateTime? now}) {
    _records.clear();
    _firstFrameAt = null;
    _startedAt = now ?? DateTime.now();
    notifyListeners();
  }

  /// Adds an event. Deltas are anchored on the *first frame*, not on [start],
  /// so a recording armed a minute before the bus said anything does not open
  /// with a minute of silence.
  void add(SniffEvent event, {DateTime? now}) {
    if (_startedAt == null) return;
    final at = now ?? DateTime.now();
    _firstFrameAt ??= at;
    _records.add(CaptureRecord(
      deltaMs: at.difference(_firstFrameAt!).inMilliseconds,
      event: event,
    ));
    notifyListeners();
  }

  /// Stops, and hands back what was recorded.
  ///
  /// The preamble's wall clock is the moment of the first frame, the same
  /// instant delta 0 refers to, so `started + delta_ms` is the real time of
  /// every row. A capture that never saw a frame falls back to when recording
  /// was armed, which is the only clock it has.
  CaptureFile stop({String? vin}) {
    final anchor = _firstFrameAt ?? _startedAt ?? DateTime.now();
    final file = CaptureFile(
      records: List<CaptureRecord>.unmodifiable(_records),
      vin: vin,
      startedAt: CaptureFile.formatStartedAt(anchor),
    );
    _startedAt = null;
    _firstFrameAt = null;
    _records.clear();
    notifyListeners();
    return file;
  }

  /// Throws the recording away without saving it.
  void discard() {
    _startedAt = null;
    _firstFrameAt = null;
    _records.clear();
    notifyListeners();
  }
}
