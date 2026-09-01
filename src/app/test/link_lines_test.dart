// How one console line is sorted.
//
// The firmware has a single console, teed to USB and BLE alike — that is what
// stops the app ever exercising a path the bench has not. The cost is that the
// sniffer's rows and the console's prose arrive on the same pipe, and this is
// where they are separated again.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/ble/leader_link.dart';
import 'package:scanhippo/sniffer/sniff_event.dart';

void main() {
  late LeaderLink link;

  setUp(() => link = LeaderLink());
  tearDown(() => link.dispose());

  test('sniffer rows stay out of the console log', () async {
    final seen = <SniffEvent>[];
    final sub = link.sniffEvents.listen(seen.add);

    link.debugFeedLine('!1A0 2 AB CD');
    link.debugFeedLine('!R');
    await Future<void>.delayed(Duration.zero);

    // At 40 rows a second they would evict a minute of useful console output,
    // and nobody reads a grid as text.
    expect(link.lines, isEmpty);
    expect(seen, hasLength(2));
    expect((seen.first as SniffFrame).id, 0x1A0);
    expect(seen.last, isA<SniffReset>());

    await sub.cancel();
  });

  test('console prose still reaches the console', () {
    link.debugFeedLine('bus mode listen-only');
    expect(link.lines, ['bus mode listen-only']);
  });

  test('a malformed sniffer line is dropped, not shown as text', () {
    link.debugFeedLine('!1A0 8 00 11');
    expect(link.lines, isEmpty);
  });

  test('the VIN is picked up out of the console', () {
    var notified = 0;
    link.addListener(() => notified++);

    link.debugFeedLine('  [ECU 0 / 0x7E8] VIN = "4S4BSBNC6G3200001"');
    expect(link.vin, '4S4BSBNC6G3200001');
    expect(notified, greaterThan(0));

    // The line is still shown: it is what the board said, and the console is a
    // transcript rather than a filtered view.
    expect(link.lines, hasLength(1));
  });

  test('a VIN typed in by hand is treated the same way', () {
    // The escape hatch that keeps the grid usable while the board is passive:
    // reading a VIN over mode 09 is a transmission, and this is not.
    link.setVin('4S4BSBNC8G3299999');
    expect(link.vin, '4S4BSBNC8G3299999');
  });
}
