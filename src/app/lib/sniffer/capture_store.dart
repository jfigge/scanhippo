import 'dart:io';

import 'package:file_selector/file_selector.dart';

import 'capture.dart';

/// Where a capture is written and read from.
///
/// An interface for the same reason `TagStorage` is one: the implementation
/// below reaches a platform plugin, and none of the logic worth testing —
/// what the file says, what replay does with it — should need a running macOS
/// panel to exercise.
abstract class CaptureStore {
  /// Puts a capture on disk, returning where it went, or null if the user
  /// changed their mind. [suggestedName] is a starting point they may edit.
  Future<String?> save(CaptureFile capture, {required String suggestedName});

  /// Reads a capture back, or null if the user cancelled.
  Future<CaptureFile?> open();
}

/// The real one: the system's save and open panels.
///
/// The panel is not a nicety on a sandboxed build — it is the mechanism. The
/// app has no rights to the file system outside its container, and it is the
/// user's choice in the panel that hands it the grant for one file. There is
/// no version of this that writes to a path assembled in code.
class FileCaptureStore implements CaptureStore {
  const FileCaptureStore();

  /// Named for what a reader gets, not for the encoding: this file is CSV so
  /// that a spreadsheet or a text editor can open it, and the panel should say
  /// so in those terms.
  static const XTypeGroup _csv = XTypeGroup(
    label: 'CAN capture (CSV)',
    extensions: <String>['csv'],
    uniformTypeIdentifiers: <String>['public.comma-separated-values-text'],
  );

  @override
  Future<String?> save(
    CaptureFile capture, {
    required String suggestedName,
  }) async {
    final location = await getSaveLocation(
      suggestedName: suggestedName,
      acceptedTypeGroups: const <XTypeGroup>[_csv],
    );
    if (location == null) return null;

    // Written whole rather than streamed. A capture is text measured in
    // hundreds of kilobytes at worst, and the panel has already granted this
    // one path — a temp-file-and-rename dance would need a grant for the temp
    // path too, which the sandbox does not give.
    final file = File(location.path);
    await file.writeAsString(capture.encode(), flush: true);
    return location.path;
  }

  @override
  Future<CaptureFile?> open() async {
    final picked = await openFile(
      acceptedTypeGroups: const <XTypeGroup>[_csv],
    );
    if (picked == null) return null;
    final text = await picked.readAsString();
    return CaptureFile.parse(text, name: picked.name);
  }
}
