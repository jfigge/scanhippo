// VIN decoding, which the tag library is keyed on.
//
// Worth testing on its own because a wrong key here is not a visible bug: the
// app carries on working and quietly files a car's tags under a name it will
// never look up again. The two VINs below are real 2016 Subaru Outback
// patterns with correct check digits — the car this project was built around.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/sniffer/vin.dart';

void main() {
  const outback = '4S4BSBNC6G3200001';
  const sameModel = '4S4BSBNC8G3299999'; // identical car, different serial
  const nextYear = '4S4BSBNC4H3200001'; // 2017, same everything else

  test('decodes a well-formed VIN', () {
    final v = decodeVin(outback)!;
    expect(v.vin, outback);
    expect(v.modelYear, 2016);
    expect(v.manufacturer, 'Subaru');
    expect(v.checkDigitValid, isTrue);
    expect(v.label, '2016 Subaru');
  });

  test('normalises what somebody types', () {
    final v = decodeVin('  4s4bsbnc6-g3200001 ')!;
    expect(v.vin, outback);
  });

  test('rejects anything that is not a VIN', () {
    expect(decodeVin(null), isNull);
    expect(decodeVin(''), isNull);
    expect(decodeVin('4S4BSBNC6G320000'), isNull, reason: '16 characters');
    expect(decodeVin('4S4BSBNC6G32000012'), isNull, reason: '18 characters');
    // I, O and Q are excluded by ISO 3779 precisely so they cannot be confused
    // with 1 and 0, which is the mistake a hand-typed VIN invites.
    expect(decodeVin('4S4BSBNC6G32OOO01'), isNull);
  });

  test('a bad check digit is flagged, not rejected', () {
    // Rejecting would be wrong: the check digit is mandatory in North America
    // and optional elsewhere, so a legitimate VIN can fail it.
    final v = decodeVin('4S4BSBNC7G3200001')!;
    expect(v.checkDigitValid, isFalse);
    expect(v.vin, '4S4BSBNC7G3200001');
  });

  group('the vehicle-type key', () {
    test('two identical cars share it', () {
      expect(decodeVin(outback)!.typeKey, decodeVin(sameModel)!.typeKey);
    });

    test('but the VIN keys do not', () {
      expect(decodeVin(outback)!.vin, isNot(decodeVin(sameModel)!.vin));
    });

    test('a different model year is a different type', () {
      expect(decodeVin(outback)!.typeKey, isNot(decodeVin(nextYear)!.typeKey));
      expect(decodeVin(nextYear)!.modelYear, 2017);
    });

    test('it excludes the check digit, the plant and the serial', () {
      // Nine characters: WMI + VDS + model-year code. Those three are what
      // differ between two otherwise identical cars, so including any of them
      // would defeat the whole scope.
      final v = decodeVin(outback)!;
      expect(v.typeKey, '4S4BSBNCG');
      expect(v.typeKey.length, 9);
    });
  });

  test('the model year uses position 7 to pick its 30-year cycle', () {
    // 'G' is 1986 and 2016. An alphabetic position 7 means the later pass.
    expect(decodeVin('JF2SJAEC8G8300123')!.modelYear, 2016);
    // Same year code, numeric position 7 — a car from the earlier cycle. The
    // check digit is wrong here and deliberately so: the year must not depend
    // on it.
    final early = decodeVin('JF2SJA1C8G8300123')!;
    expect(early.modelYear, 1986);
  });
}
