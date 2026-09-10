# Mac app (CAN sniffer view) — add capture and replay

## Context

The leader node forwards every frame it sees over BLE to the Mac app. The
sniffer view already renders these live: one row per CAN ID, per-byte
columns, a tag column, and a "Hide changing messages" toggle. Today the
traffic is synthetic — follower node 1 generates ~50 message types at
varying rates and randomness. There is no VIN on the bench, so the header
shows "no VIN".

This feature is entirely app-side. It is Mac-only; the frame volume is
already too high for the phone app.

**Replay NEVER transmits to the CAN bus.** It drives the sniffer view only.
There is no path from replay back to the leader, and no write mode is
involved anywhere in this feature.

## Capture

- A capture control on the sniffer view: start/stop recording of the
  incoming frame stream.
- On stop, open a save dialogue with the filename pre-filled as
  `<VIN>-<timestamp>`, or `unknown-<timestamp>` when no VIN has been read.
  The user can edit the name freely before saving.
- Record every frame as it arrives, **not** a deduped snapshot of the
  table. The point is to reproduce the traffic pattern, including repeats
  of the same ID.
- Each record starts with a delta timestamp: milliseconds elapsed since
  the first frame of the capture.
- Store the VIN (or its absence) and the capture start wall-clock time in
  a commented preamble, so a file opened months later still says what
  vehicle and when.

## Replay

- A replay control: pick a saved capture file and play it into the sniffer
  view.
- Playback is time-shifted by delta. The frame at delta 0 fires the moment
  playback starts; every subsequent frame fires at `playback_start + its
  delta`. A capture made at noon Monday, played back at 5pm Tuesday,
  reproduces the same relative timing.
- The view behaves exactly as it does live — same row aggregation, same
  tag column, same "Hide changing messages" behaviour.
- Playback needs a scrubber: play, pause, and seek.
- **Seek is implemented by replaying from the beginning** and fast-forwarding
  internally to the target position. Do not build a snapshot index. This is
  a just-in-case feature, not one expected to see heavy use, and the simple
  implementation is the right one until something proves otherwise.
- Make it unmistakable in the UI when the view is showing replayed data
  rather than live traffic. This is the one thing that must never be
  ambiguous.

## File format — CSV, decided

Plain CSV, chosen for one reason: a human can open it in anything and read
it straight down the column. Do not propose JSONL or a binary format.

- A header row naming the columns. It costs one line and makes the file
  self-describing.
- Columns: `delta_ms`, `can_id`, `data`
- `delta_ms` is decimal — it is a duration and gets read as a number.
- `can_id` and every data byte are **hex, uppercase, no `0x` prefix**, so
  the file reads the same as the sniffer view. IDs three digits wide
  (`0A0`, `120`), bytes two (`F6`, `25`).
- `data` is a single quoted column of space-separated hex bytes:
  `"F6 C7 25 08 2D A6 A7 EE"`. One column, not eight — variable-length
  frames stay tidy, and a DLC-3 frame does not leave five empty columns
  behind it.
- Above the header row, a commented preamble carrying the VIN (or
  `unknown`) and the capture start wall-clock time.

File size is not a constraint. Do not add rotation, compression, or a cap.

## Before coding

Propose the exact preamble and show half a dozen example lines of a real
capture in this format, then wait for sign-off before editing.
