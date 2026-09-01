// The tag library: two scopes, and the precedence between them.
//
// Run against an in-memory store rather than a file, which is the reason
// TagStorage is an interface — these exercise the real load and save paths
// without a plugin, so the JSON that ships is the JSON that is tested.
import 'package:flutter_test/flutter_test.dart';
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
}
