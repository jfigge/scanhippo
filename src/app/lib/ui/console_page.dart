import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../ble/leader_link.dart';
import '../theme.dart';

/// The board's console, on the phone.
///
/// Same commands, same output, same parser as the USB serial monitor — the
/// firmware tees both pipes into one line reader. That is the point of this
/// first milestone: if a command works here and not over USB, or the reverse,
/// the fault is in the link and nowhere else.
class ConsolePage extends StatefulWidget {
  const ConsolePage({super.key, required this.link});

  final LeaderLink link;

  @override
  State<ConsolePage> createState() => _ConsolePageState();
}

class _ConsolePageState extends State<ConsolePage> {
  final TextEditingController _input = TextEditingController();
  final FocusNode _focus = FocusNode();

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
              'connected  ·  MTU ${widget.link.mtu}',
              style: TextStyle(fontFamily: kMono, fontSize: 11, color: p.muted),
            ),
          ],
        ),
        actions: [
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
          Expanded(child: _console(p, lines)),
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
