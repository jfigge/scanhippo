import 'package:flutter/foundation.dart';

/// A vehicle, as far as the tag library needs to know it.
///
/// Two keys, because tags are wanted at two scopes:
///
///   [vin]     this exact car.
///   [typeKey] every car built to the same pattern — same manufacturer, same
///             model, body, engine and trim, same model year.
///
/// [typeKey] is the first eight characters of the VIN plus the model-year
/// code: WMI (world manufacturer identifier), VDS (the descriptor section that
/// carries model, body, engine and series), and position 10. Deliberately
/// *not* the check digit, the plant code or the serial — those are what make
/// one car different from an identical one, and sharing a tag library across
/// identical cars is the entire point of the vehicle-type scope.
///
/// The key is built from raw characters, never from the decoded year or
/// manufacturer name. Those are display conveniences and can be wrong for a
/// manufacturer that does not follow the North American conventions; a library
/// keyed on them would be corrupted by a bad lookup table, and this one cannot
/// be.
@immutable
class VehicleIdentity {
  const VehicleIdentity({
    required this.vin,
    required this.typeKey,
    required this.checkDigitValid,
    this.manufacturer,
    this.modelYear,
  });

  final String vin;
  final String typeKey;

  /// Whether position 9 agrees with the standard weighted checksum.
  ///
  /// A warning rather than a rejection: the check digit is mandatory in North
  /// America and optional elsewhere, so plenty of legitimate VINs fail it. It
  /// is worth surfacing anyway, because the realistic way a VIN gets here is
  /// mis-transcribed from a windscreen — and a typo silently becomes a
  /// permanent, separate tag library for a car that does not exist.
  final bool checkDigitValid;

  final String? manufacturer;
  final int? modelYear;

  /// What to put on screen. Falls back through what is actually known rather
  /// than inventing a label: an unrecognised WMI shows its three characters,
  /// which is still enough to tell two cars apart.
  String get label {
    final make = manufacturer ?? vin.substring(0, 3);
    return <String>[?modelYear?.toString(), make].join(' ');
  }

  @override
  bool operator ==(Object other) =>
      other is VehicleIdentity && other.vin == vin;

  @override
  int get hashCode => vin.hashCode;
}

/// Characters a VIN may not contain. I, O and Q are excluded by ISO 3779 so
/// they cannot be confused with 1 and 0 — which is exactly the confusion a
/// hand-typed VIN invites, so it is worth rejecting rather than accepting and
/// silently keying a library on a character that cannot be right.
final RegExp _vinShape = RegExp(r'^[A-HJ-NPR-Z0-9]{17}$');

/// Transliteration table for the check digit, from FMVSS 565.
const Map<String, int> _translit = <String, int>{
  'A': 1, 'B': 2, 'C': 3, 'D': 4, 'E': 5, 'F': 6, 'G': 7, 'H': 8,
  'J': 1, 'K': 2, 'L': 3, 'M': 4, 'N': 5, 'P': 7, 'R': 9,
  'S': 2, 'T': 3, 'U': 4, 'V': 5, 'W': 6, 'X': 7, 'Y': 8, 'Z': 9,
};

const List<int> _weights = <int>[8, 7, 6, 5, 4, 3, 2, 10, 0, 9, 8, 7, 6, 5, 4, 3, 2];

/// Model-year codes, position 10. The letters skip I, O, Q, U and Z.
const String _yearCodes = 'ABCDEFGHJKLMNPRSTVWXY123456789';

/// A very small manufacturer table — display only.
///
/// Kept deliberately short. A complete WMI registry is thousands of entries
/// that would need maintaining, and nothing in this app *works* better for
/// knowing the name: the tag library is keyed on the raw characters either
/// way. These are the ones the project has actually met.
const Map<String, String> _wmi = <String, String>{
  'JF1': 'Subaru',
  'JF2': 'Subaru',
  '4S3': 'Subaru',
  '4S4': 'Subaru',
  'JHL': 'Honda',
  '5FN': 'Honda',
  '2HK': 'Honda',
  'JTD': 'Toyota',
  'JTM': 'Toyota',
  '4T1': 'Toyota',
  '5TD': 'Toyota',
};

/// Parses a VIN into the two keys the tag library uses.
///
/// Returns null for anything that is not a well-formed 17-character VIN. A
/// failed *check digit* still returns an identity, flagged — see
/// [VehicleIdentity.checkDigitValid].
VehicleIdentity? decodeVin(String? raw) {
  if (raw == null) return null;
  final vin = raw.toUpperCase().replaceAll(RegExp(r'[\s-]'), '');
  if (!_vinShape.hasMatch(vin)) return null;

  return VehicleIdentity(
    vin: vin,
    typeKey: vin.substring(0, 8) + vin[9],
    checkDigitValid: _checkDigitOk(vin),
    manufacturer: _wmi[vin.substring(0, 3)],
    modelYear: _modelYear(vin),
  );
}

bool _checkDigitOk(String vin) {
  var sum = 0;
  for (var i = 0; i < 17; i++) {
    final c = vin[i];
    final v = _translit[c] ?? int.tryParse(c);
    if (v == null) return false;
    sum += v * _weights[i];
  }
  final remainder = sum % 11;
  final expected = remainder == 10 ? 'X' : remainder.toString();
  return vin[8] == expected;
}

/// The model year from position 10.
///
/// The code repeats on a 30-year cycle — 'G' is both 1986 and 2016 — and the
/// tie-break is position 7: alphabetic for 2010 and later, numeric before it.
/// That rule is a convention rather than a law, which is another reason the
/// library is keyed on the raw character and this only ever labels a screen.
int? _modelYear(String vin) {
  final index = _yearCodes.indexOf(vin[9]);
  if (index < 0) return null;

  // Position 7 is numeric for 1980-2009 and alphabetic for 2010 onwards, which
  // is what separates the two passes of a code that would otherwise be
  // ambiguous by exactly thirty years.
  final modern = RegExp(r'[A-Z]').hasMatch(vin[6]);
  return (modern ? 2010 : 1980) + index;
}
