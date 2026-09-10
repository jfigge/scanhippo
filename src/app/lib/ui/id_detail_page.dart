import 'package:flutter/material.dart';

import '../ble/leader_link.dart';
import '../sniffer/byte_class.dart';
import '../sniffer/frame_table.dart';
import '../sniffer/sniff_event.dart';
import '../sniffer/tag_library.dart';
import '../sniffer/vin.dart';
import '../theme.dart';

/// One CAN identifier, at length.
///
/// The grid answers "which identifier answered the pedal". This answers the
/// next question, which is "what is actually in it": every distinct payload the
/// identifier has been seen holding, one row each, newest first, with the
/// per-byte classification over each column and a way to correct it.
///
/// Two things here are not available on the grid.
///
/// THE CLASSIFICATION IS EDITABLE. A dropdown per column, because six samples
/// of a byte is a weaker argument than somebody who can see the car. An
/// override is sticky — the classifier will not quietly take it back as more
/// frames arrive — and is marked as manual so nobody later mistakes a decision
/// for an inference.
///
/// THE HISTORY IS NOT AGED OUT. The grid drops a payload state that has not
/// recurred inside its retention window, because the grid is a picture of what
/// the bus is doing now. This is where somebody comes to study an identifier,
/// and a table that quietly forgot what it showed them a minute ago would be
/// worse than no table. States the grid has dropped are shown greyed instead.
class IdDetailPage extends StatefulWidget {
  const IdDetailPage({
    super.key,
    required this.table,
    required this.id,
    required this.link,
    required this.tags,
  });

  final FrameTable table;
  final int id;
  final LeaderLink link;
  final TagLibrary tags;

  @override
  State<IdDetailPage> createState() => _IdDetailPageState();
}

class _IdDetailPageState extends State<IdDetailPage> {
  @override
  void initState() {
    super.initState();
    widget.table.addListener(_onModel);
    widget.tags.addListener(_onModel);
    widget.link.addListener(_onModel);
  }

  @override
  void dispose() {
    widget.table.removeListener(_onModel);
    widget.tags.removeListener(_onModel);
    widget.link.removeListener(_onModel);
    super.dispose();
  }

  void _onModel() {
    if (mounted) setState(() {});
  }

  VehicleIdentity? get _vehicle =>
      decodeVin(widget.link.vin ?? widget.tags.lastVin);

