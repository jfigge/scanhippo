# Feature request: bench-top CAN bus vehicle simulator sketch

An Arduino sketch that turns one spare Nano into a fake vehicle, so the scanner and its
sniffer grid can be developed and tested without a car.

## Hardware

- Arduino Nano (classic, 5V) — one of the spare units from the earlier proof of concept.
- WWZMDiB MCP2515 / TJA1050 CAN module over SPI.
- 10k linear potentiometer on **A0**, standing in for brake pedal pressure. Wiper to A0,
  ends to 5V and GND.
- Bus at **500 kbps**, standard 11-bit IDs.

Make pin assignments (CS, INT) and the bitrate named constants at the top of the sketch.

## Core behaviour

Continuously transmit roughly **50 distinct message IDs**, each on its own interval, so
the bus looks and feels like real ambient vehicle traffic. Don't send them all in one
burst — stagger the phases so frames interleave the way they would on a real bus.

Drive everything from a single table of message definitions: ID, DLC, period in
milliseconds, and a payload-generator behaviour. Adding or changing a message should be
a one-line edit to that table, not a code change.

Use `millis()`-based scheduling, non-blocking. No `delay()` anywhere in the main loop.

## Message behaviour categories

Spread the ~50 IDs across these categories, because each one exercises a different part
of the scanner:

1. **Static** — payload never changes (config, identification, status frames). Roughly
   10 IDs. These should remain visible when the "hide changing messages" filter is on.
2. **Slow-changing** — a value that drifts every few seconds (coolant temp, fuel level,
   ambient temp). Roughly 10 IDs.
3. **Fast-changing noise** — values updating on every frame (wheel speeds, RPM, throttle
   position, steering angle). Roughly 20 IDs. This is the ambient chatter the filter is
   meant to strip out.
4. **Rolling counter + checksum** — 2 to 4 IDs where the payload is otherwise static or
   slow, but one nibble or byte is a counter that increments on **every** frame and wraps,
   plus a checksum byte computed over the rest of the payload. This is deliberately the
   filter's blind spot: the message never looks idle even when nothing meaningful is
   happening. It needs to be reproducible on the bench.
5. **Intermittent / event** — a few IDs that only appear occasionally (every several
   seconds), so the grid has to cope with rows appearing late.

Make the category of each message obvious from the table, and print a summary of the
message map over Serial at startup so the mapping is knowable while testing.

## Brake simulation

- The brake lives inside a **continuously transmitted** frame, matching real vehicle
  behaviour: the frame is sent at a fixed rate (10ms or 20ms) whether or not the pedal
  is pressed. It is the payload that changes, not the presence of the message.
- Read A0, scale to a pressure value in one byte (0 = released, rising to full scale as
  the pot is turned).
- At rest the byte sits at **0** and the frame is therefore steady — so the sniffer grid
  should keep it visible with the noise filter on, and light it up green the instant the
  pot moves. That is the headline test case.
- Apply a small deadband at the bottom of the pot range so electrical jitter doesn't
  make the byte flicker at rest — a jittering "released" brake would defeat the whole
  test.
- Optionally include a brake-light on/off bit in the same frame that flips above a
  threshold, so there's a bit-level change to test alongside the byte-level one.

## VIN response (optional but useful)

The desktop app keys its tag library off the VIN via OBD-II Mode 09 PID 02. If it's not
much work, have the sketch listen for that request on 0x7DF and reply on 0x7E8 with a
hardcoded, configurable VIN string. That makes the whole VIN-scoping and
tags-per-vehicle feature testable on the bench too.

## Serial control (nice to have)

A simple serial command interface for testing:

- pause / resume all transmission
- pause a single ID
- dump the current message table
- override the brake value from the keyboard, for when the pot isn't wired up

## Notes

- Keep it readable — this is a test rig, not production firmware. Comments explaining
  what each message category is exercising in the scanner are worth more than clever code.
- The point of the whole sketch is to make the scanner's noise filter provably correct:
  static frames survive, chatter disappears, the brake stands out, and the rolling-counter
  frames demonstrate the known failure mode.
