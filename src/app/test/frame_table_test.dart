// The sniffer grid's model: what a row is, and what a class filter does to it.
//
// A row is one distinct payload an identifier has been seen holding, keyed for
// display on the bytes still visible after the filters have had their say. The
// collapsing that falls out of that is the part worth pinning down, because it
// is the whole workflow: hide a behaviour, and two states that differed only in
// that behaviour stop being two states.
//
// The worked example in the middle group is the one the feature was specified
// against, byte for byte, and is the reason this file exists in this shape.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/sniffer/byte_class.dart';
import 'package:scanhippo/sniffer/frame_table.dart';
import 'package:scanhippo/sniffer/sniff_event.dart';

void main() {
  SniffFrame frame(int id, List<int> bytes) => SniffFrame(id: id, bytes: bytes);

  final t0 = DateTime.utc(2026, 1, 1, 12);

  group('parsing the feed', () {
    test('reads a frame line', () {
      final e = SniffEvent.parse('!1A0 3 F6 C7 25');
      expect(e, isA<SniffFrame>());
      final f = e! as SniffFrame;
      expect(f.id, 0x1A0);
      expect(f.bytes, [0xF6, 0xC7, 0x25]);
      expect(f.idLabel, '1A0');
    });

    test('reads a short frame without padding it out', () {
      final f = SniffEvent.parse('!200 1 09')! as SniffFrame;
      expect(f.bytes, [9], reason: 'padding would invent data');
    });

    test('reads the reset marker', () {
      expect(SniffEvent.parse('!R'), isA<SniffReset>());
    });

    test('drops a line it cannot fully read rather than guessing', () {
      expect(SniffEvent.parse('!1A0 3 F6 C7'), isNull,
          reason: 'the DLC and the byte count disagree');
      expect(SniffEvent.parse('!1A0 9 1 2 3 4 5 6 7 8 9'), isNull);
      expect(SniffEvent.parse('!ZZZ 1 00'), isNull);
    });

    test('ignores console prose', () {
      expect(SniffEvent.parse('sniffer on'), isNull);
    });

    test('labels an identifier without a frame to hang it on', () {
      expect(canIdLabel(0x0A0), '0A0');
      expect(canIdLabel(0x18DAF110), '18DAF110');
    });
  });

  group('channels and payload states', () {
    test('a repeated payload is one row, counted', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      for (var i = 0; i < 3; i++) {
        t.handle(frame(0x1A0, [1, 2]), now: t0.add(Duration(seconds: i)));
      }

      expect(t.idCount, 1);
      expect(t.rowsAt(t0), hasLength(1));
      expect(t.historyFor(0x1A0).single.hits, 3);
      expect(t.channel(0x1A0)!.updates, 3);
    });

    test('a payload that differs anywhere is a new row', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      t.handle(frame(0x1A0, [1, 2]), now: t0);
      t.handle(frame(0x1A0, [1, 3]), now: t0);

      expect(t.rowsAt(t0), hasLength(2));
      expect(t.idCount, 1, reason: 'still one identifier, two of its states');
    });

    test('rows are in arrival order of first sighting, not id order', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      t.handle(frame(0x300, [1]), now: t0);
      t.handle(frame(0x100, [1]), now: t0);
      t.handle(frame(0x300, [2]), now: t0);

      expect(t.rowsAt(t0).map((r) => r.id), [0x300, 0x100, 0x300]);
    });

    test('tracks which byte moved, not just that the row did', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      t.handle(frame(0x1A0, [1, 2, 3]), now: t0);
      final later = t0.add(const Duration(seconds: 1));
      t.handle(frame(0x1A0, [1, 9, 3]), now: later);

      final row = t.rowsAt(later).last;
      expect(row.state.changedAt(0), isNull);
      expect(row.state.changedAt(1), later);
      expect(row.state.changedAt(2), isNull);
    });

    test('a reset drops everything', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      t.handle(frame(0x1A0, [1]), now: t0);
      t.handle(const SniffReset(), now: t0);

      expect(t.idCount, 0);
      expect(t.rowsAt(t0), isEmpty);
    });
  });

  /*
     The worked example the feature was specified against.

     Eight frames across two identifiers.  A1's first byte takes two values, so
     it classifies as binary; hide binary and it blanks, and the two pairs of A1
     states that then read identically collapse onto their first occurrence.
     A2 has been seen three times, which is below the sample floor, so its bytes
     stay unclassified and nothing about it changes.

     A ninth frame repeats A1's opening payload.  It adds no state -- the grid
     is unchanged by it -- but it takes A1's sample count to six, which is what
     lets its bytes be classified at all.
  */
  group('the worked example', () {
    FrameTable seeded() {
      final t = FrameTable();
      t.handle(frame(0xA1, [0x01, 0x00, 0x00, 0x00, 0x00]), now: t0);
      t.handle(frame(0xA2, [0x02, 0x10, 0x04, 0x20, 0x00]), now: t0);
      t.handle(frame(0xA1, [0x00, 0x01, 0x00, 0x00, 0x00]), now: t0);
      t.handle(frame(0xA1, [0x00, 0x02, 0x00, 0x00, 0x00]), now: t0);
      t.handle(frame(0xA1, [0x01, 0x01, 0x00, 0x00, 0x00]), now: t0);
      t.handle(frame(0xA2, [0x03, 0x04, 0x04, 0x20, 0x00]), now: t0);
      t.handle(frame(0xA1, [0x01, 0x02, 0x00, 0x00, 0x00]), now: t0);
      t.handle(frame(0xA2, [0x01, 0x04, 0x04, 0x20, 0x00]), now: t0);
      t.handle(frame(0xA1, [0x01, 0x00, 0x00, 0x00, 0x00]), now: t0);
      return t;
    }

    test('classifies A1 per byte and leaves A2 unclassified', () {
      final t = seeded();
      addTearDown(t.dispose);
      final a1 = t.channel(0xA1)!;

      expect(a1.classAt(0), ByteClass.binary, reason: 'two values, 00 and 01');
      expect(a1.classAt(1), ByteClass.enumerated, reason: '00, 01 and 02');
      expect(a1.classAt(2), ByteClass.constant);
      expect(a1.classAt(4), ByteClass.constant);

      final a2 = t.channel(0xA2)!;
      expect(a2.classAt(0), ByteClass.unknown,
          reason: 'three sightings is under the floor; nothing is claimed');
    });

    test('nothing is hidden until something is hidden', () {
      final t = seeded();
      addTearDown(t.dispose);
      expect(t.rowsAt(t0), hasLength(8), reason: 'five A1 states and three A2');
    });

    test('hiding binary blanks byte 0 and collapses the duplicates', () {
      final t = seeded();
      addTearDown(t.dispose);
      t.toggleClass(ByteClass.binary, true);

      final rows = t.rowsAt(t0);
      expect(rows.map((r) => r.id),
          [0xA1, 0xA2, 0xA1, 0xA1, 0xA2, 0xA2]);
      expect(rows.map((r) => r.cells).toList(), [
        [null, 0x00, 0x00, 0x00, 0x00],
        [0x02, 0x10, 0x04, 0x20, 0x00],
        [null, 0x01, 0x00, 0x00, 0x00],
        [null, 0x02, 0x00, 0x00, 0x00],
        [0x03, 0x04, 0x04, 0x20, 0x00],
        [0x01, 0x04, 0x04, 0x20, 0x00],
      ]);
      expect(rows[2].collapsed, 2,
          reason: 'A1 01 01 .. folded onto A1 00 01 ..');
      expect(rows[3].collapsed, 2);
    });

    test('a row with nothing left to show is dropped, not left blank', () {
      final t = seeded();
      addTearDown(t.dispose);
      t.toggleClass(ByteClass.binary, true);
      t.toggleClass(ByteClass.enumerated, true);
      t.toggleClass(ByteClass.constant, true);

      final rows = t.rowsAt(t0);
      expect(rows.map((r) => r.id).toSet(), {0xA2},
          reason: 'every A1 byte is hidden, so A1 has nothing to say');

      t.toggleClass(ByteClass.unknown, true);
      expect(t.rowsAt(t0), isEmpty);
    });

    test('turning a class back on un-collapses what it merged', () {
      final t = seeded();
      addTearDown(t.dispose);
      t.toggleClass(ByteClass.binary, true);
      expect(t.rowsAt(t0), hasLength(6));

      t.showAllClasses();
      expect(t.rowsAt(t0), hasLength(8),
          reason: 'nothing was thrown away, only described the same');
    });
  });

  group('violations', () {
    test('a byte breaking its class forces its row back on screen', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      // Six identical frames: every byte is a constant.
      for (var i = 0; i < 6; i++) {
        t.handle(frame(0x510, [0x04, 0x00]), now: t0.add(Duration(seconds: i)));
      }
      // Both classes hidden, so reclassification alone could not surface this:
      // byte 1 becomes binary the moment it moves, and binary is hidden too.
      // Only the violation brings it back, which is the point of having one.
      t.toggleClass(ByteClass.constant, true);
      t.toggleClass(ByteClass.binary, true);
      expect(t.rowsAt(t0.add(const Duration(seconds: 5))), isEmpty);

      // The fob.
      final press = t0.add(const Duration(seconds: 6));
      t.handle(frame(0x510, [0x04, 0x02]), now: press);

      final rows = t.rowsAt(press);
      expect(rows, hasLength(1), reason: 'the row that answered comes back');
      expect(rows.single.forced, isTrue);
      expect(rows.single.violating, {1});
      expect(rows.single.cells, [null, 0x02],
          reason: 'the violating byte is shown even though its class is hidden');
    });

    test('the violation lets go once it has been seen', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      for (var i = 0; i < 6; i++) {
        t.handle(frame(0x510, [0x04, 0x00]), now: t0.add(Duration(seconds: i)));
      }
      t.toggleClass(ByteClass.constant, true);
      t.toggleClass(ByteClass.binary, true);

      final press = t0.add(const Duration(seconds: 6));
      t.handle(frame(0x510, [0x04, 0x02]), now: press);
      expect(t.rowsAt(press), hasLength(1));

      final after = press.add(kViolationWindow).add(const Duration(seconds: 1));
      expect(t.rowsAt(after), isEmpty,
          reason: 'byte 1 is binary now, and binary is hidden too');
    });
  });

  group('ageing out', () {
    test('a state that has not recurred drops out of the grid', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      t.handle(frame(0x0A0, [1]), now: t0);
      t.handle(frame(0x0A0, [2]), now: t0.add(const Duration(seconds: 1)));

      expect(t.rowsAt(t0.add(const Duration(seconds: 1))), hasLength(2));
      expect(t.rowsAt(t0.add(kStateRetention).add(const Duration(seconds: 2))),
          isEmpty);
    });

    test('but the detail view remembers it', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      t.handle(frame(0x0A0, [1]), now: t0);
      expect(
          t.rowsAt(t0.add(const Duration(minutes: 5))), isEmpty);
      expect(t.historyFor(0x0A0), hasLength(1),
          reason: 'this is where somebody comes to study it');
    });

    test('a state that broke a pattern is never aged out', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      for (var i = 0; i < 6; i++) {
        t.handle(frame(0x510, [0x00]), now: t0.add(Duration(seconds: i)));
      }
      final press = t0.add(const Duration(seconds: 6));
      t.handle(frame(0x510, [0x40]), now: press);

      final muchLater = press.add(const Duration(hours: 1));
      final rows = t.rowsAt(muchLater);
      expect(rows.map((r) => r.state.bytes), [
        [0x40]
      ], reason: 'the fob press outlives the retention window; the idle state '
          'does not');
    });
  });

  group('manual overrides', () {
    test('stick against contradicting evidence', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      for (var i = 0; i < 6; i++) {
        t.handle(frame(0x1A0, [i]), now: t0);
      }
      t.setOverride(0x1A0, 0, ByteClass.checksum, now: t0);
      expect(t.channel(0x1A0)!.classAt(0), ByteClass.checksum);

      for (var i = 0; i < 200; i++) {
        t.handle(frame(0x1A0, [i % 4]), now: t0);
      }
      expect(t.channel(0x1A0)!.classAt(0), ByteClass.checksum,
          reason: 'the classifier does not quietly take an override back');
      expect(t.channel(0x1A0)!.isManualAt(0), isTrue);
    });

    test('clearing one hands the byte back to the evidence', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      for (var i = 0; i < 6; i++) {
        t.handle(frame(0x1A0, [7]), now: t0);
      }
      t.setOverride(0x1A0, 0, ByteClass.checksum, now: t0);
      t.setOverride(0x1A0, 0, null, now: t0);

      expect(t.channel(0x1A0)!.classAt(0), ByteClass.constant,
          reason: 'the statistics were gathered either way');
    });

    test('a new channel is seeded from the persisted library', () {
      final t = FrameTable();
      addTearDown(t.dispose);
      t.overrideLookup = (id, index) =>
          id == 0x1A0 && index == 1 ? ByteClass.counter : null;

      t.handle(frame(0x1A0, [1, 2]), now: t0);
      expect(t.channel(0x1A0)!.classAt(1), ByteClass.counter);
      expect(t.channel(0x1A0)!.classAt(0), ByteClass.unknown);
    });
  });
}
