// The state characteristic, and what the app is allowed to conclude from it.
//
// The packet has grown twice by appending — seven bytes, then the bus mode,
// then the accessory line — so a board running older firmware sends one with
// the later fields simply absent. The one thing the app must not do there is
// fill the gap with a zero: "read-only" is the safe state and "accessories
// off" is the quiet one, and claiming either without hearing it is exactly the
// failure these indicators exist to prevent.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/ble/leader_link.dart';

void main() {
  // bonds, maxBonds, armed, pairing, generation, result, seq, busMode, acc
  List<int> packet({int busMode = 0, int accessory = 0}) =>
      [2, 2, 0, 0, 7, 0, 3, busMode, accessory];

  test('reads the bus mode from the eighth byte', () {
    expect(AccessState.parse(packet())!.busModeWrite, isFalse);
    expect(AccessState.parse(packet())!.busModeKnown, isTrue);

    final write = AccessState.parse(packet(busMode: 1))!;
    expect(write.busModeWrite, isTrue);
    expect(write.busModeKnown, isTrue);
  });

  test('reads the accessory line from the ninth byte', () {
    expect(AccessState.parse(packet())!.accessoryOn, isFalse);
    expect(AccessState.parse(packet())!.accessoryKnown, isTrue);

    final on = AccessState.parse(packet(accessory: 1))!;
    expect(on.accessoryOn, isTrue);
    expect(on.accessoryKnown, isTrue);
  });

  test('the two later fields are independent', () {
    // Write mode with the car off is reachable and correct, not a parse bug: a
    // connected phone holds the node awake, and only parking forces listen-only.
    final s = AccessState.parse(packet(busMode: 1))!;
    expect(s.busModeWrite, isTrue);
    expect(s.accessoryOn, isFalse);
  });

  test('firmware from before the accessory line reports nothing rather than off',
      () {
    final old = AccessState.parse(packet(busMode: 1).sublist(0, 8))!;
    expect(old.busModeKnown, isTrue, reason: 'the bus mode is still there');
    expect(old.busModeWrite, isTrue);
    expect(old.accessoryKnown, isFalse);
    expect(old.accessoryOn, isFalse,
        reason: 'false, but only accessoryKnown may be read as meaning it');
  });

  test('firmware from before the bus mode reports nothing rather than false', () {
    final old = AccessState.parse(packet().sublist(0, 7))!;
    expect(old.known, isTrue, reason: 'the rest of the packet is still good');
    expect(old.bondsUsed, 2);
    expect(old.busModeKnown, isFalse);
  });

  test('a short packet is no packet', () {
    // A partial read would otherwise render as "0 of 0 bonds", which looks
    // exactly like a board whose bonds have been wiped.
    expect(AccessState.parse([2, 2, 0]), isNull);
  });

  test('the unknown state claims nothing about the bus or the car', () {
    expect(AccessState.unknown.known, isFalse);
    expect(AccessState.unknown.busModeKnown, isFalse);
    expect(AccessState.unknown.accessoryKnown, isFalse);
  });

  test('the mode-refused result code has a readable name', () {
    expect(accessResultNames[5], isNotNull);
  });
}
