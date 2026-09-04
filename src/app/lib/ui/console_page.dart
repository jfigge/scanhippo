import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../ble/leader_link.dart';
import '../sniffer/tag_library.dart';
import '../theme.dart';
import 'status_badges.dart';
import 'settings_page.dart';
import 'sniffer_page.dart';

/// The board's console, on the phone.
///
/// Same commands, same output, same parser as the USB serial monitor — the
/// firmware tees both pipes into one line reader. That is the point of this
/// first milestone: if a command works here and not over USB, or the reverse,
/// the fault is in the link and nowhere else.
class ConsolePage extends StatefulWidget {
  const ConsolePage({super.key, required this.link, this.tags});

  final LeaderLink link;

  /// The tag library, on the builds that have a sniffer grid to use it.
  final TagLibrary? tags;

  @override
  State<ConsolePage> createState() => _ConsolePageState();
}

class _ConsolePageState extends State<ConsolePage> {
  final TextEditingController _input = TextEditingController();
  final FocusNode _focus = FocusNode();

  /// A bus-mode write is in flight. The board answers out of band and can take
  /// up to three seconds about it, so this both draws the badge's spinner and
  /// swallows a second tap in the meantime — two writes racing would leave the
  /// mode wherever the later verdict happened to land.
  bool _modeBusy = false;

  /// The commands worth a thumb rather than a keyboard. `mon` is deliberately
  /// last: it is the only one that keeps producing output until told to stop.
  static const List<(String, String)> _quick = [
    ('scan', 'Find ECUs'),
    ('live', 'Live data'),
    ('dtc', 'Faults'),
    ('vin', 'VIN'),
    ('power', 'Power'),
    ('mon', 'Monitor'),
  ];

  @override
  void initState() {
    super.initState();
    widget.link.addListener(_onLink);
  }

  void _onLink() {
    if (!mounted) return;
    setState(() {});
    // The board dropped the link: nothing more will arrive, so leave.
    if (widget.link.state == LinkState.idle) Navigator.of(context).maybePop();
  }

  Future<void> _send(String cmd) async {
    if (cmd.trim().isEmpty) return;
    await widget.link.send(cmd);
    _input.clear();
    if (mounted) _focus.requestFocus();
  }

  /// The board has no display, so this line is the only confirmation that an
  /// arm or cancel sequence on the key fob actually registered.
  String _subtitle() {
    final a = widget.link.access;
    final base = 'connected  ·  MTU ${widget.link.mtu}';
    if (!a.known) return base;
    final armed = a.armed ? '  ·  RESET ARMED' : '';
    final mode = a.busModeKnown ? (a.busModeWrite ? '  ·  WRITE' : '  ·  read-only') : '';
    return '$base  ·  ${a.bondsUsed}/${a.maxBonds} paired$mode$armed';
  }

  Future<void> _showSettings() {
    return Navigator.of(context).push(
      MaterialPageRoute<void>(
        builder: (_) => SettingsPage(link: widget.link, tags: widget.tags),
      ),
    );
  }

