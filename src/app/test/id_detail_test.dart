// The per-identifier page, pumped.
//
// The classification logic is tested against ByteStats and FrameTable, where it
// belongs. What is only testable here is the wiring: that the identifier in the
// grid is a link at all, that the column dropdown offers Auto alongside the
// seven classes, and that choosing one reaches the table and the library
// together — the two halves being "takes effect now" and "is still there
// tomorrow", and a control that did only one of them would be a trap.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/ble/leader_link.dart';
import 'package:scanhippo/sniffer/byte_class.dart';
import 'package:scanhippo/sniffer/frame_table.dart';
import 'package:scanhippo/sniffer/tag_library.dart';
import 'package:scanhippo/sniffer/vin.dart';
import 'package:scanhippo/ui/id_detail_page.dart';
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
  const vin = '4S4BSBNC7G3283471';

  setUp(() async {
    link = LeaderLink();
    tags = TagLibrary(MemoryStorage());
    await tags.load();
  });

  tearDown(() {
    link.dispose();
    tags.dispose();
  });

  /// A table fed the way the screen feeds it, with six sightings of one
  /// identifier — enough for its bytes to be classified. Byte 0 never moves and
  /// byte 2 walks, so one frame carries two different verdicts, which is the
  /// case the whole per-byte design exists for.
  FrameTable seeded() {
    final table = FrameTable();
    final sub = link.sniffEvents.listen(table.handle);
    addTearDown(sub.cancel);
    addTearDown(table.dispose);
    for (var i = 0; i < 6; i++) {
      link.debugFeedLine('!1A0 3 5A 00 0$i');
    }
    return table;
  }

  testWidgets('the identifier in the grid opens its own page', (tester) async {
    await tester.pumpWidget(_host(SnifferPage(link: link, tags: tags)));
    for (var i = 0; i < 6; i++) {
      link.debugFeedLine('!1A0 3 5A 00 0$i');
    }
    await tester.pump();

    await tester.tap(find.text('1A0').first);
    await tester.pumpAndSettle();

    expect(find.byType(IdDetailPage), findsOneWidget);
    expect(find.text('LAST SEEN'), findsOneWidget);
    expect(find.text('BEHAVIOUR'), findsOneWidget);
  });

  testWidgets('each column carries its class, with Auto to give it back', (
    tester,
  ) async {
    await tester.pumpWidget(
      _host(IdDetailPage(table: seeded(), id: 0x1A0, link: link, tags: tags)),
    );
    await tester.pump();

    await tester.tap(find.byType(DropdownButton<ByteClass?>).first);
    await tester.pumpAndSettle();

    expect(
      find.textContaining('Auto — constant'),
      findsOneWidget,
      reason:
          'byte 0 has not moved, and the menu says what it would revert '
          'to',
    );
    for (final c in ByteClass.values) {
      expect(find.textContaining(c.label), findsWidgets);
    }
  });

  testWidgets('an override reaches the table and the library together', (
    tester,
  ) async {
    link.setVin(vin);
    final table = seeded();

    await tester.pumpWidget(
      _host(IdDetailPage(table: table, id: 0x1A0, link: link, tags: tags)),
    );
    await tester.pump();

    await tester.tap(find.byType(DropdownButton<ByteClass?>).first);
    await tester.pumpAndSettle();
    await tester.tap(find.textContaining('counter').last);
    await tester.pumpAndSettle();

    expect(
      table.channel(0x1A0)!.classAt(0),
      ByteClass.counter,
      reason: 'takes effect now',
    );
    expect(table.channel(0x1A0)!.isManualAt(0), isTrue);
    expect(
      tags.classFor(decodeVin(vin), 0x1A0, 0),
      ByteClass.counter,
      reason: 'and is still there tomorrow',
    );

    // And the classifier does not take it back.
    for (var i = 0; i < 50; i++) {
      link.debugFeedLine('!1A0 3 5A 00 01');
    }
    await tester.pump();
    expect(table.channel(0x1A0)!.classAt(0), ByteClass.counter);
  });

  testWidgets('with no VIN an override still works, and says it is not saved', (
    tester,
  ) async {
    final table = seeded();

    await tester.pumpWidget(
      _host(IdDetailPage(table: table, id: 0x1A0, link: link, tags: tags)),
    );
    await tester.pump();

    await tester.tap(find.byType(DropdownButton<ByteClass?>).first);
    await tester.pumpAndSettle();
    await tester.tap(find.textContaining('counter').last);
    await tester.pumpAndSettle();

    expect(
      table.channel(0x1A0)!.classAt(0),
      ByteClass.counter,
      reason: 'the bench has no VIN, and is where this gets used',
    );
    expect(find.textContaining('Kept for this session'), findsOneWidget);
  });
}
