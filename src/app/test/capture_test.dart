// The capture file, and playback of one.
//
// Two things are worth pinning down here and they are both about *fidelity*.
// The file has to be readable by something that is not this app, six months
// from now — so the shape of a line is asserted literally, character for
// character, rather than through a round trip that would happily agree with
// itself about a format nothing else could read. And replay has to reproduce
// the traffic pattern, which means repeats of an ID survive and the grid ends
// up in the same state it was in live.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/sniffer/capture.dart';
import 'package:scanhippo/sniffer/frame_table.dart';
import 'package:scanhippo/sniffer/replay.dart';
import 'package:scanhippo/sniffer/sniff_event.dart';

void main() {
  CaptureRecord frame(int ms, int id, List<int> bytes) =>
      CaptureRecord(deltaMs: ms, event: SniffFrame(id: id, bytes: bytes));

  group('the line format', () {
    test('reads the same as the grid: uppercase hex, no 0x, three-digit id', () {
      expect(
        CaptureFile.encodeRecord(frame(0, 0xA0, [0xF6, 0xC7, 0x25])),
        '0,0A0,"F6 C7 25"',
      );
    });

    test('a variable-length frame stays one column', () {
      // The whole reason `data` is quoted and space-separated rather than eight
      // columns: a DLC-1 frame must not leave seven empty commas behind it.
      expect(CaptureFile.encodeRecord(frame(102, 0x25C, [0x20])),
          '102,25C,"20"');
      expect(
        CaptureFile.encodeRecord(
            frame(76, 0x1A4, [0x7F, 0x3A, 0, 0, 0x12, 0xC0, 0, 4])),
        '76,1A4,"7F 3A 00 00 12 C0 00 04"',
      );
    });

    test('an extended id runs longer rather than being padded to three', () {
      expect(CaptureFile.encodeRecord(frame(9, 0x18DAF110, [1])),
          '9,18DAF110,"01"');
    });

    test('a reset goes down as a comment carrying its delta', () {
      // It has no id and no payload, so it cannot be a data row without
      // inventing an id. A reader that skips `#` still gets clean frames.
      expect(
        CaptureFile.encodeRecord(
            const CaptureRecord(deltaMs: 12480, event: SniffReset())),
        '# 12480 reset',
      );
    });
  });

  group('the preamble', () {
    test('says the vehicle, the moment, and what the file is a record of', () {
      final capture = CaptureFile(
        vin: 'JF1ZCAC19H8600431',
        startedAt: '2026-09-04T14:22:07.418-07:00',
        records: <CaptureRecord>[
          frame(0, 0xA0, [0xF6]),
          const CaptureRecord(deltaMs: 500, event: SniffReset()),
          frame(1200, 0x120, [1, 2]),
        ],
      );

      final lines = capture.encode().trim().split('\n');
      expect(lines.take(7), <String>[
        '# ScanHippo CAN capture v1',
        '# vin: JF1ZCAC19H8600431',
        '# started: 2026-09-04T14:22:07.418-07:00',
        // Counts frames, not records — the reset is not a frame.
        '# frames: 2',
        '# duration_ms: 1200',
        '# source: leader sniffer feed — emitted on change, rate limited',
        'delta_ms,can_id,data',
      ]);
    });

    test('a listen-only session with no VIN says so rather than lying', () {
      final text = const CaptureFile(records: <CaptureRecord>[]).encode();
      expect(text, contains('# vin: unknown'));
    });

    test('the wall clock carries its offset', () {
      // Local ISO-8601 with no offset is ambiguous by up to a day, which
      // defeats the one field whose whole job is saying when.
      final text = CaptureFile.formatStartedAt(
          DateTime.parse('2026-09-04T14:22:07.418Z'));
      expect(text, matches(r'^\d{4}-\d{2}-\d{2}T[\d:.]+[+-]\d{2}:\d{2}$'));
      expect(DateTime.parse(text).toUtc(),
          DateTime.parse('2026-09-04T14:22:07.418Z'));
    });

    test('the save name is the car and the capture, not the save moment', () {
      final capture = CaptureFile(
        vin: 'JF1ZCAC19H8600431',
        startedAt: CaptureFile.formatStartedAt(DateTime(2026, 9, 4, 14, 22, 7)),
        records: <CaptureRecord>[frame(0, 1, const <int>[])],
      );
      expect(capture.suggestedFileName,
          'JF1ZCAC19H8600431-20260904-142207.csv');
      expect(
        CaptureFile.buildFileName(null, DateTime(2026, 9, 4, 14, 22, 7)),
        'unknown-20260904-142207.csv',
      );
    });
  });

  group('reading a file back', () {
    test('round trips every record, resets included', () {
      final original = CaptureFile(
        vin: 'JF1ZCAC19H8600431',
        startedAt: '2026-09-04T14:22:07.418-07:00',
        records: <CaptureRecord>[
          frame(0, 0xA0, [0xF6, 0xC7, 0x25, 8]),
          frame(25, 0x0C8, [0, 0x1E]),
          const CaptureRecord(deltaMs: 700, event: SniffReset()),
          frame(1205, 0xA0, [0xF6, 0xC7, 0x26, 8]),
        ],
      );

      final read = CaptureFile.parse(original.encode());
      expect(read.vin, 'JF1ZCAC19H8600431');
      expect(read.startedAt, '2026-09-04T14:22:07.418-07:00');
      expect(read.records.map(CaptureFile.encodeRecord),
          original.records.map(CaptureFile.encodeRecord));
    });

    test('a hand-edited file still reads', () {
      // The point of CSV is that somebody opens it in something else. Blank
      // lines, lowercase hex and unknown preamble keys are all what that looks
      // like coming back.
      final read = CaptureFile.parse('''
# ScanHippo CAN capture v1
# vin: unknown
# started: unknown
# notes: bench, follower 1 generating traffic
delta_ms,can_id,data

0,0a0,"f6 c7 25"

51,120,"81 04"
''');
      expect(read.vin, isNull);
      expect(read.startedAt, isNull);
      expect(read.records.length, 2);
      expect((read.records.first.event as SniffFrame).id, 0xA0);
      expect((read.records.first.event as SniffFrame).bytes,
          [0xF6, 0xC7, 0x25]);
    });

    test('drops a damaged row rather than half-reading it', () {
      // The same bargain SniffEvent.parse makes on the wire: half a frame in a
      // reverse-engineering tool is worse than a missing one.
      final read = CaptureFile.parse('''
delta_ms,can_id,data
0,0A0,"F6 C7 25"
25,0C8,"ZZ 1E"
51,,"81 04"
76,120,81 04
102,1A4,"00 11 22 33 44 55 66 77 88"
128,25C,"20"
''');
      expect(read.records.length, 2);
      expect(read.records.map((r) => r.deltaMs), [0, 128]);
    });

    test('a zero-length frame is a frame, not a damaged row', () {
      final read = CaptureFile.parse('0,3B0,""');
      expect(read.records.length, 1);
      expect((read.records.single.event as SniffFrame).bytes, isEmpty);
    });
  });

  group('recording', () {
    test('keeps every frame, including repeats of an id', () {
      // A deduped snapshot of the grid would replay as one silent instant. The
      // traffic pattern is the thing being captured.
      final r = CaptureRecorder();
      final t0 = DateTime(2026, 9, 4, 14, 22, 7);
      r.start(now: t0);
      r.add(SniffFrame(id: 0xA0, bytes: const [1]), now: t0);
      r.add(SniffFrame(id: 0xA0, bytes: const [1]),
          now: t0.add(const Duration(milliseconds: 205)));
      r.add(SniffFrame(id: 0xA0, bytes: const [2]),
          now: t0.add(const Duration(milliseconds: 410)));

      final file = r.stop();
      expect(file.records.length, 3);
      expect(file.records.map((e) => e.deltaMs), [0, 205, 410]);
      expect(file.duration, const Duration(milliseconds: 410));
    });

    test('delta zero is the first frame, not the moment record was pressed', () {
      // Arming a recording a minute before the bus says anything should not
      // open the file with a minute of silence.
      final r = CaptureRecorder();
      final t0 = DateTime(2026, 9, 4, 14, 22, 7);
      r.start(now: t0);
      r.add(SniffFrame(id: 0xA0, bytes: const [1]),
          now: t0.add(const Duration(minutes: 1)));
      r.add(SniffFrame(id: 0xC8, bytes: const [2]),
          now: t0.add(const Duration(minutes: 1, milliseconds: 25)));

      final file = r.stop();
      expect(file.records.map((e) => e.deltaMs), [0, 25]);
      // And the wall clock agrees with delta 0, so started + delta is the real
      // time of every row.
      expect(DateTime.parse(file.startedAt!),
          t0.add(const Duration(minutes: 1)).toUtc());
    });

    test('ignores events when it is not running', () {
      final r = CaptureRecorder();
      r.add(SniffFrame(id: 0xA0, bytes: const [1]));
      expect(r.recordCount, 0);
      expect(r.isRecording, isFalse);
    });
  });

  group('replay', () {
    CaptureFile bench() => CaptureFile(
          startedAt: '2026-09-04T14:22:07.418-07:00',
          records: <CaptureRecord>[
            frame(0, 0xA0, [0xF6, 0xC7, 0x25]),
            frame(25, 0x0C8, [0, 0x1E]),
            frame(205, 0xA0, [0xF6, 0xC7, 0x26]),
            frame(1000, 0x120, [0x81]),
          ],
        );

    test('delivers nothing before its delta comes due', () {
      final seen = <SniffEvent>[];
      final p = ReplayPlayer(capture: bench(), sink: (e, _) => seen.add(e));
      addTearDown(p.dispose);

      p.debugAdvanceTo(const Duration(milliseconds: 24));
      expect(seen.length, 1);
      p.debugAdvanceTo(const Duration(milliseconds: 205));
      expect(seen.length, 3);
      p.debugAdvanceTo(const Duration(seconds: 2));
      expect(seen.length, 4);
    });

    test('leaves the grid where live traffic would have left it', () {
      // The point of replay: the view behaves exactly as it does live, which
      // means the same fold over the same events.
      final table = FrameTable();
      addTearDown(table.dispose);
      final p = ReplayPlayer(capture: bench(), sink: (e, at) => table.handle(e, now: at));
      addTearDown(p.dispose);

      p.debugAdvanceTo(const Duration(seconds: 2));
      expect(table.idCount, 3);
      final a0 = table.channel(0xA0)!;
      expect(a0.latest, [0xF6, 0xC7, 0x26]);
      expect(a0.updates, 2);
      expect(a0.states.length, 2,
          reason: 'two frames, two distinct payloads — one of them a change');
    });

    test('seek rebuilds from the beginning', () {
      // Seeking to 205 ms must land on the grid as it stood at 205 ms — which
      // means the reset that clears it, then everything up to that point.
      final seen = <SniffEvent>[];
      final p = ReplayPlayer(capture: bench(), sink: (e, _) => seen.add(e));
      addTearDown(p.dispose);

      p.debugAdvanceTo(const Duration(seconds: 2));
      seen.clear();

      p.seek(const Duration(milliseconds: 205));
      expect(seen.first, isA<SniffReset>());
      expect(seen.whereType<SniffFrame>().length, 3);
      expect(p.position, const Duration(milliseconds: 205));

      // And carries on from there rather than repeating what it just replayed.
      seen.clear();
      p.debugAdvanceTo(const Duration(seconds: 2));
      expect(seen.length, 1);
      expect((seen.single as SniffFrame).id, 0x120);
    });

    test('seek past either end is clamped', () {
      final table = FrameTable();
      addTearDown(table.dispose);
      final p = ReplayPlayer(capture: bench(), sink: (e, at) => table.handle(e, now: at));
      addTearDown(p.dispose);

      p.seek(const Duration(hours: 1));
      expect(p.position, const Duration(seconds: 1));
      expect(p.isFinished, isTrue);
      expect(table.idCount, 3);

      p.seek(const Duration(days: -1));
      expect(p.position, Duration.zero);
      // Rewound to the top: the reset cleared the grid, and only the frame at
      // delta 0 has been applied.
      expect(table.idCount, 1);
    });

    test('an empty capture has a zero duration and does not divide by it', () {
      final p = ReplayPlayer(
          capture: const CaptureFile(records: <CaptureRecord>[]),
          sink: (_, _) {});
      addTearDown(p.dispose);
      expect(p.duration, Duration.zero);
      expect(p.isFinished, isTrue);
      p.seek(const Duration(seconds: 5));
      expect(p.position, Duration.zero);
    });
  });
}