  /// Flip the board between listening and transmitting, from the badge.
  ///
  /// No confirmation on the way into write mode. The board is the thing that
  /// refuses what it cannot do — and it refuses out loud, with a reason — so a
  /// dialog here would be the app guessing on the silicon's behalf about a
  /// change that is one more tap to undo.
  ///
  /// When there is nothing to toggle this opens Settings instead of doing
  /// nothing. The disabled switch there already explains both reasons in full
  /// sentences, and repeating them in a snackbar would be a second copy to keep
  /// true.
  Future<void> _toggleBusMode() async {
    // Before the fallback, not after it: a second tap on a badge that is
    // already waiting for a verdict should do nothing at all, and a link that
    // drops mid-write would otherwise answer it by pushing Settings.
    if (_modeBusy) return;

    final a = widget.link.access;
    if (!widget.link.isReady || !a.busModeKnown) return _showSettings();

    setState(() => _modeBusy = true);
    final problem = await widget.link.setBusMode(!a.busModeWrite);
    if (!mounted) return;
    setState(() => _modeBusy = false);

    // Nothing to do on success: the badge redraws from the state the board
    // notified, not from the fact that the write was accepted.
    if (problem != null) {
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(content: Text('The board refused: $problem')),
      );
    }
  }

  Future<void> _showAccess() async {
    await showModalBottomSheet<void>(
      context: context,
      showDragHandle: true,
      builder: (ctx) => _AccessSheet(link: widget.link),
    );
  }

  @override
  void dispose() {
    widget.link.removeListener(_onLink);
    _input.dispose();
    _focus.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);
    final lines = widget.link.lines;

    return Scaffold(
      appBar: AppBar(
        title: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(widget.link.device?.platformName ?? 'scanhippo',
                style: const TextStyle(fontSize: 17)),
            Text(
              _subtitle(),
              style: TextStyle(
                fontFamily: kMono,
                fontSize: 11,
                color: widget.link.access.armed ? p.warn : p.muted,
              ),
            ),
          ],
        ),
        actions: [
          if (widget.tags != null)
            IconButton(
              tooltip: 'CAN sniffer',
              icon: const Icon(Icons.grid_on_outlined),
              onPressed: () => Navigator.of(context).push(
                MaterialPageRoute<void>(
                  builder: (_) =>
                      SnifferPage(link: widget.link, tags: widget.tags!),
                ),
              ),
            ),
          IconButton(
            tooltip: 'Settings',
            icon: const Icon(Icons.settings_outlined),
            onPressed: _showSettings,
          ),
          IconButton(
            tooltip: 'Access control',
            icon: Icon(widget.link.access.pairingOpen
                ? Icons.lock_open_outlined
                : Icons.lock_outline),
            onPressed: widget.link.access.known ? _showAccess : null,
          ),
          IconButton(
            tooltip: 'Copy log',
            icon: const Icon(Icons.copy_all_outlined),
            onPressed: lines.isEmpty
                ? null
                : () {
                    Clipboard.setData(ClipboardData(text: lines.join('\n')));
                    ScaffoldMessenger.of(context).showSnackBar(
                      const SnackBar(content: Text('Console copied')),
                    );
                  },
          ),
          IconButton(
            tooltip: 'Clear',
            icon: const Icon(Icons.clear_all),
            onPressed: widget.link.clear,
          ),
          IconButton(
            tooltip: 'Disconnect',
            icon: const Icon(Icons.link_off),
            onPressed: () => widget.link.disconnect(),
          ),
        ],
      ),
      body: Column(
        children: [
          /*
             The two status dots sit in the body's top-right corner rather than
             among the app bar's actions, and the bus-mode one is tappable
             there, which is worth defending: a control outside the row of
             controls is normally a mistake.

             What decides it is that these are read far more often than they are
             pressed. Both are meant to be glanceable and one of them is meant to
             be ignorable — the whole design of the bus-mode badge is to go
             unnoticed until it is loud, which an app bar full of evenly weighted
             icons would undo. The app bar is already four wide; a fifth and
             sixth would be two more things to scan past, and the accessory dot
             is not a control at all and has no business in a button row.

             So: the corner is a status area that one of its two dots also
             accepts a tap on, and Settings stays reachable from the gear for
             anyone who reads it the other way.
          */
          Expanded(
            child: Stack(
              children: [
                Positioned.fill(child: _console(p, lines)),
                Positioned(
                  top: 4,
                  right: 6,
                  child: Column(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      BusModeBadge(
                        link: widget.link,
                        onTap: _toggleBusMode,
                        busy: _modeBusy,
                      ),
                      AccessoryBadge(link: widget.link),
                    ],
                  ),
                ),
              ],
            ),
          ),
          Divider(height: 1, color: p.rule),
          _quickRow(p),
          _inputRow(p),
        ],
      ),
    );
  }

  Widget _console(ScanPalette p, List<String> lines) {
    if (lines.isEmpty) {
      return Center(
        child: Text(
          'Connected. Send a command to begin.',
          style: TextStyle(color: p.muted, fontSize: 14.5),
        ),
      );
    }

    // Reversed, so new output pins to the bottom without a scroll controller
    // chasing it — and so scrolling back through history does not get yanked
    // away every time a monitor line lands.
    return ListView.builder(
      reverse: true,
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
      itemCount: lines.length,
      itemBuilder: (context, i) {
        final line = lines[lines.length - 1 - i];
        return _ConsoleLine(line: line, palette: p);
      },
    );
  }

  Widget _quickRow(ScanPalette p) {
    return SizedBox(
      height: 52,
      child: ListView.separated(
        scrollDirection: Axis.horizontal,
        padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 8),
        itemCount: _quick.length,
        separatorBuilder: (_, _) => const SizedBox(width: 8),
        itemBuilder: (context, i) {
          final (cmd, label) = _quick[i];
          return ActionChip(
            label: Text(label),
            onPressed: () => _send(cmd),
            backgroundColor: p.surface,
            side: BorderSide(color: p.rule),
            labelStyle: TextStyle(color: p.inkSoft, fontSize: 13),
          );
        },
      ),
    );
  }

  Widget _inputRow(ScanPalette p) {
    return SafeArea(
      top: false,
      child: Padding(
        padding: const EdgeInsets.fromLTRB(12, 4, 8, 10),
        child: Row(
          children: [
            Expanded(
              child: TextField(
                controller: _input,
                focusNode: _focus,
                autocorrect: false,
                enableSuggestions: false,
                textInputAction: TextInputAction.send,
                onSubmitted: _send,
                style: TextStyle(fontFamily: kMono, fontSize: 14, color: p.ink),
                decoration: InputDecoration(
                  isDense: true,
                  hintText: 'command  (try: help)',
                  hintStyle: TextStyle(
                      fontFamily: kMono, fontSize: 14, color: p.muted),
                  filled: true,
                  fillColor: p.surface,
                  contentPadding:
                      const EdgeInsets.symmetric(horizontal: 12, vertical: 12),
                  border: OutlineInputBorder(
                    borderRadius: BorderRadius.circular(6),
                    borderSide: BorderSide(color: p.rule),
                  ),
                  enabledBorder: OutlineInputBorder(
                    borderRadius: BorderRadius.circular(6),
                    borderSide: BorderSide(color: p.rule),
                  ),
                ),
              ),
            ),
            IconButton(
              onPressed: () => _send(_input.text),
              icon: Icon(Icons.send, color: p.accent),
            ),
          ],
        ),
      ),
    );
  }
}

