# Mac app (CAN sniffer view) — per-byte classification and class filters

## Context

The sniffer view currently has a single "Hide changing messages" toggle.
It is too blunt. On a real bus most IDs change constantly, so the toggle
hides nearly everything — including the frames we most want to find.

The specific failure: a lock-state heartbeat that repeats every few
seconds carries a payload that barely moves plus a sequence counter that
increments every message. The counter alone makes the whole ID look
"changing", so it gets hidden — and then pressing unlock on the fob
changes a byte we can no longer see.

The fix is to stop asking whether a message is changing and start asking
**how each byte behaves**, then let the user hide behaviours rather than
messages.

This is entirely app-side and Mac-only.

## Per-byte classification

Classify each byte position of each CAN ID independently. Do NOT classify
an ID as a whole — a single frame routinely carries a constant, a counter
and a flag in different bytes at once, and that mixed case is exactly the
heartbeat we are hunting.

Within a single byte the tests cascade, first match wins:

- **constant** — one distinct value ever seen.
- **binary** — exactly two distinct values.
- **enumerated** — a small number of distinct values, roughly three to
  eight. A gear position, a door state, a mode.
- **counter** — increments by one between consecutive messages, wrapping
  at its width. Test this before checksum: a wrapping counter differenced
  naively looks random and would otherwise be misread as a checksum.
- **checksum** — no pattern. See below.
- **continuous** — many distinct values, physically plausible movement. A
  sensor reading.

### Distinguishing checksum from continuous

Do not assume the checksum is the last byte. It usually is, but detect it
by behaviour so the classifier finds it wherever it sits.

The discriminator is **step size, not value range**. A sensor byte is
physically constrained — engine temperature cannot jump from 0x12 to 0xC8
and back in consecutive frames, because the thing being measured has
inertia. Its successive deltas cluster near zero. A checksum has no such
constraint; consecutive values are effectively random, so absolute deltas
spread flat across the range and average around 85 (the expected mean
absolute difference of uniform random bytes).

So: keep a running mean of the absolute delta between consecutive values
of that byte. Low mean means continuous, high mean means checksum. A
running average is sufficient — no histogram needed.

## When classification runs

Incremental, not batch. It must work live and during replay alike.

- Each ID accumulates its own frames in its own channel.
- Once an ID has been seen **five or six times**, classify its bytes and
  attach the result.
- Below that threshold the ID is marked **insufficient data** and stays
  raw. It is never hidden by a behaviour filter, because we do not yet
  know what it is. A rare ID that fires every thirty seconds simply stays
  unclassified until it has earned a classification.
- **Classifications stay revisable.** Do not freeze them at frame six. A
  byte that looked binary over six frames may prove enumerated at frame
  forty when a third value appears. Keep updating as evidence accumulates.

## Filter controls

One toggle per class, including a toggle for unclassified. Not a master
switch with classes underneath.

Nothing is hidden by default. The user turns off what they do not want to
see.

The intended workflow this enables: hide the classes that are behaving as
established, then press unlock on the fob and watch what surfaces —
because a byte that breaks its own established pattern stops matching its
classification and reappears.

## Per-ID detail view

The ID in the main list becomes a link. Opening it shows:

- A table of the frames seen for that ID.
- Each column header carries that byte's classification **as a dropdown**,
  so the user can manually override a class they believe is wrong.
- A manual override **sticks**. The classifier must not quietly overwrite
  it as more frames arrive, and an overridden class must be visibly marked
  as manual rather than inferred.
- An editable **name** for the ID — "brake pedal", "engine rev". It shows
  in the tag column on the main list, which is what that column is there
  for.

Persist names beyond the session, keyed to **VIN rather than capture
file**, so names worked out on one vehicle are still there next time we
plug into the same car. Fall back sensibly when there is no VIN.

## Before coding

Propose the data structures for the per-ID channel and the per-byte
running state, and show how the six classes are decided from them. Wait
for sign-off before editing.

Flag anything in the cascade above you think will misfire on real Honda
powertrain traffic.
