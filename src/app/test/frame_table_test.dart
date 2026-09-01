// The sniffer grid's model: what counts as a change, and what the noise filter
// does to a row.
//
// The filter is the part worth pinning down. Its behaviour is deliberately
// asymmetric — turning it on hides, turning it off does not un-hide — and that
// asymmetry is the whole workflow rather than an oversight, so it is asserted
// here in the terms the workflow is described in.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/sniffer/frame_table.dart';
import 'package:scanhippo/sniffer/sniff_event.dart';

void main() {
  SniffFrame frame(int id, List<int> bytes) => SniffFrame(id: id, bytes: bytes);

  group('parsing the feed', () {
    test('reads a frame line', () {
      final e = SniffEvent.parse('!1A0 8 00 11 22 33 44 55 66 77');
      expect(e, isA<SniffFrame>());
      final f = e! as SniffFrame;
      expect(f.id, 0x1A0);
      expect(f.bytes, [0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77]);
      expect(f.idLabel, '1A0');
    });

    test('reads a short frame without padding it out', () {
      final f = SniffEvent.parse('!7E8 3 41 0C 1A')! as SniffFrame;
      expect(f.bytes, [0x41, 0x0C, 0x1A]);
    });

    test('reads the reset marker', () {
      expect(SniffEvent.parse('!R'), isA<SniffReset>());
    });

    test('drops a line it cannot fully read rather than guessing', () {
      // A byte count that disagrees with the bytes present means something was
      // truncated, and half a frame in a reverse-engineering tool is worse than
      // no frame at all.
      expect(SniffEvent.parse('!1A0 8 00 11'), isNull);
      expect(SniffEvent.parse('!1A0'), isNull);
      expect(SniffEvent.parse('!ZZZ 1 00'), isNull);
      expect(SniffEvent.parse('!1A0 9 00 11 22 33 44 55 66 77 88'), isNull);
    });

    test('ignores console prose', () {
      expect(SniffEvent.parse('sniff on -- every id on the bus'), isNull);
    });
  });

  group('rows', () {
    test('one row per id, updated in place', () {
      final t = FrameTable();
      t.handle(frame(0x1A0, [1, 2]));
      t.handle(frame(0x1A0, [1, 3]));
      t.handle(frame(0x2B0, [9]));

      expect(t.rowCount, 2);
      expect(t.visible.map((r) => r.id), [0x1A0, 0x2B0]);
      expect(t.visible.first.bytes, [1, 3]);
    });

    test('rows stay in id order however they arrive', () {
      final t = FrameTable();
      for (final id in [0x300, 0x100, 0x200]) {
        t.handle(frame(id, [0]));
      }
      expect(t.visible.map((r) => r.id), [0x100, 0x200, 0x300]);
    });

    test('tracks which byte moved, not just that the row did', () {
      final t = FrameTable();
      final t0 = DateTime(2026, 1, 1, 12);
      final t1 = t0.add(const Duration(seconds: 1));

      t.handle(frame(0x1A0, [0, 0, 0, 0]), now: t0);
      t.handle(frame(0x1A0, [0, 0, 7, 0]), now: t1);

      final row = t.visible.single;
      expect(row.changedAt(2), t1);
      expect(row.changedAt(0), isNull, reason: 'byte 0 never moved');
      expect(row.changedAt(1), isNull);
    });

    test('a repeated payload is not a change', () {
      final t = FrameTable();
      t.handle(frame(0x1A0, [5]));
      t.handle(frame(0x1A0, [5]));
      t.handle(frame(0x1A0, [5]));

      final row = t.visible.single;
      expect(row.updates, 3);
      expect(row.changes, 0);
      expect(row.changedAt(0), isNull);
    });

    test('a DLC that shrinks marks the columns it vacated', () {
      final t = FrameTable();
      final t0 = DateTime(2026, 1, 1, 12);
      t.handle(frame(0x1A0, [1, 2, 3]), now: t0);
      t.handle(frame(0x1A0, [1]), now: t0.add(const Duration(seconds: 1)));

      final row = t.visible.single;
      expect(row.bytes, [1]);
      expect(row.changedAt(1), isNotNull,
          reason: 'a value that vanished has changed as surely as one that moved');
    });

    test('a reset drops everything', () {
      final t = FrameTable();
      t.handle(frame(0x1A0, [1]));
      t.handle(const SniffReset());
      expect(t.rowCount, 0);
    });
  });

  group('the noise filter', () {
    test('hides a message once its payload moves', () {
      final t = FrameTable()..hideChanging = true;
      t.handle(frame(0x1A0, [1]));
      expect(t.visible, hasLength(1), reason: 'appearing is not changing');

      t.handle(frame(0x1A0, [2]));
      expect(t.visible, isEmpty);
      expect(t.hiddenCount, 1);
      expect(t.rowCount, 1, reason: 'hidden, not discarded');
    });

    test('leaves a message that never moves alone', () {
      final t = FrameTable()..hideChanging = true;
      for (var i = 0; i < 50; i++) {
        t.handle(frame(0x2B0, [0xFF]));
      }
      expect(t.visible, hasLength(1));
    });

    test('turning it off keeps the hidden rows hidden', () {
      // The point of the whole feature. Restoring them here would drown the
      // second half of the workflow in the chatter the first half removed.
      final t = FrameTable()..hideChanging = true;
      t.handle(frame(0x1A0, [1]));
      t.handle(frame(0x1A0, [2]));
      expect(t.visible, isEmpty);

      t.hideChanging = false;
      expect(t.visible, isEmpty);

      // ...and now the pedal, which is the only thing left that can move.
      t.handle(frame(0x300, [0]));
      t.handle(frame(0x300, [1]));
      expect(t.visible.map((r) => r.id), [0x300]);
    });

    test('a hidden row keeps updating, so restoring shows the truth', () {
      final t = FrameTable()..hideChanging = true;
      t.handle(frame(0x1A0, [1]));
      t.handle(frame(0x1A0, [2]));
      t.handle(frame(0x1A0, [3]));

      t.restoreHidden();
      expect(t.visible.single.bytes, [3]);
      expect(t.hiddenCount, 0);
    });

    test('restoring while it is still on lets the noise hide itself again', () {
      final t = FrameTable()..hideChanging = true;
      t.handle(frame(0x1A0, [1]));
      t.handle(frame(0x1A0, [2]));
      t.restoreHidden();
      expect(t.visible, hasLength(1));

      t.handle(frame(0x1A0, [3]));
      expect(t.visible, isEmpty);
    });
  });
}
