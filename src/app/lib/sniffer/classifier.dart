import 'dart:math' as math;

import 'byte_class.dart';

/*
   Per-byte behaviour classification.

   THE PROBLEM THIS REPLACES.  The old noise filter asked one question of a
   whole message -- did anything move? -- and on a real bus the answer is always
   yes, so it hid everything.  Worse, it hid the *interesting* messages first: a
   lock-state heartbeat whose payload barely moves still carries a sequence
   counter, and the counter alone made the row look like chatter.  Press unlock
   on the fob and the byte that answered had already been filtered away.

   So this asks a narrower question of each byte position independently, and the
   answers compose: a heartbeat reads as five constants, a counter and a
   checksum, and the user can hide the three behaviours they have already
   explained and keep watching the columns they have not.

   INCREMENTAL, NEVER BATCH.  Everything here is a running fold: a set of values
   seen, a running mean, two counters.  Nothing needs the history, which matters
   for two reasons.  It works live, on a feed that never ends.  And it works
   under replay seek, which rewinds to zero and re-pushes thousands of records
   as fast as the loop runs -- a fold lands on the same answer either way, where
   anything windowed or wall-clock-dependent would not.

   REVISABLE, NEVER FROZEN.  A byte that looked binary over six frames can prove
   enumerated at frame forty when a third value appears, and a coolant
   temperature that sat on two values at idle becomes continuous once the engine
   warms.  classify() is a pure function of the accumulated stats and is re-run
   on every sample, so the classification follows the evidence for the whole
   session.  The one thing that does not move is a manual override -- see
   [ByteStats.manual].
*/

/// Frames a byte must appear in before it is classified at all.
///
/// Six gives five deltas, which is the fewest that can distinguish "steps by
/// one" from "happens to have gone up twice".
const int kMinSamples = 6;

/// How long a byte that has never moved may take to be called constant.
///
/// This exists because of a property of the transport, not of the data.
/// `Sniffer.h` sends a row only when its payload moves, so a wholly static
/// identifier arrives exactly once and never again -- and would sit at
/// [ByteClass.unknown] for the whole session, unhideable, despite being the
/// most established behaviour on the bus.
///
/// Ten seconds is roughly sixteen times the board's round-robin cycle at bench
/// load, so it cannot fire on an identifier that is merely being starved of
/// link budget rather than genuinely still.
const Duration kStaticAfter = Duration(seconds: 10);

/// The largest number of distinct values still called an enumeration.
const int kMaxEnumValues = 8;

/// How much of the evidence must step by one before a byte is called a counter.
///
/// Not all of it.  Frames are dropped in two places while sniffing -- the
/// acceptance filters are wide open, so the two receive buffers overflow, and
/// the BLE link is rate limited on top -- so a real counter skips occasionally.
/// A test that demanded every step fails on the first dropped frame.
const double kCounterRatio = 0.85;
const int kMinCounterPairs = 8;

/// Mean absolute delta at or above which a byte is called a checksum.
///
/// Two uniformly random bytes differ by `(n^2 - 1) / 3n` on average, which for
/// n = 256 is 65535/768 = 85.33.  That is what a checksum converges to, because
/// consecutive checksum values are effectively independent.
///
/// A sensor cannot do that.  The thing it measures has inertia -- a coolant
/// temperature does not jump from 0x12 to 0xC8 and back between two frames --
/// so its deltas cluster near zero however wide its range.  The discriminator
/// is step size, not value range, which is also why this finds a checksum
/// wherever it sits rather than assuming it is the last byte.
///
/// 40 is 47% of the random figure, and the fastest-moving continuous signal on
/// the bench clears it by better than a factor of two in the other direction.
const double kChecksumMeanDelta = 40;