  static const double _timeWidth = 96;
  static const double _hitsWidth = 52;
  static const double _byteWidth = 58;

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);
    final channel = widget.table.channel(widget.id);
    final tag = widget.tags.tagFor(_vehicle, widget.id);

    return Scaffold(
      appBar: AppBar(
        title: Row(
          children: [
            Text(canIdLabel(widget.id), style: const TextStyle(fontFamily: kMono)),
            const SizedBox(width: 12),
            Flexible(
              child: Text(
                tag ?? 'untagged',
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: 15,
                  fontWeight: FontWeight.w400,
                  color: tag == null ? p.muted : null,
                ),
              ),
            ),
          ],
        ),
        actions: [
          TextButton.icon(
            onPressed: _editTag,
            icon: const Icon(Icons.label_outline, size: 16),
            label: const Text('Name'),
          ),
          const SizedBox(width: 8),
        ],
      ),
      body: channel == null
          ? Center(
              child: Text(
                'Nothing has arrived for this identifier.',
                style: TextStyle(color: p.muted, fontSize: 14),
              ),
            )
          : _content(p, channel),
    );
  }

  Widget _content(ScanPalette p, IdChannel channel) {
    final history = widget.table.historyFor(widget.id);
    final now = DateTime.now();

    return Column(
      children: [
        _summary(p, channel),
        Divider(height: 1, color: p.rule),
        _classRow(p, channel),
        Divider(height: 1, color: p.rule),
        _historyHeader(p, channel),
        Divider(height: 1, color: p.rule),
        Expanded(
          child: ListView.builder(
            itemCount: history.length,
            itemBuilder: (context, i) => _historyRow(
              p,
              channel,
              history[i],
              // The next row down is the next older state, so a byte that
              // differs from it is a byte that moved between them. Reading the
              // table as a diff is most of what it is for.
              i + 1 < history.length ? history[i + 1] : null,
              now,
              i.isOdd,
            ),
          ),
        ),
      ],
    );
  }

  Widget _summary(ScanPalette p, IdChannel channel) {
    final bits = <String>[
      '${channel.updates} frame${channel.updates == 1 ? '' : 's'}',
      '${channel.states.length} distinct payload'
          '${channel.states.length == 1 ? '' : 's'}',
      '${channel.width} byte${channel.width == 1 ? '' : 's'} wide',
    ];
    return Container(
      width: double.infinity,
      color: p.surfaceAlt,
      padding: const EdgeInsets.fromLTRB(14, 8, 14, 8),
      child: Text(
        bits.join('   ·   '),
        style: TextStyle(fontFamily: kMono, fontSize: 11.5, color: p.muted),
      ),
    );
  }

  /// The classification over each byte column, as a dropdown.
  Widget _classRow(ScanPalette p, IdChannel channel) {
    return Container(
      color: p.surface,
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 4),
      child: Row(
        children: [
          SizedBox(
            width: _timeWidth + _hitsWidth,
            child: Text(
              'BEHAVIOUR',
              style: TextStyle(
                fontFamily: kMono,
                fontSize: 10.5,
                letterSpacing: 0.8,
                fontWeight: FontWeight.w700,
                color: p.muted,
              ),
            ),
          ),
          for (var i = 0; i < channel.width; i++)
            SizedBox(width: _byteWidth, child: _classPicker(p, channel, i)),
        ],
      ),
    );
  }

  Widget _classPicker(ScanPalette p, IdChannel channel, int index) {
    final stats = channel.stats[index];
    final effective = stats.effective;
    final manual = stats.isManual;

    return Tooltip(
      message: manual
          ? 'Set by hand to ${effective.label}.\n'
                'The classifier reads it as ${stats.inferred.label} and will not '
                'take this back.\nChoose Auto to hand it back to the evidence.'
          : '${effective.label} — ${effective.explanation}',
      child: DropdownButton<ByteClass?>(
        value: manual ? effective : null,
        isDense: true,
        isExpanded: true,
        underline: const SizedBox.shrink(),
        icon: const SizedBox.shrink(),
        // The button itself has room for a letter and a pin, no more. The full
        // names live in the menu, where there is space for them.
        selectedItemBuilder: (_) => <Widget>[
          for (var k = 0; k < selectableClasses.length + 1; k++)
            _classChip(p, effective, manual),
        ],
        items: <DropdownMenuItem<ByteClass?>>[
          DropdownMenuItem<ByteClass?>(
            value: null,
            child: Text(
              'Auto — ${stats.inferred.label}',
              style: const TextStyle(fontSize: 12.5),
            ),
          ),
          for (final c in selectableClasses)
            DropdownMenuItem<ByteClass?>(
              value: c,
              child: Text(
                '${c.initial}  ${c.label}',
                style: const TextStyle(fontSize: 12.5),
              ),
            ),
        ],
        onChanged: (c) => _setClass(index, c),
      ),
    );
  }

  Widget _classChip(ScanPalette p, ByteClass effective, bool manual) {
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Text(
          effective.initial,
          style: TextStyle(
            fontFamily: kMono,
            fontSize: 13,
            fontWeight: manual ? FontWeight.w800 : FontWeight.w500,
            color: manual ? p.warn : p.inkSoft,
          ),
        ),
        if (manual) ...[
          const SizedBox(width: 3),
          Icon(Icons.push_pin, size: 10, color: p.warn),
        ],
      ],
    );
  }

  /*
     Setting a class writes it in two places, and both are needed.

     The table is the session's truth and takes effect immediately.  The tag
     library is where it survives to next time, filed against the vehicle -- and
     that half only happens when there is a vehicle to file it against.  With no
     VIN the override still works for as long as the screen is open, which is
     the whole of a bench session, and the toast says so rather than letting the
     user believe it was saved.
  */
  void _setClass(int index, ByteClass? c) {
    widget.table.setOverride(widget.id, index, c);

    final vehicle = _vehicle;
    if (vehicle == null) {
      ScaffoldMessenger.of(context)
        ..hideCurrentSnackBar()
        ..showSnackBar(
          const SnackBar(
            content: Text(
              'Kept for this session. Set a VIN in Settings to save '
              'classifications against the car.',
            ),
          ),
        );
      return;
    }
    widget.tags.setClass(vehicle, widget.id, index, c, at: widget.tags.scope);
  }

  Widget _historyHeader(ScanPalette p, IdChannel channel) {
    Widget head(String s) => Text(
      s,
      style: TextStyle(
        fontFamily: kMono,
        fontSize: 10.5,
        letterSpacing: 0.8,
        fontWeight: FontWeight.w700,
        color: p.muted,
      ),
    );

    return Container(
      color: p.surfaceAlt,
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 6),
      child: Row(
        children: [
          SizedBox(width: _timeWidth, child: head('LAST SEEN')),
          SizedBox(width: _hitsWidth, child: head('HITS')),
          for (var i = 0; i < channel.width; i++)
            SizedBox(
              width: _byteWidth,
              child: Center(child: head('$i')),
            ),
        ],
      ),
    );
  }

  Widget _historyRow(
    ScanPalette p,
    IdChannel channel,
    PayloadState state,
    PayloadState? older,
    DateTime now,
    bool striped,
  ) {
    final age = now.difference(state.lastSeen);
    // Whether the grid is still showing this state. Greyed rather than dropped:
    // this view exists to remember what the grid has moved on from.
    final stale = !state.pinned && age > kStateRetention;

    return Container(
      color: striped ? p.surface : Colors.transparent,
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 4),
      child: Row(
        children: [
          SizedBox(
            width: _timeWidth,
            child: Row(
              children: [
                if (state.pinned)
                  Padding(
                    padding: const EdgeInsets.only(right: 4),
                    child: Tooltip(
                      message:
                          'A byte broke its own pattern here. Kept for '
                          'good — this is the row the filters must never drain '
                          'away.',
                      child: Icon(Icons.push_pin, size: 11, color: p.warn),
                    ),
                  ),
                Text(
                  _age(age),
                  style: TextStyle(
                    fontFamily: kMono,
                    fontSize: 12,
                    color: stale ? p.rule : p.muted,
                  ),
                ),
              ],
            ),
          ),
          SizedBox(
            width: _hitsWidth,
            child: Text(
              '${state.hits}',
              style: TextStyle(
                fontFamily: kMono,
                fontSize: 12,
                color: stale ? p.rule : p.muted,
              ),
            ),
          ),
          for (var i = 0; i < channel.width; i++)
            SizedBox(
              width: _byteWidth,
              child: _byteCell(p, state, older, i, stale),
            ),
        ],
      ),
    );
  }

  Widget _byteCell(
    ScanPalette p,
    PayloadState state,
    PayloadState? older,
    int index,
    bool stale,
  ) {
    if (index >= state.bytes.length) {
      return Center(
        child: Text(
          '·',
          style: TextStyle(fontFamily: kMono, color: p.rule),
        ),
      );
    }

    final v = state.bytes[index];
    final moved =
        older == null || index >= older.bytes.length || older.bytes[index] != v;
    final violated = state.violating.contains(index);

    return Container(
      margin: const EdgeInsets.symmetric(horizontal: 1),
      padding: const EdgeInsets.symmetric(vertical: 2),
      decoration: BoxDecoration(
        color: violated
            ? p.warn.withValues(alpha: 0.30)
            : moved && !stale
            ? p.accent.withValues(alpha: 0.16)
            : null,
        borderRadius: BorderRadius.circular(3),
      ),
      child: Center(
        child: Text(
          v.toRadixString(16).toUpperCase().padLeft(2, '0'),
          style: TextStyle(
            fontFamily: kMono,
            fontSize: 13,
            color: stale ? p.muted : p.ink,
            fontWeight: moved ? FontWeight.w700 : FontWeight.w400,
          ),
        ),
      ),
    );
  }

  static String _age(Duration d) {
    if (d.inSeconds < 1) return '${d.inMilliseconds} ms';
    if (d.inSeconds < 90) return '${d.inSeconds} s';
    if (d.inMinutes < 90) return '${d.inMinutes} min';
    return '${d.inHours} h';
  }

  /*
     Naming an identifier.

     Moved here from the grid when the grid row stopped being one-per-identifier
     -- with several rows sharing an identifier, a tap on any of them opening a
     rename dialog for all of them was no longer honest about what it was
     editing.  The identifier has one page, and this is it.
  */
  Future<void> _editTag() async {
    final vehicle = _vehicle;
    if (vehicle == null) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(
          content: Text(
            'Tags are saved against a vehicle. Set a VIN in Settings first — '
            'read it from the car, or type it in.',
          ),
        ),
      );
      return;
    }

    final existing = widget.tags.tagFor(vehicle, widget.id) ?? '';
    final inherited = widget.tags.inheritedTag(vehicle, widget.id);
    final controller = TextEditingController(text: existing);
    var scope = widget.tags.scope;

    final saved = await showDialog<bool>(
      context: context,
      builder: (ctx) => StatefulBuilder(
        builder: (ctx, setLocal) => AlertDialog(
          title: Text('Tag ${canIdLabel(widget.id)}'),
          content: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              TextField(
                controller: controller,
                autofocus: true,
                decoration: const InputDecoration(
                  hintText: 'brakes, left indicator, …',
                ),
                onSubmitted: (_) => Navigator.of(ctx).pop(true),
              ),
              const SizedBox(height: 16),
              // Both scopes are always offered, whatever the setting says.
              // The setting picks the default; being able to correct one car
              // without editing the shared library is the point of having two.
              RadioGroup<TagScope>(
                groupValue: scope,
                onChanged: (v) => setLocal(() => scope = v ?? scope),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    RadioListTile<TagScope>(
                      dense: true,
                      contentPadding: EdgeInsets.zero,
                      value: TagScope.vin,
                      title: const Text('Just this car'),
                      subtitle: Text(
                        vehicle.vin,
                        style: const TextStyle(fontFamily: kMono, fontSize: 11),
                      ),
                    ),
                    RadioListTile<TagScope>(
                      dense: true,
                      contentPadding: EdgeInsets.zero,
                      value: TagScope.vehicleType,
                      title: const Text('Every car of this type'),
                      subtitle: Text(
                        vehicle.typeKey,
                        style: const TextStyle(fontFamily: kMono, fontSize: 11),
                      ),
                    ),
                  ],
                ),
              ),
              if (inherited != null && scope == TagScope.vin)
                Padding(
                  padding: const EdgeInsets.only(top: 8),
                  child: Text(
                    'Overrides the shared tag "$inherited", which stays as it '
                    'is for every other car.',
                    style: const TextStyle(fontSize: 11.5),
                  ),
                ),
            ],
          ),
          actions: [
            TextButton(
              onPressed: () => Navigator.of(ctx).pop(false),
              child: const Text('Cancel'),
            ),
            FilledButton(
              onPressed: () => Navigator.of(ctx).pop(true),
              child: const Text('Save'),
            ),
          ],
        ),
      ),
    );

    final text = controller.text;
    controller.dispose();
    if (saved != true) return;
    widget.tags.setTag(vehicle, widget.id, text, at: scope);
  }
}
