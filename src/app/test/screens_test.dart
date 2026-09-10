// The two new screens, pumped.
//
// Not an attempt to test the grid through the widget tree — the behaviour that
// matters is in FrameTable and TagLibrary, and it is tested there. This catches
// the failures a model test cannot see: a row that overflows, a null vehicle
// that throws, a switch that is live when it has nothing to talk to.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/ble/leader_link.dart';
import 'package:scanhippo/sniffer/tag_library.dart';
import 'package:scanhippo/sniffer/vin.dart';
import 'package:scanhippo/ui/settings_page.dart';
import 'package:scanhippo/ui/sniffer_page.dart';

class MemoryStorage implements TagStorage {
  String? contents;

  @override
  Future<String?> read() async => contents;

  @override
  Future<void> write(String value) async => contents = value;
}

Widget _host(Widget child) => MaterialApp(home: child);

void main() {
  late LeaderLink link;
  late TagLibrary tags;

  setUp(() async {
    link = LeaderLink();
    tags = TagLibrary(MemoryStorage());
    await tags.load();
  });

  tearDown(() {
    link.dispose();
    tags.dispose();
  });

  testWidgets('the sniffer grid draws with nothing on the bus yet',
      (tester) async {
    await tester.pumpWidget(_host(SnifferPage(link: link, tags: tags)));
    await tester.pump();

    expect(find.text('CAN sniffer'), findsOneWidget);
    // One filter chip per behaviour, all showing: nothing is hidden until the
    // user hides it.
    expect(find.textContaining('constant'), findsOneWidget);
    expect(find.textContaining('checksum'), findsOneWidget);
    expect(find.textContaining('unclassified'), findsOneWidget);
    expect(find.textContaining('Rows appear as IDs turn up'), findsOneWidget);
    // No VIN has been read and none was stored, which must not throw — the
    // grid is usable before the car has been identified.
    expect(find.text('no VIN'), findsOneWidget);
  });

  testWidgets('showing all classes is offered only when some are hidden',
      (tester) async {
    await tester.pumpWidget(_host(SnifferPage(link: link, tags: tags)));
    await tester.pump();

    final button = tester.widget<TextButton>(
      find.ancestor(
        of: find.text('Show all'),
        matching: find.byType(TextButton),
      ),
    );
    expect(button.onPressed, isNull,
        reason: 'nothing is hidden by default, so there is nothing to undo');
  });

  testWidgets('the grid survives a window narrower than its columns',
      (tester) async {
    tester.view.physicalSize = const Size(500, 700);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);

    await tester.pumpWidget(_host(SnifferPage(link: link, tags: tags)));
    await tester.pump();

    expect(tester.takeException(), isNull);
  });

  testWidgets('rows, bytes and tags draw once frames arrive', (tester) async {
    tester.view.physicalSize = const Size(1400, 900);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);

    tags.lastVin = '4S4BSBNC6G3200001';
    await tester.pumpWidget(_host(SnifferPage(link: link, tags: tags)));
    await tester.pump();

    link.debugFeedLine('!1A0 8 00 11 22 33 44 55 66 77');
    link.debugFeedLine('!2B0 2 AB CD');
    // The feed is a stream, so the rows land a microtask after the line does.
    await tester.idle();
    await tester.pump();

    expect(find.text('1A0'), findsOneWidget);
    expect(find.text('2B0'), findsOneWidget);
    expect(find.text('AB'), findsOneWidget);
    expect(find.text('2016 Subaru'), findsOneWidget);
    expect(tester.takeException(), isNull);

    // A tag from the library shows against its row, with a very long one
    // ellipsized rather than pushing the table wider.
    tags.setTag(
      decodeVin(tags.lastVin),
      0x1A0,
      'brakes, and a label long enough to need truncating in the column',
      at: TagScope.vin,
    );
    await tester.pump();
    expect(find.textContaining('brakes'), findsOneWidget);
    expect(tester.takeException(), isNull);

    // Unmount rather than leaving the page running: the fade repaints on a
    // timer, and asserting that dispose() cancels it is worth a line — a
    // 20 Hz timer that outlives its screen is a laptop that never idles.
    await tester.pumpWidget(const SizedBox());
    await tags.flush();
  });

  testWidgets('the read-only switch is on and inert while disconnected',
      (tester) async {
    await tester.pumpWidget(_host(SettingsPage(link: link, tags: tags)));
    await tester.pump();

    final tile = tester.widget<SwitchListTile>(find.byType(SwitchListTile));
    expect(tile.value, isTrue, reason: 'read-only is the default and the safe state');
    expect(tile.onChanged, isNull, reason: 'there is no board to ask');
    expect(find.textContaining('Not connected'), findsOneWidget);
  });

  testWidgets('settings explains that the board forgets write mode',
      (tester) async {
    await tester.pumpWidget(_host(SettingsPage(link: link, tags: tags)));
    await tester.pump();

    expect(find.textContaining('comes up read-only on every power-up'),
        findsOneWidget);
    expect(find.text('Unique by VIN'), findsOneWidget);
    expect(find.text('Unique by vehicle type'), findsOneWidget);
  });

  testWidgets('the tag library section is absent without one', (tester) async {
    // The phone builds: no sniffer grid, so no tag library and no scope
    // setting to be confused by.
    await tester.pumpWidget(_host(SettingsPage(link: link)));
    await tester.pump();

    expect(find.byType(SwitchListTile), findsOneWidget);
    expect(find.text('Unique by VIN'), findsNothing);
  });
}