/// Deltas needed before checksum and continuous can be told apart.
///
/// Higher than [kMinSamples] on purpose.  Four deltas of a random byte have far
/// too much spread to call: a fifty-fifty chance of landing either side of the
/// threshold.  Sixteen is enough for the mean to have settled, and until then a
/// many-valued byte reads as continuous, which is the answer that does less
/// harm if wrong -- continuous is the class a user is least likely to hide
/// early.
const int kMinDeltaPairs = 16;

/// A continuous byte is violated by a jump this many times its own mean...
const double kContinuousJumpFactor = 4;

/// ...but never by less than this, so a byte that has been perfectly still does
/// not report a violation for every unit of ordinary noise.
const int kContinuousJumpFloor = 8;

/// Everything known about one byte position of one CAN identifier.
///
/// Bounded by construction: [values] cannot exceed 256 entries, and nothing
/// else here grows at all.  One of these per byte per identifier is a few
/// hundred bytes for a whole bus.
class ByteStats {
  /// Frames in which this position was present. A frame shorter than the
  /// widest DLC seen simply does not count towards the bytes it lacks.
  int samples = 0;

  final Set<int> values = <int>{};

  int minSeen = 0xFF;
  int maxSeen = 0;

  int? previous;
  int deltaPairs = 0;

  /// Running mean of the absolute difference between consecutive values.
  ///
  /// A mean rather than a histogram: the question is only which end of the
  /// range the deltas sit at, and a mean answers that in one double.
  double meanAbsDelta = 0;

  /// Pairs that stepped by one, or wrapped. See [_isCounterStep].
  int stepUp = 0;
  int stepOther = 0;

  DateTime? firstSeen;
  DateTime? lastChanged;

  /// A class the user picked by hand, which the classifier will not overwrite.
  ///
  /// Sticky for the whole session and persisted against the vehicle, because
  /// the user is looking at the car and the classifier is looking at six
  /// samples. Where they disagree the user is usually right, and being quietly
  /// overruled two minutes later would make the control useless.
  ByteClass? manual;

  ByteClass inferred = ByteClass.unknown;

  /// When this byte last took a value its own classification did not predict.
  ///
  /// The load-bearing part of the workflow: hide the behaviours that have
  /// settled, press the fob, and the byte that answers is surfaced by *this*
  /// rather than by reclassification. Reclassification alone is not enough --
  /// a counter that skips is still a counter, and a constant that gains a
  /// second value becomes binary, which the user may also have hidden.
  DateTime? violatedAt;

  /// What the rest of the app should believe about this byte.
  ByteClass get effective => manual ?? inferred;

  bool get isManual => manual != null;

  /// Records one sighting, and reports whether it broke the established
  /// pattern.
  ///
  /// Order matters here.  The violation is tested against the classification
  /// and the evidence as they stood *before* this value, because absorbing it
  /// first would fold the surprise into the very statistics being asked about
  /// -- a new value added to [values] is, by then, a value this byte is known
  /// to take.
  bool observe(int v, DateTime at) {
    final violated = violates(v);
    if (violated) violatedAt = at;

    final p = previous;
    if (p != null) {
      deltaPairs++;
      final d = (v - p).abs();
      meanAbsDelta += (d - meanAbsDelta) / deltaPairs;
      if (_isCounterStep(p, v)) {
        stepUp++;
      } else {
        stepOther++;
      }
      if (v != p) lastChanged = at;
    }

    samples++;
    firstSeen ??= at;
    values.add(v);
    if (v < minSeen) minSeen = v;
    if (v > maxSeen) maxSeen = v;
    previous = v;

    inferred = _infer(at);
    return violated;
  }

