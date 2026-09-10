// The capture and replay controls on the sniffer screen.
//
// The format and the playback clock are pinned down in capture_test.dart. What
// is left for the tree is the part a model test cannot see: that a recording
// picks up the live feed, that a cancelled save does not throw the recording
// away, and — the one that matters most — that a screen showing a file rather
// than a car says so unmistakably.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/ble/leader_link.dart';
import 'package:scanhippo/sniffer/capture.dart';
import 'package:scanhippo/sniffer/capture_store.dart';
import 'package:scanhippo/sniffer/sniff_event.dart';
import 'package:scanhippo/sniffer/tag_library.dart';
import 'package:scanhippo/ui/sniffer_page.dart';

class MemoryTagStorage implements TagStorage {
  String? contents;

  @override
  Future<String?> read() async => contents;

  @override
  Future<void> write(String value) async => contents = value;
}

/// Stands in for the macOS panels. `saveTo` null is the user cancelling.
class FakeCaptureStore implements CaptureStore {
  FakeCaptureStore({this.saveTo = '/tmp/bench.csv', this.toOpen});

  String? saveTo;
  CaptureFile? toOpen;

  CaptureFile? saved;
  String? suggestedName;
  int openCalls = 0;

  @override
  Future<String?> save(CaptureFile capture, {required String suggestedName}) async {
    this.suggestedName = suggestedName;
    if (saveTo == null) return null;
    saved = capture;
    return saveTo;
  }

  @override
  Future<CaptureFile?> open() async {
    openCalls++;
    return toOpen;
  }
}