/// One console line, coloured by what it is. The firmware already indents
/// responses two spaces and prefixes sent commands with `>`, so the shape of
/// the text carries the structure and this only has to make it visible.
class _ConsoleLine extends StatelessWidget {
  const _ConsoleLine({required this.line, required this.palette});

  final String line;
  final ScanPalette palette;

  @override
  Widget build(BuildContext context) {
    final p = palette;

    Color color = p.inkSoft;
    FontWeight weight = FontWeight.w400;

    if (line.startsWith('>')) {
      color = p.accent;
      weight = FontWeight.w600;
    } else if (line.contains('NOT changed') ||
        line.contains('did not answer') ||
        line.contains('negative:') ||
        line.contains('FAILED') ||
        line.contains('aborted') ||
        line.startsWith('--')) {
      color = p.warn;
    } else if (line.startsWith('  [ECU')) {
      color = p.ink;
      weight = FontWeight.w600;
    }

    return Padding(
      padding: const EdgeInsets.only(bottom: 2),
      child: Text(
        line.isEmpty ? ' ' : line,
        style: TextStyle(
          fontFamily: kMono,
          fontSize: 12.5,
          height: 1.45,
          color: color,
          fontWeight: weight,
        ),
      ),
    );
  }
}


/// Access control, as much of it as a phone can safely drive.
///
/// Deliberately not offered here: erasing every bond. A central that can wipe
/// the board's whole bond table can lock the owner out of a device sealed
/// behind a dash — so forget-one is on the wire and forget-all is not. The ways
/// back in are the recovery pin and the fob sequence, both of which need
/// physical possession of the car.
class _AccessSheet extends StatefulWidget {
  const _AccessSheet({required this.link});

  final LeaderLink link;

  @override
  State<_AccessSheet> createState() => _AccessSheetState();
}

class _AccessSheetState extends State<_AccessSheet> {
  bool _busy = false;

  @override
  void initState() {
    super.initState();
    widget.link.addListener(_onLink);
  }

