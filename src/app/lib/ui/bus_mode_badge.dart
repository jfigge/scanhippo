import 'package:flutter/material.dart';

import '../ble/leader_link.dart';
import '../theme.dart';

/// The bus-mode indicator: top right of the main screen, no label.
///
/// Two states, weighted deliberately unevenly.
///
///   listen-only  low opacity, muted ink, an outline. It is the safe state and
///                the state the board is in almost all the time, so it sits
///                behind whatever the screen is actually for.
///   write        opaque, warn-coloured, filled. The board can put frames on a
///                live vehicle bus, and that is worth an eye landing on it.
///
/// The asymmetry is the point: an indicator drawn with equal weight in both
/// states is one nobody reads, and the state that matters is the riskier one.
///
/// A third state exists and is not a bug — firmware from before the bus mode
/// reports nothing, and a question mark is the honest answer. Drawing the safe
/// icon there would be claiming something the board never said.
class BusModeBadge extends StatelessWidget {
  const BusModeBadge({super.key, required this.link, this.onTap});

  final LeaderLink link;
  final VoidCallback? onTap;

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);
    final a = link.access;

    final (IconData icon, Color colour, double opacity, String tip) = switch ((
      a.busModeKnown,
      a.busModeWrite,
    )) {
      (false, _) => (
          Icons.help_outline,
          p.muted,
          0.35,
          'This board does not report a bus mode',
        ),
      (true, false) => (
          Icons.visibility_outlined,
          p.muted,
          0.34,
          'Read-only: the board is listening and transmits nothing',
        ),
      (true, true) => (
          Icons.bolt,
          p.warn,
          0.95,
          'Write mode: the board can transmit on the bus',
        ),
    };

    final write = a.busModeKnown && a.busModeWrite;

    return Semantics(
      button: onTap != null,
      label: tip,
      child: Tooltip(
        message: tip,
        child: InkResponse(
          onTap: onTap,
          radius: 22,
          child: Padding(
            padding: const EdgeInsets.all(6),
            child: Opacity(
              opacity: opacity,
              child: Container(
                width: 26,
                height: 26,
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  // Only the loud state gets a ground of its own. In the quiet
                  // one the icon floats on whatever is behind it, which is what
                  // keeps it from reading as a control.
                  color: write ? colour.withValues(alpha: 0.16) : Colors.transparent,
                  border: Border.all(
                    color: colour.withValues(alpha: write ? 0.9 : 0.45),
                    width: write ? 1.4 : 1,
                  ),
                ),
                child: Icon(icon, size: 15, color: colour),
              ),
            ),
          ),
        ),
      ),
    );
  }
}