void main() {
  late LeaderLink link;
  late TagLibrary tags;
  late FakeCaptureStore store;

  setUp(() async {
    link = LeaderLink();
    tags = TagLibrary(MemoryTagStorage());
    await tags.load();
    store = FakeCaptureStore();
  });

  tearDown(() {
    link.dispose();
    tags.dispose();
  });

  Widget host() => MaterialApp(
        home: SnifferPage(link: link, tags: tags, captures: store),
      );

  Future<void> wide(WidgetTester tester) async {
    // The toolbar scrolls horizontally, so the capture controls are only
    // reachable in a window wide enough to hold them.
    tester.view.physicalSize = const Size(1800, 900);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
  }

  CaptureFile bench() => CaptureFile(
        name: 'JF1ZCAC19H8600431-20260904-142207.csv',
        vin: 'JF1ZCAC19H8600431',
        startedAt: '2026-09-04T14:22:07.418-07:00',
        records: <CaptureRecord>[
          CaptureRecord(deltaMs: 0, event: SniffFrame(id: 0x0A0, bytes: const [0xF6, 0xC7])),
          CaptureRecord(deltaMs: 25, event: SniffFrame(id: 0x0C8, bytes: const [0x00, 0x1E])),
          CaptureRecord(deltaMs: 4000, event: SniffFrame(id: 0x120, bytes: const [0x81])),
        ],
      );

  testWidgets('recording writes what came off the feed, named for the capture',
      (tester) async {
    await wide(tester);
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Record'));
    await tester.pump();

    link.debugFeedLine('!1A0 8 00 11 22 33 44 55 66 77');
    link.debugFeedLine('!1A0 8 00 11 22 33 44 55 66 78');
    link.debugFeedLine('!2B0 2 AB CD');
    await tester.idle();
    await tester.pump();

    // The readout counts what has gone in, so a recording that is not picking
    // anything up is visible before it is stopped.
    expect(find.textContaining('(3)'), findsOneWidget);

    await tester.tap(find.textContaining('Stop'));
    await tester.pumpAndSettle();

    expect(store.saved, isNotNull);
    // Every frame, repeats included — not a deduped snapshot of the grid.
    expect(store.saved!.records.length, 3);
    expect(store.suggestedName, endsWith('.csv'));
    expect(store.suggestedName, startsWith('unknown-'));
    expect(find.textContaining('Saved 3 frames'), findsOneWidget);
  });

  testWidgets('the file is named for the car once a VIN is known',
      (tester) async {
    await wide(tester);
    link.setVin('JF1ZCAC19H8600431');
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Record'));
    await tester.pump();
    link.debugFeedLine('!1A0 2 00 11');
    await tester.idle();
    await tester.pump();

    await tester.tap(find.textContaining('Stop'));
    await tester.pumpAndSettle();

    expect(store.suggestedName, startsWith('JF1ZCAC19H8600431-'));
  });

  testWidgets('a cancelled save keeps the recording rather than losing it',
      (tester) async {
    await wide(tester);
    store.saveTo = null;
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Record'));
    await tester.pump();
    link.debugFeedLine('!1A0 2 00 11');
    await tester.idle();
    await tester.pump();

    await tester.tap(find.textContaining('Stop'));
    await tester.pumpAndSettle();

    // Still on the bar, still offering to write it.
    expect(find.text('Save capture (1)'), findsOneWidget);

    store.saveTo = '/tmp/bench.csv';
    await tester.tap(find.text('Save capture (1)'));
    await tester.pumpAndSettle();

    expect(store.saved!.records.length, 1);
    expect(find.text('Save capture (1)'), findsNothing);
  });

  testWidgets('replay says so, in the bar, the banner and the frame',
      (tester) async {
    await wide(tester);
    store.toOpen = bench();
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Replay…'));
    await tester.pumpAndSettle(const Duration(milliseconds: 100));

    // The one thing that must never be ambiguous, asserted in every place it
    // is claimed: the title, the source chip, and the banner.
    expect(find.text('CAN sniffer — REPLAY'), findsOneWidget);
    expect(find.text('REPLAY'), findsOneWidget);
    expect(find.text('REPLAY — recorded data, not the live bus'), findsOneWidget);
    // And the banner says which recording, so two captures of the same car are
    // not mistaken for each other.
    expect(
      find.textContaining('JF1ZCAC19H8600431-20260904-142207.csv'),
      findsOneWidget,
    );
    expect(find.byType(Slider), findsOneWidget);

    // The board is off the bus while a file is being watched.
    expect(link.sniffing, isFalse);
  });

  testWidgets('live traffic cannot leak into a replay', (tester) async {
    await wide(tester);
    store.toOpen = bench();
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Replay…'));
    await tester.pumpAndSettle(const Duration(milliseconds: 100));

    // A frame arriving off the wire mid-replay would put a row from another
    // moment under a banner promising recorded data.
    link.debugFeedLine('!7E8 3 41 0C 1A');
    await tester.idle();
    await tester.pump();

    expect(find.text('7E8'), findsNothing);
    expect(find.text('0A0'), findsOneWidget);
  });

  testWidgets('returning to live clears the replayed rows and resumes the bus',
      (tester) async {
    await wide(tester);
    store.toOpen = bench();
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Replay…'));
    await tester.pumpAndSettle(const Duration(milliseconds: 100));
    expect(find.text('0A0'), findsOneWidget);

    await tester.tap(find.text('Return to live'));
    await tester.pumpAndSettle();

    expect(find.text('CAN sniffer'), findsOneWidget);
    expect(find.text('REPLAY — recorded data, not the live bus'), findsNothing);
    expect(find.text('0A0'), findsNothing);
    expect(find.byType(Slider), findsNothing);

    link.debugFeedLine('!7E8 3 41 0C 1A');
    await tester.idle();
    await tester.pump();
    expect(find.text('7E8'), findsOneWidget);
  });

  testWidgets('recording and replay are exclusive', (tester) async {
    await wide(tester);
    store.toOpen = bench();
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Replay…'));
    await tester.pumpAndSettle(const Duration(milliseconds: 100));

    // Recording a replay would write a copy of the file that is playing.
    final record = tester.widget<TextButton>(
      find.ancestor(of: find.text('Record'), matching: find.byType(TextButton)),
    );
    expect(record.onPressed, isNull);
  });

  testWidgets('a file with nothing readable in it does not enter replay',
      (tester) async {
    await wide(tester);
    store.toOpen = const CaptureFile(records: <CaptureRecord>[]);
    await tester.pumpWidget(host());
    await tester.pump();

    await tester.tap(find.text('Replay…'));
    await tester.pumpAndSettle();

    expect(find.text('CAN sniffer'), findsOneWidget);
    expect(find.textContaining('no frames this version can read'),
        findsOneWidget);
  });
}
