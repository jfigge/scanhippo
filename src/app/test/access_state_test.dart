// The state characteristic, and what the app is allowed to conclude from it.
//
// The bus mode is the eighth byte of a packet that used to be seven, so a
// board running older firmware sends a packet with no mode in it. The one
// thing the app must not do there is draw a confident "read-only": that is the
// safe state, and claiming it without hearing it is exactly the failure a
// read-only indicator exists to prevent.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/ble/leader_link.dart';

void main() {
  // bonds, maxBonds, armed, pairing, generation, result, seq, busMode
  List<int> packet({int busMode = 0}) => [2, 2, 0, 0, 7, 0, 3, busMode];

  test('reads the bus mode from the eighth byte', () {
    expect(AccessState.parse(packet())!.busModeWrite, isFalse);
    expect(AccessState.parse(packet())!.busModeKnown, isTrue);

    final write = AccessState.parse(packet(busMode: 1))!;
    expect(write.busModeWrite, isTrue);
    expect(write.busModeKnown, isTrue);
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

  test('the unknown state claims nothing about the bus', () {
    expect(AccessState.unknown.known, isFalse);
    expect(AccessState.unknown.busModeKnown, isFalse);
  });

  test('the mode-refused result code has a readable name', () {
    expect(accessResultNames[5], isNotNull);
  });
}
