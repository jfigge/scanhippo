// The two status dots, and the tap that changes the bus mode.
//
// These are worth pumping rather than reasoning about, because both are pure
// renderings of a state the board notified and the failure mode for both is
// silent: an icon that draws the safe state without having heard it looks
// exactly like one that heard it. The seam is LeaderLink.debugFeedAccess —
// without it there is no reachable state here but AccessState.unknown.
//
// What is NOT covered, and cannot be: the toggle's success path. Sending a mode
// change needs a real BluetoothCharacteristic and LeaderLink exposes no seam
// for it, so everything below the "not connected" branch is bench work.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/ble/leader_link.dart';
import 'package:scanhippo/ui/console_page.dart';
import 'package:scanhippo/ui/settings_page.dart';
import 'package:scanhippo/ui/status_badges.dart';

void main() {
  late LeaderLink link;

  setUp(() => link = LeaderLink());
  tearDown(() => link.dispose());

  // bonds, maxBonds, armed, pairing, generation, result, seq, busMode, acc
  List<int> packet({int busMode = 0, int accessory = 0}) =>
      [2, 2, 0, 0, 7, 0, 3, busMode, accessory];

  // The badges are stateless and hold no listener of their own — on the real
  // screen it is ConsolePage that rebuilds them. This stands in for that, so a
  // test can move the state after pumping rather than only before.
  //
  // A factory, not a widget. Handing ListenableBuilder one instance to return
  // every time gets the rebuild skipped outright: Flutter short-circuits on
  // identical(newWidget, oldWidget), so the notification fires, the builder
  // runs, and the badge never rebuilds — which reads in a test exactly like a
  // badge that ignores the board.
  Widget host(Widget Function() build) => MaterialApp(
        home: Scaffold(
          body: ListenableBuilder(
            listenable: link,
            builder: (_, _) => build(),
          ),
        ),
      );

  group('the bus-mode badge', () {
    testWidgets('draws a question mark when the board has not said', (tester) async {
      await tester.pumpWidget(host(() => BusModeBadge(link: link)));

      expect(find.byIcon(Icons.help_outline), findsOneWidget);
      expect(find.byIcon(Icons.visibility_outlined), findsNothing,
          reason: 'the safe icon must not be drawn on a board that never said');
    });

    testWidgets('follows the board between listening and writing', (tester) async {
      link.debugFeedAccess(packet());
      await tester.pumpWidget(host(() => BusModeBadge(link: link)));
      expect(find.byIcon(Icons.visibility_outlined), findsOneWidget);

      link.debugFeedAccess(packet(busMode: 1));
      await tester.pump();
      expect(find.byIcon(Icons.bolt), findsOneWidget);
      expect(find.byIcon(Icons.visibility_outlined), findsNothing);

      // And back, because the board is the only thing that moves it.
      link.debugFeedAccess(packet());
      await tester.pump();
      expect(find.byIcon(Icons.visibility_outlined), findsOneWidget);
    });

    testWidgets('shows a spinner instead of an icon while a write is in flight',
        (tester) async {
      link.debugFeedAccess(packet());
      await tester.pumpWidget(host(() => BusModeBadge(link: link, busy: true)));

      expect(find.byType(CircularProgressIndicator), findsOneWidget);
      expect(find.byIcon(Icons.visibility_outlined), findsNothing);
    });

    testWidgets('is not a button when it has no handler', (tester) async {
      link.debugFeedAccess(packet());
      await tester.pumpWidget(host(() => BusModeBadge(link: link)));

      final semantics = tester.widget<Semantics>(
        find.ancestor(
          of: find.byType(Tooltip),
          matching: find.byType(Semantics),
        ).first,
      );
      expect(semantics.properties.button, isFalse);
    });
  });

  group('the accessory badge', () {
    testWidgets('draws nothing at all against firmware that does not report it',
        (tester) async {
      // Eight bytes: the bus mode is there, the accessory line is not.
      link.debugFeedAccess(packet(busMode: 1).sublist(0, 8));
      await tester.pumpWidget(host(() => AccessoryBadge(link: link)));

      expect(find.byIcon(Icons.power_outlined), findsNothing);
      expect(find.byIcon(Icons.power_off_outlined), findsNothing);
      expect(find.byType(Tooltip), findsNothing,
          reason: 'no icon means no tooltip either, not an invisible one');
    });

    testWidgets('draws nothing before the board has reported anything',
        (tester) async {
      await tester.pumpWidget(host(() => AccessoryBadge(link: link)));
      expect(find.byType(Tooltip), findsNothing);
    });

    testWidgets('follows the accessory line', (tester) async {
      link.debugFeedAccess(packet(accessory: 1));
      await tester.pumpWidget(host(() => AccessoryBadge(link: link)));
      expect(find.byIcon(Icons.power_outlined), findsOneWidget);

      link.debugFeedAccess(packet());
      await tester.pump();
      expect(find.byIcon(Icons.power_off_outlined), findsOneWidget);
      expect(find.byIcon(Icons.power_outlined), findsNothing);
    });

    testWidgets('is never a button — an app cannot switch a car on',
        (tester) async {
      link.debugFeedAccess(packet(accessory: 1));
      await tester.pumpWidget(host(() => AccessoryBadge(link: link)));

      final semantics = tester.widget<Semantics>(
        find.ancestor(
          of: find.byType(Tooltip),
          matching: find.byType(Semantics),
        ).first,
      );
      expect(semantics.properties.button, isFalse);
    });
  });

  group('on the console screen', () {
    testWidgets('both dots are stacked in the corner', (tester) async {
      link.debugFeedAccess(packet(busMode: 1, accessory: 1));
      await tester.pumpWidget(MaterialApp(home: ConsolePage(link: link)));
      await tester.pump();

      expect(find.byType(BusModeBadge), findsOneWidget);
      expect(find.byType(AccessoryBadge), findsOneWidget);
      expect(find.byIcon(Icons.bolt), findsOneWidget);
      expect(find.byIcon(Icons.power_outlined), findsOneWidget);
    });

    testWidgets('tapping the badge with nothing to toggle opens Settings',
        (tester) async {
      // Not connected, so there is no board to ask. The fallback is the screen
      // whose disabled switch explains why, rather than a dead tap.
      link.debugFeedAccess(packet());
      await tester.pumpWidget(MaterialApp(home: ConsolePage(link: link)));
      await tester.pump();

      await tester.tap(find.byType(BusModeBadge));
      await tester.pumpAndSettle();

      expect(find.byType(SettingsPage), findsOneWidget);
      expect(find.textContaining('Not connected'), findsOneWidget);
    });
  });
}
