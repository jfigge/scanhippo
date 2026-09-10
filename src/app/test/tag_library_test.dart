// The tag library: two scopes, and the precedence between them.
//
// Run against an in-memory store rather than a file, which is the reason
// TagStorage is an interface — these exercise the real load and save paths
// without a plugin, so the JSON that ships is the JSON that is tested.
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/sniffer/byte_class.dart';
import 'package:scanhippo/sniffer/tag_library.dart';
import 'package:scanhippo/sniffer/vin.dart';

class MemoryStorage implements TagStorage {
  String? contents;

  @override
  Future<String?> read() async => contents;

  @override
  Future<void> write(String value) async => contents = value;
}

void main() {
  // Two 2016 Outbacks, built to the same pattern. This is the pair the
  // vehicle-type scope exists for.
  final mine = decodeVin('4S4BSBNC6G3200001')!;
  final theirs = decodeVin('4S4BSBNC8G3299999')!;
  final newer = decodeVin('4S4BSBNC4H3200001')!; // 2017

  late MemoryStorage storage;
  late TagLibrary lib;

  setUp(() async {
    storage = MemoryStorage();
    lib = TagLibrary(storage);
    await lib.load();
  });

  test('a VIN tag applies to one car', () async {
    lib.setTag(mine, 0x1A0, 'brakes', at: TagScope.vin);
    expect(lib.tagFor(mine, 0x1A0), 'brakes');
    expect(lib.tagFor(theirs, 0x1A0), isNull);
  });

  test('a vehicle-type tag is inherited by identical cars', () async {
    lib.setTag(mine, 0x1A0, 'brakes', at: TagScope.vehicleType);
    expect(lib.tagFor(mine, 0x1A0), 'brakes');
    expect(lib.tagFor(theirs, 0x1A0), 'brakes');
    // ...but not by a car of a different year, whose bus may differ.
    expect(lib.tagFor(newer, 0x1A0), isNull);
  });

  test('a VIN tag overrides the one inherited from the vehicle type', () {
    // The case the whole precedence rule exists for: higher trims carry extra
    // modules, so an ID can mean one thing on one car and nothing on another.
    lib.setTag(mine, 0x1A0, 'brakes', at: TagScope.vehicleType);
    lib.setTag(mine, 0x1A0, 'brakes (this car has EyeSight)', at: TagScope.vin);

    expect(lib.tagFor(mine, 0x1A0), 'brakes (this car has EyeSight)');
    expect(lib.isOverride(mine, 0x1A0), isTrue);

    // And the shared library is untouched, which is the other half of the
    // requirement: correcting one car must not corrupt every other.
    expect(lib.tagFor(theirs, 0x1A0), 'brakes');
    expect(lib.inheritedTag(mine, 0x1A0), 'brakes');
  });

  test('clearing an override falls back to the inherited tag', () {
    lib.setTag(mine, 0x1A0, 'brakes', at: TagScope.vehicleType);
    lib.setTag(mine, 0x1A0, 'wrong', at: TagScope.vin);
    lib.setTag(mine, 0x1A0, '  ', at: TagScope.vin);

    expect(lib.isOverride(mine, 0x1A0), isFalse);
    expect(lib.tagFor(mine, 0x1A0), 'brakes');
  });

  test('tags survive a restart', () async {
    lib.setTag(mine, 0x1A0, 'brakes', at: TagScope.vin);
    lib.setTag(mine, 0x2B0, 'left indicator', at: TagScope.vehicleType);
    lib.scope = TagScope.vehicleType;
    await lib.flush();

    final reopened = TagLibrary(storage);
    await reopened.load();

    expect(reopened.tagFor(mine, 0x1A0), 'brakes');
    expect(reopened.tagFor(theirs, 0x2B0), 'left indicator');
    expect(reopened.scope, TagScope.vehicleType);
    // The VIN is remembered too: reading one needs write mode, and the grid is
    // a listen-mode tool that has to work without it.
    expect(reopened.lastVin, mine.vin);
  });

  test('a corrupt file starts empty rather than throwing', () async {
    storage.contents = 'not json at all {{{';
    final broken = TagLibrary(storage);
    await broken.load();

    expect(broken.loaded, isTrue);
    expect(broken.tagFor(mine, 0x1A0), isNull);
    // Deliberately left on disk: somebody can still open it and rescue the
    // names by hand.
    expect(storage.contents, 'not json at all {{{');
  });

  test('an unidentified vehicle simply has no tags', () {
    lib.setTag(null, 0x1A0, 'brakes', at: TagScope.vin);
    expect(lib.tagFor(null, 0x1A0), isNull);
    expect(lib.isOverride(null, 0x1A0), isFalse);
  });

  test('allFor merges both libraries with the same precedence', () {
    lib.setTag(mine, 0x1A0, 'shared', at: TagScope.vehicleType);
    lib.setTag(mine, 0x2B0, 'shared too', at: TagScope.vehicleType);
    lib.setTag(mine, 0x1A0, 'mine', at: TagScope.vin);

    expect(lib.allFor(mine), {0x1A0: 'mine', 0x2B0: 'shared too'});
    expect(lib.allFor(theirs), {0x1A0: 'shared', 0x2B0: 'shared too'});
  });

  /*
     Manual byte classifications, filed beside the names.

     Same two scopes and the same precedence, and per byte rather than per
     identifier: a VIN-scoped correction to one column must not throw away what
     the vehicle-type library knows about the other seven, because on a real bus
     the reason to correct one column is that one module differs, not eight.
  */
  group('manual classifications', () {
    test('are resolved per byte, VIN over vehicle type', () {
      lib.setClass(mine, 0x1A0, 6, ByteClass.counter, at: TagScope.vehicleType);
      lib.setClass(mine, 0x1A0, 7, ByteClass.checksum, at: TagScope.vehicleType);
      lib.setClass(mine, 0x1A0, 7, ByteClass.continuous, at: TagScope.vin);

      expect(lib.classFor(mine, 0x1A0, 6), ByteClass.counter,
          reason: 'inherited from the shared library, untouched');
      expect(lib.classFor(mine, 0x1A0, 7), ByteClass.continuous);
      expect(lib.classFor(theirs, 0x1A0, 7), ByteClass.checksum,
          reason: 'the other car keeps the shared answer');

      expect(lib.isClassOverride(mine, 0x1A0, 7), isTrue);
      expect(lib.isClassOverride(mine, 0x1A0, 6), isFalse);
    });

    test('survive a save and a reload', () async {
      lib.setClass(mine, 0x1A0, 0, ByteClass.constant, at: TagScope.vin);
      lib.setClass(mine, 0x1A0, 6, ByteClass.counter, at: TagScope.vin);
      await lib.flush();

      final reopened = TagLibrary(storage);
      await reopened.load();
      expect(reopened.classFor(mine, 0x1A0, 0), ByteClass.constant);
      expect(reopened.classFor(mine, 0x1A0, 6), ByteClass.counter);
      expect(reopened.classFor(mine, 0x1A0, 3), isNull);
    });

    test('are written by name, so the file stays hand-editable', () async {
      lib.setClass(mine, 0x1A0, 1, ByteClass.enumerated, at: TagScope.vin);
      expect(lib.toJson(), contains('"enumerated"'));
      expect(lib.toJson(), contains('"version": 2'));
    });

    test('clearing one leaves nothing behind', () {
      lib.setClass(mine, 0x1A0, 0, ByteClass.constant, at: TagScope.vin);
      lib.setClass(mine, 0x1A0, 0, null, at: TagScope.vin);

      expect(lib.classFor(mine, 0x1A0, 0), isNull);
      expect(lib.toJson(), isNot(contains('classesByVin')),
          reason: 'a page of empty arrays is not a readable file');
    });

    test('a version 1 file loads without them', () async {
      storage.contents = '{"version":1,"byVin":{"${mine.vin}":{"1A0":"brakes"}}}';
      final old = TagLibrary(storage);
      await old.load();

      expect(old.tagFor(mine, 0x1A0), 'brakes');
      expect(old.classFor(mine, 0x1A0, 0), isNull,
          reason: 'absent is not corrupt — nobody had overridden one yet');
    });

    test('a class name from a later version is dropped, not fatal', () async {
      storage.contents = '{"version":9,"byVin":{"${mine.vin}":{"1A0":"brakes"}},'
          '"classesByVin":{"${mine.vin}":{"1A0":["constant","hyperbolic"]}}}';
      final future = TagLibrary(storage);
      await future.load();

      expect(future.classFor(mine, 0x1A0, 0), ByteClass.constant);
      expect(future.classFor(mine, 0x1A0, 1), isNull);
      expect(future.tagFor(mine, 0x1A0), 'brakes');
    });

    test('an unidentified vehicle simply has no classifications', () {
      lib.setClass(null, 0x1A0, 0, ByteClass.constant, at: TagScope.vin);
      expect(lib.classFor(null, 0x1A0, 0), isNull);
    });
  });
}
