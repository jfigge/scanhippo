import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:path_provider/path_provider.dart';

import 'byte_class.dart';
import 'vin.dart';

/// Which library a new tag is filed in.
enum TagScope {
  /// This exact car, by VIN.
  vin,

  /// Every car built to the same pattern — see [VehicleIdentity.typeKey].
  vehicleType,
}

/// Where the library lives. An interface rather than a `File` so the tests can
/// exercise the real load/save paths against memory, and so the one plugin
/// call in this file stays out of everything that does not need it.
abstract class TagStorage {
  Future<String?> read();
  Future<void> write(String contents);
}

/// The on-disk store: one JSON file in the app's support directory.
///
/// A plain file rather than a preferences store because this is a document —
/// somebody will eventually want to copy their tag library between machines,
/// or read it in a text editor to see what they named things, and a plist of
/// flattened keys serves neither.
class FileTagStorage implements TagStorage {
  FileTagStorage(this.file);

  final File file;

  static Future<FileTagStorage> open() async {
    final dir = await getApplicationSupportDirectory();
    return FileTagStorage(File('${dir.path}/tags.json'));
  }

  @override
  Future<String?> read() async {
    try {
      if (!await file.exists()) return null;
      return await file.readAsString();
    } on FileSystemException {
      return null;
    }
  }

  @override
  Future<void> write(String contents) async {
    await file.parent.create(recursive: true);
    // Written whole and renamed into place. A tag library is small and a
    // half-written one is unreadable, so the cost of the temp file is a
    // rounding error against losing the lot to a crash mid-save.
    final tmp = File('${file.path}.tmp');
    await tmp.writeAsString(contents, flush: true);
    await tmp.rename(file.path);
  }
}

/// Names for CAN IDs, per vehicle, remembered between sessions.
///
/// Two libraries, and the precedence between them is the whole design:
///
///   * a tag filed against a **VIN** applies to that one car;
///   * a tag filed against a **vehicle type** applies to every car built to
///     the same pattern;
///   * where both exist, the VIN wins.
///
/// That ordering exists because trim levels differ on the bus. Two 2016
/// Outbacks share almost everything, but the Limited has modules the base car
/// does not, so an ID that means one thing on one of them can mean nothing on
/// the other. Without the override the only way to correct a single car would
/// be to edit — and so corrupt — the library shared with every other.
class TagLibrary extends ChangeNotifier {
  TagLibrary(this._storage);

  final TagStorage _storage;

  /// Where new tags go by default. The user can still file an individual tag
  /// at the other scope; this only picks which one is offered first.
  TagScope _scope = TagScope.vin;
  TagScope get scope => _scope;

  set scope(TagScope value) {
    if (_scope == value) return;
    _scope = value;
    _save();
    notifyListeners();
  }

  /// The last VIN this app saw, from any source.
  ///
  /// Remembered because reading a VIN needs write mode — it is a request on
  /// the bus — and the grid is a listen-mode tool. Plug into the same car
  /// tomorrow, stay passive, and the tags are still there.
  String? _lastVin;
  String? get lastVin => _lastVin;

  set lastVin(String? value) {
    if (_lastVin == value || value == null) return;
    _lastVin = value;
    _save();
    notifyListeners();
  }

  final Map<String, Map<String, String>> _byVin =
      <String, Map<String, String>>{};
  final Map<String, Map<String, String>> _byType =
      <String, Map<String, String>>{};

  /*
     Manual byte classifications, filed at the same two scopes and with the same
     precedence as the tags above.

     Kept beside the tags rather than in a file of their own because they are
     the same kind of knowledge about the same thing: a name and a set of column
     behaviours are both what somebody worked out about one identifier on one
     car, and losing half of that to a stale path would be worse than the one
     extra map costs.

     A null entry in the list means "no override at that byte" -- the classifier
     keeps it. A shorter list than the frame is DLC just means the later bytes
     were never overridden.
  */
  final Map<String, Map<String, List<ByteClass?>>> _classesByVin =
      <String, Map<String, List<ByteClass?>>>{};
  final Map<String, Map<String, List<ByteClass?>>> _classesByType =
      <String, Map<String, List<ByteClass?>>>{};

  bool _loaded = false;
  bool get loaded => _loaded;