  /*
     A counter step, allowing for a counter that does not occupy a whole byte.

     The wrap goes back to the lowest value seen, not to zero.  A counter packed
     into the low nibble of a byte whose high nibble is a fixed signature runs
     0xA0..0xAF and wraps to 0xA0 -- and a zero-wrap rule would score every wrap
     as a violation, hold the step ratio below the threshold and stop the byte
     ever classifying as a counter at all.  That packing is the common case on a
     real bus, not an edge case.

     The `>= 3` guard keeps a two- or three-valued byte from being read as a
     tiny wrapping counter on the strength of one lucky descent.  Those are
     caught by the binary and enumerated tests ahead of this one anyway.
  */
  bool _isCounterStep(int from, int to) {
    if (to == from + 1) return true;
    return from == maxSeen && to == minSeen && (maxSeen - minSeen) >= 3;
  }

  /// Whether [v] contradicts what this byte is currently believed to be.
  ///
  /// Judged against [effective], so a manual override is what gets violated
  /// once the user has set one -- which is the point of setting it.
  bool violates(int v) {
    if (previous == null) return false;
    return switch (effective) {
      ByteClass.unknown => false,

      // Nothing to break: a checksum's whole classification is "no pattern".
      // A frame whose only reaction to a control is its checksum stays hidden,
      // which is a real limitation and is called out in the class tooltip.
      ByteClass.checksum => false,
      ByteClass.constant => !values.contains(v),
      ByteClass.binary => !values.contains(v),
      ByteClass.enumerated => !values.contains(v),
      ByteClass.counter => !_isCounterStep(previous!, v),
      ByteClass.continuous =>
        (v - previous!).abs() >
            math.max(
              kContinuousJumpFloor.toDouble(),
              kContinuousJumpFactor * meanAbsDelta,
            ),
    };
  }

  /*
     The cascade.  First match wins.

     Two places depart from the order in the feature spec, both deliberate:

     CONSTANT IS TESTED BEFORE THE SAMPLE FLOOR.  See [kStaticAfter] -- an
     identifier that never moves is sent once and would otherwise never reach
     six samples, so the most established behaviour on the bus would be the one
     thing that could never be hidden.

     COUNTER IS TESTED BEFORE ENUMERATED, not merely before checksum.  The spec
     puts enumerated first, and on a real Honda powertrain frame that swallows
     the counter whole: those counters are two bits wide, so they take four
     values, land inside the three-to-eight enumerated band and never reach the
     counter test.  A two-bit sequence counter on a heartbeat is exactly the
     thing this feature was built to see through, so it gets tested first.
     Nothing is lost the other way -- a genuine four-state enumeration does not
     cycle 0,1,2,3,0,1,2,3 in order, and if it does, "counter" is the more
     useful description of it.
  */
  ByteClass _infer(DateTime now) {
    final n = values.length;
    final since = firstSeen;

    if (n == 1 &&
        (samples >= kMinSamples ||
            (since != null && now.difference(since) >= kStaticAfter))) {
      return ByteClass.constant;
    }
    if (samples < kMinSamples) return ByteClass.unknown;
    if (n == 2) return ByteClass.binary;

    final steps = stepUp + stepOther;
    if (steps >= kMinCounterPairs && stepUp / steps >= kCounterRatio) {
      return ByteClass.counter;
    }
    if (n <= kMaxEnumValues) return ByteClass.enumerated;

    if (deltaPairs >= kMinDeltaPairs && meanAbsDelta >= kChecksumMeanDelta) {
      return ByteClass.checksum;
    }
    return ByteClass.continuous;
  }

  /// Re-runs the cascade without a new sample.
  ///
  /// Needed for one case only: a byte that has been seen once and not moved
  /// becomes constant by the passage of time rather than by an event, and
  /// nothing will call [observe] on it again to notice.
  ByteClass refresh(DateTime now) {
    if (samples == 0) return inferred;
    return inferred = _infer(now);
  }

  /// Sets or clears the manual override.
  ///
  /// Clearing hands the byte straight back to the accumulated evidence rather
  /// than starting it over: the statistics were gathered whether or not anyone
  /// was overriding the verdict drawn from them.
  void override(ByteClass? c, DateTime now) {
    manual = c;
    if (c == null && samples > 0) inferred = _infer(now);
  }
}
