import 'package:flutter/material.dart';

import '../ble/leader_link.dart';
import '../theme.dart';

/// The two status dots stacked in the top right of the main screen, no labels.
///
/// They share [_StatusDot] rather than each drawing their own circle, because
/// the weighting is the design and it has to be the same weighting in both. An
/// indicator drawn with equal weight in every state is one nobody reads, so the
/// loud state gets opacity, a ground and a heavier border, and the quiet state
/// gets none of the three. Two files' worth of that would drift.
///
/// What the pair says together is worth more than either alone. The board
/// cannot park while a phone is connected, and only parking forces listen-only
/// — so a bolt above a dimmed accessory dot is a real and reachable state: the
/// car is off, and the board is still allowed to transmit because this app is
/// what is holding it awake.

/// The circle both badges are drawn in.
///
/// [loud] carries the whole visual difference: it is the state that should
/// catch an eye that was not looking for it.
class _StatusDot extends StatelessWidget {
  const _StatusDot({
    required this.icon,
    required this.colour,
    required this.loud,
    required this.opacity,
    required this.tip,
    this.onTap,
    this.busy = false,
  });

  final IconData icon;
  final Color colour;
  final bool loud;
  final double opacity;
  final String tip;
  final VoidCallback? onTap;
  final bool busy;

  @override
  Widget build(BuildContext context) {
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
                  color: loud ? colour.withValues(alpha: 0.16) : Colors.transparent,
                  border: Border.all(
                    color: colour.withValues(alpha: loud ? 0.9 : 0.45),
                    width: loud ? 1.4 : 1,
                  ),
                ),
                child: busy
                    ? Padding(
                        padding: const EdgeInsets.all(5),
                        child: CircularProgressIndicator(
                          strokeWidth: 1.6,
                          color: colour,
                        ),
                      )
                    : Icon(icon, size: 15, color: colour),
              ),
            ),
          ),
        ),
      ),
    );
  }
}

/// The bus-mode indicator, and the control that changes it.
///
/// Two states, weighted deliberately unevenly.
///
///   listen-only  low opacity, muted ink, an outline. It is the safe state and
///                the state the board is in almost all the time, so it sits
///                behind whatever the screen is actually for.
///   write        opaque, warn-coloured, filled. The board can put frames on a
///                live vehicle bus, and that is worth an eye landing on it.
///
/// A third state exists and is not a bug — firmware from before the bus mode
/// reports nothing, and a question mark is the honest answer. Drawing the safe
/// icon there would be claiming something the board never said.
///
/// A tap flips the mode. It reads as a status light and behaves as a switch,
/// which is a real tension and the reason the tooltip says what a tap will do
/// rather than only what the state is: the alternative was a trip to Settings
/// and back for the one thing most likely to be changed while standing at a
/// car, with the gear icon in the app bar going to the same place anyway.
///
/// Nothing here changes on tap. The badge draws [AccessState.busModeWrite] and
/// only that, so what a tap produces is a request — and the icon moves when the
/// board says it moved, or does not move at all when the board refuses.
class BusModeBadge extends StatelessWidget {
  const BusModeBadge({
    super.key,
    required this.link,
    this.onTap,
    this.busy = false,
  });

  final LeaderLink link;
  final VoidCallback? onTap;

  /// A control write is in flight. The board's verdict arrives out of band and
  /// can take up to three seconds, and a badge that sat inert through that
  /// would read as a tap that missed.
  final bool busy;

  @override
  Widget build(BuildContext context) {
    final p = ScanPalette.of(context);
    final a = link.access;
    final live = link.isReady && a.busModeKnown;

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
          live
              ? 'Read-only: the board is listening and transmits nothing.\n'
                  'Tap to allow it to transmit.'
              : 'Read-only: the board is listening and transmits nothing',
        ),
      (true, true) => (
          Icons.bolt,
          p.warn,
          0.95,
          'Write mode: the board can transmit on the bus.\n'
              'Tap to go back to listening.',
        ),
    };

    return _StatusDot(
      icon: icon,
      colour: colour,
      loud: a.busModeKnown && a.busModeWrite,
      opacity: opacity,
      tip: busy ? 'Waiting for the board' : tip,
      onTap: onTap,
      busy: busy,
    );
  }
}

/// Whether the car's accessory line is live.
///
/// Green, because the palette already spends green on healthy and this is the
/// normal condition of a car being worked on. Full weight when the accessories
/// are on and a muted, translucent outline when they are not — the same
/// asymmetry as the badge above, and pointing the same way, so the corner as a
/// whole gets quieter as the car goes to sleep.
///
/// Drawn only when the board actually reports the line. There is no question
/// mark and no third colour: firmware without the ninth state byte gets no icon
/// at all, which is a smaller lie than a green dot that was never asked for and
/// a smaller design than a glyph that disappears the moment the board is
/// reflashed.
class AccessoryBadge extends StatelessWidget {
  const AccessoryBadge({super.key, required this.link});

  final LeaderLink link;

  @override
  Widget build(BuildContext context) {
    final a = link.access;
    if (!a.accessoryKnown) return const SizedBox.shrink();

    final p = ScanPalette.of(context);

    // Not tappable, and that is not an omission: an app cannot switch a car on.
    // A tap target here would only teach the corner that dots do something.
    return _StatusDot(
      icon: a.accessoryOn ? Icons.power_outlined : Icons.power_off_outlined,
      colour: p.accent,
      loud: a.accessoryOn,
      opacity: a.accessoryOn ? 0.95 : 0.34,
      tip: a.accessoryOn
          ? 'The car\'s accessory line is live'
          : 'The car\'s accessory line is off',
    );
  }
}
