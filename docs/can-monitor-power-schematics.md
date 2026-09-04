# CAN Monitor — Power Rail & Ignition Sense Schematics

Built from through-hole parts on hand. Module: **Cincon NCS01W8-48S033**, 6–72 VDC in,
3.3 V out, 1000 mA max (3.3 W), **non-isolated**, SIP-3, pin-compatible with LM78xx.

---

## 1. Main power rail — 12V battery → 3.3V

Pi filter (C–L–C) ahead of the module. The choke sits *between* the bulk cap and
the module so it blocks the module's switching noise from getting back out onto
the harness and into the radio. The datasheet says EN 55032 compliance requires
external circuits — this is that circuit.

```
   BATT +12V
   (permanent)
       │
       │   F1              D1                 L1
       │  1A cart.      1N5822            33µH (6x8)
       └───/ /──────────►|─────┬──────────ᒡᒡᒡᒡᒡ─────┬────────┬───┐
                               │                  │        │   │
                               │                  │        │   │  NCS01W8-48S033
                            C1 ═╪═ 1000µF     C2 ═╪═  4.7µF│   │   ┌─────────┐
                               │    50V           │  50V   │   └───┤1  Vin   │
                               │                  │    C3 ═╪═      │         │
                               │                  │        │0.47µF │  (SIP-3)│
                               │                  │        │  50V  │         │
       GND ────────────────────┴──────────────────┴────────┴───────┤2  GND   │
        │                                                          │         │
        │                                           +3V3 ◄─────┬───┤3  Vout  │
        │                                                      │   └─────────┘
        │                                                  C4 ═╪═ 220µF/10V
        │                                                      │
        │                                                  C5 ═╪═ 1µF/50V
        │                                                      │
        └──────────────────────────────────────────────────────┴──── DGND
                                                    (same node — non-isolated)
```

**Bill of materials**

| Ref | Value | Part | Role |
|-----|-------|------|------|
| F1  | 1 A | glass cartridge | wiring protection; module draws ~330 mA max at 12 V in |
| D1  | 3 A / 40 V | 1N5822 Schottky | reverse-polarity block, low forward drop |
| C1  | 1000 µF / 50 V | electrolytic | bulk, rides out cranking dips |
| L1  | 33 µH, 6×8 mm | choke | series element of the pi filter |
| C2  | 4.7 µF / 50 V | — | module-side bulk |
| C3  | 0.47 µF / 50 V | — | HF bypass, short leads, close to pin 1 |
| C4  | 220–330 µF / 16 V | **hybrid or conductive polymer**, 105 °C+ | output bulk — the type matters more than the value, see below |
| C5  | 1 µF / 25 V | **X7R MLCC** (never Y5V) | output HF bypass, short leads to pin 3 |
| C6  | 100 nF / 25 V | X7R MLCC | HF bypass, parallel with C5 |

**Notes from the datasheet**

- Input range 6–72 V means it rides straight through cranking dips. Absolute max
  is 72 V continuous, 100 V for 100 ms — comfortable load-dump headroom, and D1's
  40 V rating is the weaker link, not the module.
- Max output capacitance is 3300 µF. C4 at 220 µF is nowhere near it.
- 3.3 W is plenty for an ESP32 plus transceiver, including radio TX peaks.
- Efficiency is quoted at 24 V and 48 V in (84% / 82%). At 12 V it'll be somewhat
  lower, so expect a bit more input current and a bit more heat than the table
  implies. Still nothing that needs a heatsink at your load.
- Page 1 says "1 of 6" — check the later pages for Cincon's own recommended
  external filter circuit and compare it against this one before you commit.

### Choosing C4 and C5 — the ESR is the spec, not the capacitance

The 220 µF number is barely a constraint. The **ESR at the coldest temperature
this car sees** is the whole selection, and it is where a general-purpose
electrolytic out of the bin quietly fails.

**The load step.** ESP32-S3 idle at 80 MHz WAITI is 22.0 mA (Table 5-9); a BLE
transmit peak at this project's −12 dBm is ~128 mA (Table 5-8, interpolated
between 116 mA at −15 dBm and 176 mA at 0 dBm, ≈4.0 mA/dB). Call the step
**100 mA**, arriving in microseconds.

**The budget.** Recommended supply is 3.0–3.6 V (Table 5-2), so from 3.3 V there
is **300 mV** to the brownout floor — shared with the module's own regulation
and the IR drop down the wire to the 3V3 pin. Allow decoupling ~100 mV of it.

**Two terms, and they are not the same size.**

    capacitive   ΔV = I·Δt/C = 0.1 A × 50 µs / 220 µF  =  23 mV
    resistive    ΔV = I × ESR = 0.1 A × ESR