  static Future<TagLibrary> open() async {
    final lib = TagLibrary(await FileTagStorage.open());
    await lib.load();
    return lib;
  }

  Future<void> load() async {
    final raw = await _storage.read();
    if (raw != null) {
      try {
        final data = jsonDecode(raw) as Map<String, dynamic>;
        _scope = data['scope'] == 'vehicleType'
            ? TagScope.vehicleType
            : TagScope.vin;
        _lastVin = data['lastVin'] as String?;
        _read(data['byVin'], _byVin);
        _read(data['byType'], _byType);
        // Absent in a version 1 file, which is not an error: it means nobody
        // had overridden a classification before this version existed.
        _readClasses(data['classesByVin'], _classesByVin);
        _readClasses(data['classesByType'], _classesByType);
      } on FormatException {
        // A corrupt file is not worth crashing over, and not worth deleting
        // either: leaving it in place means somebody can still open it and
        // rescue the names by hand.
        debugPrint('scanhippo: tag library is not valid JSON; starting empty');
      }
    }
    _loaded = true;
    notifyListeners();
  }

  static void _read(Object? source, Map<String, Map<String, String>> into) {
    if (source is! Map) return;
    source.forEach((key, value) {
      if (key is! String || value is! Map) return;
      final tags = <String, String>{};
      value.forEach((id, tag) {
        if (id is String && tag is String) tags[id] = tag;
      });
      if (tags.isNotEmpty) into[key] = tags;
    });
  }

  static void _readClasses(
    Object? source,
    Map<String, Map<String, List<ByteClass?>>> into,
  ) {
    if (source is! Map) return;
    source.forEach((key, value) {
      if (key is! String || value is! Map) return;
      final rows = <String, List<ByteClass?>>{};
      value.forEach((id, list) {
        if (id is! String || list is! List) return;
        // A class name this version does not know reads as no override rather
        // than as a failure: a file written by a later build loses one column,
        // not the library.
        final classes = list.map(byteClassFromJson).toList();
        while (classes.isNotEmpty && classes.last == null) {
          classes.removeLast();
        }
        if (classes.isNotEmpty) rows[id] = classes;
      });
      if (rows.isNotEmpty) into[key] = rows;
    });
  }

  /// The tag to show for [id], VIN library first.
  String? tagFor(VehicleIdentity? vehicle, int id) {
    if (vehicle == null) return null;
    final key = _idKey(id);
    return _byVin[vehicle.vin]?[key] ?? _byType[vehicle.typeKey]?[key];
  }

  /// True when this car has its own tag for [id] that differs from — or exists
  /// without — the shared one. Worth marking in the grid: it tells the user
  /// they are looking at a correction rather than at the shared library.
  bool isOverride(VehicleIdentity? vehicle, int id) {
    if (vehicle == null) return false;
    return _byVin[vehicle.vin]?.containsKey(_idKey(id)) ?? false;
  }

  /// The tag inherited from the vehicle-type library, whether or not a VIN
  /// tag is currently masking it.
  String? inheritedTag(VehicleIdentity? vehicle, int id) =>
      vehicle == null ? null : _byType[vehicle.typeKey]?[_idKey(id)];

  void setTag(
    VehicleIdentity? vehicle,
    int id,
    String tag, {
    required TagScope at,
  }) {
    if (vehicle == null) return;
    final key = _idKey(id);
    final trimmed = tag.trim();
    final book = at == TagScope.vin ? _byVin : _byType;
    final bookKey = at == TagScope.vin ? vehicle.vin : vehicle.typeKey;

    if (trimmed.isEmpty) {
      book[bookKey]?.remove(key);
      if (book[bookKey]?.isEmpty ?? false) book.remove(bookKey);
    } else {
      (book[bookKey] ??= <String, String>{})[key] = trimmed;
    }

    _lastVin = vehicle.vin;
    _save();
    notifyListeners();
  }

  /// The manual class for one byte position, VIN library first.
  ///
  /// Resolved per byte rather than per identifier so a VIN-scoped correction to
  /// byte 6 does not silently discard the vehicle-type knowledge about bytes
  /// 0 to 5.
  ByteClass? classFor(VehicleIdentity? vehicle, int id, int index) {
    if (vehicle == null) return null;
    final key = _idKey(id);
    return _at(_classesByVin[vehicle.vin]?[key], index) ??
        _at(_classesByType[vehicle.typeKey]?[key], index);
  }