  void _onLink() {
    if (mounted) setState(() {});
  }

  @override
  void dispose() {
    widget.link.removeListener(_onLink);
    super.dispose();
  }

  Future<void> _run(Future<String?> Function() op) async {
    setState(() => _busy = true);
    final problem = await op();
    if (!mounted) return;
    setState(() => _busy = false);
    ScaffoldMessenger.of(context).showSnackBar(
      SnackBar(content: Text(problem ?? 'Done')),
    );
  }

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);
    final a = widget.link.access;

    return Padding(
      padding: const EdgeInsets.fromLTRB(20, 0, 20, 28),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text('Access control',
              style: Theme.of(context).textTheme.titleMedium),
          const SizedBox(height: 12),
          _row('Paired phones', '${a.bondsUsed} of ${a.maxBonds}', p),
          _row('Pairing', a.pairingOpen ? 'open' : 'closed to new phones', p),
          _row('Reset trigger', a.armed ? 'ARMED' : 'idle', p,
              warn: a.armed),
          if (a.armed)
            Padding(
              padding: const EdgeInsets.only(top: 6),
              child: Text(
                'Five lock presses on the fob, ignition off, cancels it. '
                'Otherwise the next ignition-on erases every paired phone.',
                style: TextStyle(fontSize: 12, color: p.warn),
              ),
            ),
          const SizedBox(height: 18),
          Row(
            children: [
              Expanded(
                child: OutlinedButton(
                  // 2 -> 1 is refused while two phones are paired, rather than
                  // one being evicted behind the user's back. The board says so
                  // and the snackbar repeats it.
                  onPressed: _busy || a.maxBonds == 1
                      ? null
                      : () => _run(() => widget.link.setMaxBonds(1)),
                  child: const Text('Limit to 1'),
                ),
              ),
              const SizedBox(width: 12),
              Expanded(
                child: OutlinedButton(
                  onPressed: _busy || a.maxBonds == 2
                      ? null
                      : () => _run(() => widget.link.setMaxBonds(2)),
                  child: const Text('Allow 2'),
                ),
              ),
            ],
          ),
          const SizedBox(height: 16),
          Text('Forget a paired phone',
              style: TextStyle(color: p.inkSoft, fontSize: 13)),
          const SizedBox(height: 4),
          /*
             By slot, not by name, and the caption says so.

             The board identifies bonds by their position in its own list and
             nothing on the wire says which slot is the phone you are holding —
             a connected peer may be using a rotating address while the bond
             list holds identity addresses, so the two cannot be matched here.
             Labelling one of these "the other phone" would be a guess dressed
             up as a fact.

             Guessing wrong is recoverable: dropping this phone's own bond frees
             a slot, which reopens pairing, and it can pair again. That is worth
             saying too, because otherwise the button reads as dangerous.
          */
          Text(
            'The board lists phones by slot. It cannot tell the app which slot '
            'is this phone — if you pick your own, a slot frees up and you can '
            'simply pair again.',
            style: TextStyle(color: p.muted, fontSize: 12),
          ),
          const SizedBox(height: 8),
          Row(
            children: [
              for (var i = 0; i < a.bondsUsed; i++) ...[
                if (i > 0) const SizedBox(width: 12),
                Expanded(
                  child: OutlinedButton(
                    onPressed: _busy
                        ? null
                        // The generation check is what stops this acting on a
                        // list that reordered between the read and the write.
                        : () => _run(() => widget.link
                            .forgetPeer(i, generation: a.generation)),
                    child: Text('Forget slot $i'),
                  ),
                ),
              ],
              if (a.bondsUsed == 0)
                Text('none paired', style: TextStyle(color: p.muted, fontSize: 13)),
            ],
          ),
        ],
      ),
    );
  }

  Widget _row(String label, String value, ScanPalette p, {bool warn = false}) {
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 3),
      child: Row(
        mainAxisAlignment: MainAxisAlignment.spaceBetween,
        children: [
          Text(label, style: TextStyle(color: p.inkSoft, fontSize: 13)),
          Text(value,
              style: TextStyle(
                fontFamily: kMono,
                fontSize: 13,
                color: warn ? p.warn : p.ink,
              )),
        ],
      ),
    );
  }
}