50 µs is a conservative control-loop recovery for a buck of this class. The
capacitive term is settled at 23 mV and barely moves with type. The resistive
term is the one that varies by two orders of magnitude:

| C4 type | ESR @ 25 °C | @ −40 °C | Droop @ 100 mA, −40 °C |
|---|---|---|---|
| General-purpose electrolytic, 85 °C | 0.5–1 Ω | ×10 → 5–10 Ω | **500 mV – 1 V — brownout** |
| Low-ESR electrolytic, 105 °C | ~0.1 Ω | ×5 → 0.5 Ω | 50 mV |
| Hybrid polymer | 30–40 mΩ | ×2 → 60–80 mΩ | 6–8 mV |
| Conductive polymer | 15–25 mΩ | ×2 → 30–50 mΩ | 3–5 mV |

**That is the argument.** A jellybean electrolytic is fine on a bench at 20 °C
and drops the rail below 3.0 V on a −20 °C morning — on ESR alone, before the
capacitance term, and exactly when cranking is also pulling the battery down.
The failure is a brownout reset at the worst moment, and it will look like a
firmware fault.

**So:**

- **C4 — hybrid aluminium polymer** (Panasonic ZC/ZA/ZS) or **conductive
  polymer** (Panasonic OS-CON SEPC/SVPC radial, Nichicon PLV/PLG, Rubycon PX),
  220–330 µF, **16 V**, 105 °C or better. Failing that, a **low-ESR 105 °C
  electrolytic** (Panasonic FR, Nichicon HE/HZ, Rubycon ZLH) is acceptable.
  A general-purpose 85 °C part is not.
  - *16 V, not 10 V:* the rail is 3.3 V, so 10 V looks like plenty — but if the
    module ever fails input-to-output the cap sees battery voltage, and a 10 V
    part vents. 16 V costs nothing and avoids that mess. It does not protect the
    ESP32, whose absolute maximum is 3.6 V regardless.
  - *Ripple current is not the constraint.* The output cap sees the inductor
    ripple, order 60–90 mA RMS at this load — every option above is rated well
    past it. Do not pay for ripple rating; pay for cold ESR.
  - **Check the Cincon datasheet before going ultra-low-ESR.** Some regulators
    are compensated around an ESR zero and oscillate with polymer or ceramic
    outputs. The datasheet quotes a *maximum* output capacitance (3300 µF),
    which suggests it cares about soft-start inrush rather than a lower ESR
    bound — but that is inference, not a reading. If it is unclear, **hybrid at
    ~30 mΩ is the safer middle ground** than polymer at 15 mΩ.

- **C5 — X7R MLCC, 1 µF, 25 V**, shortest possible leads to pin 3.
  - **Never Y5V or Z5U**, which is the real trap in a through-hole bin: a Y5V
    disc loses 80%+ of its capacitance across temperature and DC bias, so the
    "1 µF" behaves like ~150 nF precisely when it is needed. X7R holds ±15%.
  - *25 V rather than the 50 V originally specified:* a higher rating derates
    less under DC bias, but 50 V at 1 µF is a physically large part. At 3.3 V a
    25 V X7R derates only a few percent, and smaller means less lead
    inductance — which is the entire point of this capacitor.
  - **Add C6, 100 nF X7R, in parallel.** A 1 µF part self-resonates around
    5–10 MHz; above that it is an inductor. The 100 nF keeps the impedance low
    to ~30 MHz, which is the band that matters for the EN 55032 compliance this
    filter exists to reach.

### Where +3V3 goes: the board modification this rail requires

**The Nano ESP32's 3V3 solder jumper has been cut** — the one on the underside
that connects the board's own step-down converter to its 3V3 rail. `+3V3` from
the module above feeds the **3V3 pin** directly.

This is not a power-saving tweak that happens to be available; it is what makes
this rail usable at all. The module outputs 3.3 V and the Nano's VIN wants
6–21 V, so VIN is not an option, and driving 3V3 with the on-board converter
still connected means back-feeding the output of an active buck. One or the
other had to go.

What it buys, and what it costs:

- **Buys:** the on-board converter is out of the path, and its quiescent
  current with it. That matters for the sleep floor rather than for the active
  figure — the conversion work has moved to the Cincon module, not vanished.
  How much it buys has **not been measured**; the power LED in particular is
  worth checking, since if it sits on the 3V3 rail rather than upstream of the
  jumper it is still drawing.
