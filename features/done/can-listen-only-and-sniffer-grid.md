# Feature request: listen-only mode + CAN sniffer grid

This builds on the existing BLE security layer (bonded centrals capped at 2, static
passkey with MITM, bonds in NVS, authenticated commands from a bonded central).
Nothing here changes the pairing or bonding model — it reuses it.

Three parts: firmware, both apps, and a Mac-only view.

---

## 1. Firmware (Arduino Nano ESP32 + TJA1051/T3)

Add a bus mode with two states: **listen-only** and **write**.

- Listen-only is the boot default. The device comes up in listen-only on **every**
  power-up / ignition cycle, with no exceptions.
- Write mode is never persisted. Do not store it in NVS. If the device reboots,
  browns out, or the ignition cycles, it returns to listen-only.
- Mode changes come in as an authenticated BLE command. **Either** bonded central may
  send it — there is no extra permission tier beyond being bonded.
- Expose the current mode as a readable BLE characteristic, and notify on change so a
  connected app reflects the state without polling.
- In listen-only, the controller must be genuinely passive: receive frames only, no
  transmitted frames, no ACK bits, no error frames on the bus. Configure the
  controller's listen-only/silent mode rather than just gating transmit calls in
  software.
- If a write is attempted while in listen-only, reject it and surface a clear error to
  the app rather than failing silently.

## 2. Both apps (iPhone + the Mac build of the same app)

- Add a **read-only mode** toggle in Settings. Default is **on** (listen-only).
- The toggle sends the authenticated BLE command described above and reflects the
  device's actual reported state, not the local intent — if the device rejects or
  reboots, the UI must follow the device.
- Because the device returns to listen-only on every boot, the toggle should visibly
  reset itself on reconnect rather than appearing to remember the last session.
- Add a small **translucent status icon in the top right corner** of the main screen.
  No text label.
  - Listen-only: subtle, low opacity, ambient — should not compete with the gauges.
  - Write mode: more prominent (higher opacity and/or a colour shift), so the riskier
    state is the one that draws the eye.

## 3. Mac app only: CAN sniffer grid

A live listen-mode view for reverse-engineering the bus.

**Grid behaviour**

- One row per CAN message ID. Rows are created as new IDs appear and update in place —
  a repeated ID updates its existing row rather than adding a new line.
- Columns: message ID, data bytes, and the tag/label if one exists. Keep the data
  bytes in fixed positions so a changing byte is visually obvious.
- When a value changes, highlight it green, then fade back to the neutral background
  after a few seconds of no further change. Highlight at byte level where practical,
  not the whole row.

**Noise filter**

- A manual toggle: "hide changing messages" (naming is yours).
- While on, any message whose payload changes gets hidden from the grid. The effect is
  that the constant ambient chatter drains away and the grid quietens down.
- The user turns it off themselves once the grid looks quiet enough. It is not
  adaptive and does not time out on its own.
- With the filter off, the previously hidden IDs should be recoverable — don't
  permanently discard them.
- The workflow this serves: quieten the bus, press the brake pedal (or any other
  control), and see only the messages that respond to it.

**Tagging**

- Any message ID can be given a text tag ("brakes", "left indicator", etc.).
- Tags persist across sessions in a per-vehicle library.
- Vehicle identity comes from the VIN — read it over standard OBD-II Mode 09 (PID 02)
  so the app recognises which car it's plugged into automatically.
- A setting controls the scope of the library:
  - **Unique by VIN** — tags apply only to that exact vehicle.
  - **Unique by vehicle type** — decode the VIN to model / year / spec so identical
    vehicles share a tag library. E.g. two 2016 Subaru Outbacks, including the Limited
    trim, would share tags.
- Precedence: a VIN-specific tag **overrides** an inherited vehicle-type tag. Trim
  levels can differ on the bus (extra modules on higher trims), so the user must be
  able to correct a single car without corrupting the shared library.

---

## Notes

- Keep the sniffer grid Mac-only for now; it needs the screen real estate.
- The grid is a listen-mode tool, so it should be usable with the device in its default
  listen-only state — no write access required to use any of it.
