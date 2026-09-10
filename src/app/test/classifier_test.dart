// The cascade, one test per branch, plus the cases that are easy to get wrong.
//
// Three of these pin down departures from the obvious reading of the feature
// spec, and each is here because getting it the obvious way round produces a
// classifier that fails on a real car rather than on the bench:
//
//   * a counter packed into part of a byte wraps to the lowest value it takes,
//     not to zero;
//   * a two-bit counter has four values, so testing enumerated before counter
//     swallows every counter a Honda powertrain frame carries;
//   * an identifier that never moves is sent once by the board and would sit at
//     unknown for ever without a rule that lets time settle it.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/sniffer/byte_class.dart';
import 'package:scanhippo/sniffer/classifier.dart';

void main() {
  final t0 = DateTime.utc(2026, 1, 1, 12);

  /// Feeds [values] one per notional frame and returns the settled stats.
  ByteStats feed(Iterable<int> values, {DateTime? at}) {
    final s = ByteStats();
    for (final v in values) {
      s.observe(v, at ?? t0);
    }
    return s;
  }

  group('the cascade', () {
    test('one value is constant', () {
      expect(feed(List<int>.filled(6, 0x5A)).effective, ByteClass.constant);
    });

    test('under the sample floor it claims nothing', () {
      expect(feed([1, 2, 3]).effective, ByteClass.unknown,
          reason: 'three sightings is not evidence');
      expect(feed(List<int>.filled(5, 7)).effective, ByteClass.unknown);
    });

    test('two values are binary', () {
      expect(feed([0, 1, 0, 0, 1, 0, 1]).effective, ByteClass.binary);
    });

    test('a handful of values is an enumeration', () {
      // Deliberately out of order, so nothing here looks like a counter.
      expect(feed([2, 0, 3, 1, 3, 0, 2, 1, 0, 3]).effective,
          ByteClass.enumerated);
    });

    test('stepping by one is a counter', () {
      expect(feed(List<int>.generate(21, (i) => i)).effective,
          ByteClass.counter);
    });

    test('scattered values with large steps are a checksum', () {
      // A linear congruential sequence taken modulo 256: no pattern a byte-wise
      // test can see, and consecutive values effectively independent, which is
      // exactly what a checksum looks like from here.
      var x = 12345;
      final s = feed(List<int>.generate(60, (_) {
        x = (1103515245 * x + 12345) & 0x7FFFFFFF;
        return (x >> 16) & 0xFF;
      }));
      expect(s.effective, ByteClass.checksum);
      expect(s.meanAbsDelta, greaterThan(kChecksumMeanDelta),
          reason: 'random bytes converge on 85.33, not on zero');
    });

    test('many values moving in small steps are continuous', () {
      // A triangle over the full range, twenty-odd counts a step: many values,
      // wide range, and nothing like the jump a checksum makes.
      final s = feed(List<int>.generate(40, (i) {
        final p = i % 24;
        return (p < 12 ? p : 24 - p) * 21;
      }));
      expect(s.effective, ByteClass.continuous);
      expect(s.meanAbsDelta, lessThan(kChecksumMeanDelta));
    });
  });

  group('counters that do not occupy a whole byte', () {
    test('a nibble under a fixed signature wraps to its own floor', () {
      // 0xA0..0xAF and round again: the high nibble is a frozen signature, so
      // the byte never goes near zero. A wrap rule written against zero scores
      // every wrap as a miss and the byte never classifies at all.
      final values = <int>[];
      for (var pass = 0; pass < 3; pass++) {
        for (var i = 0; i < 16; i++) {
          values.add(0xA0 | i);
        }
      }
      final s = feed(values);
      expect(s.effective, ByteClass.counter);
      expect(s.stepOther, 0, reason: 'the wrap is a step, not a violation');
    });

    test('a two-bit counter is a counter, not an enumeration', () {
      // The Honda powertrain case, and the reason counter is tested before
      // enumerated: four values sits squarely inside the enumerated band.
      final s = feed(List<int>.generate(16, (i) => i % 4));
      expect(s.effective, ByteClass.counter);
    });

    test('a four-value enumeration that does not cycle stays an enumeration',
        () {
      expect(feed([2, 0, 3, 1, 0, 2, 3, 0, 1, 2, 0, 3]).effective,
          ByteClass.enumerated,
          reason: 'nothing is lost by testing counter first');
    });

    test('a counter survives the occasional dropped frame', () {
      // Frames go missing at the receive buffers and again over BLE. A test
      // that demanded every step would fail on the first one.
      final values = <int>[];
      for (var i = 0; i < 40; i++) {
        if (i % 13 == 7) continue; // a hole
        values.add(i % 32);
      }
      expect(feed(values).effective, ByteClass.counter);
    });
  });

  group('time settles what evidence cannot', () {
    test('an identifier seen once and never again becomes constant', () {
      // The board sends a row only when its payload moves, so a wholly static
      // identifier arrives exactly once. Without this it would sit at unknown
      // for the whole session — unhideable, despite being the most settled
      // thing on the bus.
      final s = ByteStats()..observe(0x11, t0);
      expect(s.effective, ByteClass.unknown);

      expect(s.refresh(t0.add(const Duration(seconds: 9))), ByteClass.unknown);
      expect(s.refresh(t0.add(kStaticAfter)), ByteClass.constant);
    });

    test('a byte still arriving is not settled early by the clock', () {
      final s = feed([0, 1, 0]);
      expect(s.refresh(t0.add(const Duration(minutes: 5))), ByteClass.unknown,
          reason: 'two values is not one value, however long it has been');
    });
  });

  group('classifications stay revisable', () {
    test('binary at six samples, enumerated at forty', () {
      final s = feed(List<int>.generate(6, (i) => i % 2));
      expect(s.effective, ByteClass.binary);

      for (var i = 0; i < 34; i++) {
        s.observe(i % 3, t0);
      }
      expect(s.effective, ByteClass.enumerated,
          reason: 'a third value appeared, and nothing was frozen at frame six');
    });
  });

  group('violations', () {
    test('a constant taking a second value', () {
      final s = feed(List<int>.filled(6, 0));
      expect(s.violates(0), isFalse);
      expect(s.violates(1), isTrue);
    });

    test('an enumeration taking a value outside its set', () {
      final s = feed([2, 0, 3, 1, 3, 0, 2, 1]);
      expect(s.violates(3), isFalse);
      expect(s.violates(9), isTrue);
    });

    test('a counter skipping', () {
      final s = feed(List<int>.generate(21, (i) => i));
      expect(s.violates(21), isFalse);
      expect(s.violates(200), isTrue);
    });

    test('a continuous byte jumping further than it ever has', () {
      final s = feed(List<int>.generate(40, (i) {
        final p = i % 24;
        return (p < 12 ? p : 24 - p) * 21;
      }));
      final last = s.previous!;
      expect(s.violates((last + 20).clamp(0, 255)), isFalse);
      expect(s.violates(last > 127 ? 0 : 255), isTrue);
    });

    test('a checksum never violates, because it has no pattern to break', () {
      var x = 999;
      final s = feed(List<int>.generate(60, (_) {
        x = (1103515245 * x + 12345) & 0x7FFFFFFF;
        return (x >> 16) & 0xFF;
      }));
      expect(s.effective, ByteClass.checksum);
      for (var v = 0; v < 256; v++) {
        expect(s.violates(v), isFalse);
      }
    });

    test('recorded on the sample that broke the pattern, not the one after',
        () {
      final s = feed(List<int>.filled(6, 0));
      expect(s.violatedAt, isNull);
      final at = t0.add(const Duration(seconds: 1));
      expect(s.observe(9, at), isTrue);
      expect(s.violatedAt, at);

      // And the same value a second time is no longer a surprise.
      expect(s.observe(9, at), isFalse);
    });
  });

  group('manual overrides', () {
    test('outrank the evidence and are what gets violated', () {
      final s = feed(List<int>.filled(6, 0));
      s.override(ByteClass.counter, t0);

      expect(s.effective, ByteClass.counter);
      expect(s.inferred, ByteClass.constant,
          reason: 'what the classifier still thinks stays visible underneath');
      expect(s.violates(1), isFalse, reason: '0 then 1 is a counter step');
      expect(s.violates(200), isTrue);
    });

    test('are not taken back as evidence accumulates', () {
      final s = feed(List<int>.filled(6, 0));
      s.override(ByteClass.checksum, t0);
      for (var i = 0; i < 200; i++) {
        s.observe(i % 4, t0);
      }
      expect(s.effective, ByteClass.checksum);
    });

    test('clearing hands the byte back to everything already gathered', () {
      final s = feed(List<int>.generate(21, (i) => i));
      s.override(ByteClass.constant, t0);
      expect(s.effective, ByteClass.constant);

      s.override(null, t0);
      expect(s.effective, ByteClass.counter,
          reason: 'the statistics were gathered either way');
    });
  });
}