- **Costs, and these are the ones to watch:**
  - **USB no longer powers the board.** VBUS reaches the carrier but not the
    3V3 rail. Bench work needs this supply live *and* USB plugged for the
    console. (Verify on the bench before assuming — it is the expected
    consequence of where the jumper sits, not something measured here.)
  - **No protection on that pin.** The ESP32-S3's absolute maximum is 3.6 V and
    there is now nothing between the module's output and the module's supply
    pins. D1 protects against reverse polarity on the *battery* side; nothing
    protects against this converter failing short.
  - **Local decoupling matters more than it did.** C4/C5 sit at the Cincon
    module, not at the board. An ESP32-S3 BLE transmit peak at this project's
    −12 dBm is about **128 mA** (datasheet Table 5-8, interpolated between
    116 mA at −15 dBm and 176 mA at 0 dBm), against a 22 mA idle — so roughly a
    **100 mA step**, and it has to be supplied through whatever wiring runs from
    the module to the 3V3 pin. Put bulk (10–100 µF, low-ESR) plus a 100 nF X7R
    right at the Nano's 3V3/GND pins. The ESR argument below applies at the
    board end too.
  - **The CAN Pal is on this rail too** — roughly 8–10 mA continuous, since the
    TJA1051T/3 has no standby. Well inside 1 A, but it is part of what this
    supply carries.

**Measurement:** the whole node's current is now in this one 3.3 V lead, which
is a good deal easier to read than the old split. `power` on the console prints
what to A/B.

---

## 2. Accessory / ignition sense

One per line — build it twice, identical, different GPIOs.

**Firmware reads the accessory copy of this circuit on D8 (GPIO 17).** It is
`ACC_PIN` in `src/sketches/leader/leader.ino`, and the accessory line is A20 on
the car's connector. When it goes dead the leader forces the bus to listen-only
and parks; when it comes back the node wakes. The ignition copy is not wired to
anything yet.

The MOSFET keeps the car rail off the ESP32 pin entirely. **Logic is inverted:**
GPIO reads LOW when the line is live, HIGH when it's dead. Enable the internal
pull-up as well, as backup to R3. The sketch does exactly that
(`pinMode(ACC_PIN, INPUT_PULLUP)`, `accessoryLive()` returns
`digitalRead(ACC_PIN) == LOW`), which is also why a plain button to GND on a
bench reads identically to the real circuit and the parked behaviour can be
tested without a car.

```
   ACC or IGN +12V (switched)
        │
        │  D2  1N5408
        ├───────►|──────╱╲╱╲╱╲──────┬────────────┬──────────┐       +3V3
        │               R1 100k     │            │          │        │
        │                           ╱            │          │        ╱
        │                        R2 ╲        C6 ═╪═ 0.47µF  │     R3 ╲
        │                       68k ╱            │   50V    │    10k ╱
        │                           ╲            │          │        ╲
        │                           │            │          │        │
        │                           │            │          │        ├──────► GPIO
        │                           │            │          │        │
        │                           └─────┬──────┘          │ G      │
        │                                 │                 │      D │
        │                                 │         IRF540N ├────────┘
        │                                 │                 │
        │                                 │                 └── S ───┐
        │                                 │                          │
   GND ─┴─────────────────────────────────┴──────────────────────────┴───────
```

**Values**

| Ref | Value | Why |
|-----|-------|-----|
| D2  | 1N5408 | blocks negative transients on the sense line |
| R1  | 100 kΩ | upper divider leg, limits current hard |
| R2  | 68 kΩ | ≈4.9 V gate at 12 V, ≈5.8 V at 14.4 V alternator |
| C6  | 0.47 µF / 50 V | debounce + transient filter on the gate |
| R3  | 10 kΩ | drain pull-up to 3.3 V |
| Q1  | IRF540N | N-channel switch |

**Why these divider values.** The IRF540N is not a logic-level part — threshold
runs up to 4 V. But it only has to sink 3.3 V ÷ 10 kΩ = 330 µA, so it conducts
fine near threshold. 100 k / 68 k keeps the gate on at 12 V while holding it to
~16 V during a 40 V load-dump event, inside the ±20 V Vgs limit.

**BUY (optional, recommended):** a 12 V zener across gate–source. Makes the
load-dump case bulletproof rather than merely probable. It's the one part missing
from your bin that I'd actually add.

**Firmware:** ignition-on is `digitalRead(pin) == LOW`. Comment that in the
sketch — inverted sense logic is exactly what bites you six months later.

*Done for the accessory line:* `accessoryLive()` in `leader.ino` is
`digitalRead(ACC_PIN) == LOW`, with the inversion explained at both the pin
definition and the wiring block. The ignition line has no firmware yet.

---

## 3. Grounding

The module is non-isolated, so input ground, output ground, and the sense
circuits all sit on one common node tied to chassis. Nothing to decide.

Worth knowing for when you tap CAN-H / CAN-L: you have no galvanic isolation
between your rig and the vehicle. That's normal for a bench-built monitor, but it
does mean a wiring fault has a path straight through your ESP32. If you later
want isolation, it belongs on the CAN side — an ISO1050-class isolated
transceiver — not on the power rail.