  /// True when this car has its own class for [index] of [id].
  bool isClassOverride(VehicleIdentity? vehicle, int id, int index) =>
      vehicle != null &&
      _at(_classesByVin[vehicle.vin]?[_idKey(id)], index) != null;

  static ByteClass? _at(List<ByteClass?>? list, int index) =>
      (list != null && index >= 0 && index < list.length) ? list[index] : null;

  void setClass(
    VehicleIdentity? vehicle,
    int id,
    int index,
    ByteClass? c, {
    required TagScope at,
  }) {
    if (vehicle == null || index < 0 || index > 7) return;
    final key = _idKey(id);
    final book = at == TagScope.vin ? _classesByVin : _classesByType;
    final bookKey = at == TagScope.vin ? vehicle.vin : vehicle.typeKey;

    final rows = book[bookKey] ??= <String, List<ByteClass?>>{};
    final list = rows[key] ??= <ByteClass?>[];
    while (list.length <= index) {
      list.add(null);
    }
    list[index] = c;
    while (list.isNotEmpty && list.last == null) {
      list.removeLast();
    }

    // An identifier with no overrides left leaves no trace behind: the file is
    // meant to be readable, and a page of empty arrays is not.
    if (list.isEmpty) rows.remove(key);
    if (rows.isEmpty) book.remove(bookKey);

    _lastVin = vehicle.vin;
    _save();
    notifyListeners();
  }

  /// Every tag that applies to this vehicle, by ID, with the same precedence
  /// [tagFor] uses. Used by the settings screen to show what a car has.
  Map<int, String> allFor(VehicleIdentity? vehicle) {
    if (vehicle == null) return const <int, String>{};
    final out = <int, String>{};
    _byType[vehicle.typeKey]?.forEach((k, v) {
      final id = int.tryParse(k, radix: 16);
      if (id != null) out[id] = v;
    });
    _byVin[vehicle.vin]?.forEach((k, v) {
      final id = int.tryParse(k, radix: 16);
      if (id != null) out[id] = v;
    });
    return out;
  }

  // Hex, upper case, no padding beyond three digits — the same shape the grid
  // shows and the firmware sends, so a hand-edited file lines up with both.
  static String _idKey(int id) => id <= 0x7FF
      ? id.toRadixString(16).toUpperCase().padLeft(3, '0')
      : id.toRadixString(16).toUpperCase().padLeft(8, '0');

  String toJson() =>
      const JsonEncoder.withIndent('  ').convert(<String, dynamic>{
        'version': 2,
        'scope': _scope == TagScope.vehicleType ? 'vehicleType' : 'vin',
        if (_lastVin != null) 'lastVin': _lastVin,
        'byVin': _byVin,
        'byType': _byType,
        if (_classesByVin.isNotEmpty) 'classesByVin': _encode(_classesByVin),
        if (_classesByType.isNotEmpty) 'classesByType': _encode(_classesByType),
      });

  /// Class names spelled out, so the file stays something a person can open and
  /// correct by hand. An index would make that guesswork.
  static Map<String, Map<String, List<String?>>> _encode(
    Map<String, Map<String, List<ByteClass?>>> book,
  ) => book.map(
    (k, rows) => MapEntry(
      k,
      rows.map(
        (id, list) => MapEntry(
          id,
          list.map((c) => c == null ? null : byteClassToJson(c)).toList(),
        ),
      ),
    ),
  );

  /*
     Saves are coalesced.

     Typing a tag fires a change per keystroke on some paths, and this is a
     rename-into-place write. A short debounce turns a burst into one write
     without any of the edits being lost, because the timer always writes the
     *current* state rather than a queued snapshot.
  */
  Timer? _pending;

  void _save() {
    _pending?.cancel();
    _pending = Timer(const Duration(milliseconds: 300), flush);
  }

  Future<void> flush() async {
    _pending?.cancel();
    _pending = null;
    await _storage.write(toJson());
  }

  @override
  void dispose() {
    _pending?.cancel();
    super.dispose();
  }
}
