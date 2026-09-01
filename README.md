# scanhippo

An OBD-II diagnostic tool: an Arduino Nano ESP32 on the car's CAN bus, feeding
a phone app over Bluetooth LE. Hardware and software live in one repository.

It began as a repair, and the leftover parts were too good to throw away.

## How this started

**The car.** A 2016 Subaru Outback, bought used and in good shape, with one
known fault: the StarLink telematics module was out of service.

**The 3G sunset.** First-generation StarLink reaches the world over a 3G
radio, and the US carriers finished switching 3G off in 2022. The module has
nothing left to attach to -- but rather than give up, it scans. Forever. A
transmitter hunting for a network that no longer exists is close to the worst
case for current draw, and the result is a car that goes flat in days instead
of weeks.

**The dealer's fix.** Before I bought it, the car went to the dealer and they
did *something* to the module to put it to sleep. Whatever it was, it worked
-- the battery drain stopped. It also left the microphone dead. The speakers
still played, so this read as a minor annoyance rather than as a clue.

**Why that matters.** StarLink is not a peripheral hanging off the audio
system, it sits *in the middle of it*. The head unit's front speaker drive
enters the module and leaves again on its way to the speakers; the cabin
microphone enters the module and leaves again on its way to the head unit.
The factory pinout names them in exactly those terms -- `Front speaker input
LH -` on one pin, `Front speaker output LH -` on the next -- so the module can
duck the stereo and seize the cabin for an SOS call. Every one of those lines
is a pass-through.

**The CarPlay swap.** We replaced the factory head unit with a [Hamilton Motor
Company conversion
kit](https://www.hamiltonmotorcompany.com/products/2015-2017-subaru-outback-hamilton-conversion-kit-for-carplay%C2%AE-and-android-auto%E2%84%A2)
-- CarPlay and Android Auto in the original dash opening. After the install,
the speakers *and* the microphone stopped working.

**The diagnosis.** A lot of googling later, [this
thread](https://www.subaruoutback.org/threads/disconnected-cars-non-starlink-lte-options.527915/#post-6054485)
on subaruoutback.org explains it exactly: pull the factory head unit and
nothing is left to complete the loop. Audio that used to go *out* to StarLink
and come back *in* now goes out and stops. The module was the bridge, and the
bridge is what got removed.

**The repair.** The module itself is unwanted -- it is the *connector* that
matters. So the socket came off the StarLink board:

![The StarLink connector, desoldered and back in the dash](images/StarLinkConnector.jpeg)

Then, following the thread, connector B gets bridged pin to pin, tying each
input straight to the output it used to feed:

| Jumper | Restores |
|---|---|
| B1--B2 | front speaker LH - |
| B3--B4 | front speaker RH - |
| B5--B6 | microphone signal (`MIC signal` -> `MIC signal OUT`) |
| B9--B10 | front speaker LH + |
| B11--B12 | front speaker RH + |
| B13--B14 | microphone ground (`MIC GND IN` -> `MIC GND OUT`) |

Six jumpers, and the arithmetic works out exactly: two front speakers at two
polarities each is four, plus mic signal and mic ground. Shorting them turns
a dead module into a passive loop-back and the audio path closes again.

Pin **B8** is the odd one out: `MIC 5 V`. It is not a pass-through, it is a
supply the factory head unit used to provide, and the CarPlay harness leaves
that position unpopulated. It needs a wire run from pin 4 of the radio's
wiring harness -- an empty cavity from the factory:

![The custom 5V jumper feeding the microphone](images/Microphone-5v-jumper.jpeg)

Being an electron nerd with a pin kit in a drawer, I crimped one. Without a
pin kit, a bag of [male-to-female Dupont
jumpers](https://www.amazon.com/Chanzon-Female-Header-Jumper-Dupont/dp/B09FPDNHLL/)
gets you there: pull the plastic shroud off the male end and the bare pin
drops straight into the connector body.

Plugged it all into the new head unit. Speakers and microphone both back.

**What was left over.** The repair only used the B half of the socket. The A
half was still sitting on the bench, and its pinout (in full
[below](#connector-pinout)) is an invitation:

- **Two CAN buses**, not one -- `MAIN CAN` on A17/A7 and `BODY CAN` on A6/A16.
- **Three power rails** -- battery on A10, ignition on A8, accessory on A20,
  all 9-16 V, with chassis ground on A14.
- **Two buttons** -- SOS on A5 and i-button on A4, each switching to ground.
- **Two LEDs** -- green on A3 and red on A13.
- **Two more signals** to be curious about later -- `MUTE` on A19 and
  `Collision detection signal` on A18.

A CAN tap, switched and permanent power, two buttons and two indicator lamps --
on a connector engineered to live in this exact car. Already wired, already
fused, already in the right place. Everything a diagnostic tool needs, and no
good reason not to build one.

That is why scanhippo exists.

## Connector pinout

Transcribed from the factory service manual, TEL(diag)-8, *Control Module I/O
Signal*, telematics system diagnostics. Pins the manual leaves blank are shown
as `--`. Resistance figures are measured to chassis ground.

### Connector A -- power, CAN, console I/O

| Pin | Contents | Measuring condition | Standard |
|---|---|---|---|
| A1 | -- | | |
| A2 | -- | | |
| A3 | LED GREEN | | |
| A4 | i-button | i-button OFF -> ON | 1.6 kΩ or more -> less than 1 Ω |
| A5 | SOS button | SOS button OFF -> ON | 1.6 kΩ or more -> less than 1 Ω |
| A6 | BODY CAN H | | |
| A7 | MAIN CAN L | | |
| A8 | Ignition power supply | Ignition switch OFF -> ON | Less than 1 V -> 9-16 V |
| A9 | -- | | |
| A10 | Battery power supply | Always | 9-16 V |
| A11 | -- | | |
| A12 | -- | | |
| A13 | LED RED | | |
| A14 | GND | Always | Less than 1 Ω |
| A15 | -- | | |
| A16 | BODY CAN L | | |
| A17 | MAIN CAN H | | |
| A18 | Collision detection signal | | |
| A19 | MUTE | | |
| A20 | ACC | Ignition switch OFF -> ACC ON | Less than 1 V -> 9-16 V |

### Connector B -- the audio pass-through

| Pin | Contents | Measuring condition | Standard |
|---|---|---|---|
| B1 | Front speaker input LH - | | |
| B2 | Front speaker output LH - | | |
| B3 | Front speaker input RH - | | |
| B4 | Front speaker output RH - | | |
| B5 | MIC signal OUT | | |
| B6 | MIC signal | | |
| B7 | -- | | |
| B8 | MIC 5 V | | |
| B9 | Front speaker input LH + | | |
| B10 | Front speaker output LH + | | |
| B11 | Front speaker input RH + | | |
| B12 | Front speaker output RH + | | |
| B13 | MIC GND OUT | Always | Less than 1 Ω |
| B14 | MIC GND IN | | |
| B15 | -- | | |
| B16 | -- | | |

Three things on the A side shape the build:

1. **Pick the right bus.** OBD-II is ISO 15765-4 on the powertrain bus, so
   `MAIN CAN` (A17 H / A7 L) is the pair to try first. Confirm the bit rate
   before trusting either one -- `BODY CAN` is a different network, not a
   second tap on the same wires.
2. **The buttons switch to ground.** Each is one wire returning through A14,
   not a +/- pair, so they want a pull-up. The released state is specified as
   *1.6 kΩ or more* rather than a hard open, which is worth remembering if a
   reading ever lands between the two states.
3. **The LEDs are green and red**, single-ended against the same A14 ground.

> This section is a record of what worked on one car, not a service procedure.
> Pin numbering varies by trim and model year, so verify against your own
> harness before cutting anything, and disconnect the battery first.

## Layout

    docs/       circuit design notes and generated schematics
    images/     the StarLink connector and the microphone 5V jumper
    website/    the project's public page -- served from hippoherd.com
    src/
      app/          the Flutter app — iOS, Android, macOS
      sketches/     Arduino sketches
        leader/       the tester -- Nano ESP32, goes in the car
        follower1/    bench mock ECU #0, "engine"        (test rig only)
        follower2/    bench mock ECU #1, "transmission"  (test rig only)
      libraries/
        CanObd/       ISO-TP transport + OBD-II codecs, shared by all three
                      plus the BLE access layer: BleAccess, BleConsole,
                      ResetTrigger, CanFrame
                      plus the bus mode and frame sniffer: BusMode, Sniffer
      test/host/    host verification: no board, no Arduino toolchain
      tools/        link-libraries.sh

The two followers are scaffolding. They exist so the hard paths -- segmented
responses, several ECUs answering one broadcast, an ECU that stays silent --
can be exercised on a desk instead of on a driveway. They are not part of the
shipped product.

Both followers trace every transaction to their own serial port at 115200:

    [ECM] rx 0x7DF [2] 01 00
    [ECM] tx 0x7E8 [6] 41 00 98 1B 80 03
    [TCM] rx 0x7DF [2] 09 02
    [TCM] -- silent: mode 09 info PID not held here (the VIN is the ECM's)

`tx` is the assembled reply *before* ISO-TP segments it, which is the form
worth reading -- the leader's view is the same bytes after reassembly, so the
two traces should agree. The `-- silent:` lines are the reason the tracing is
worth having at all: a tester cannot tell "not supported" from "wire fell
off", and neither can a bus capture, so the node that made the decision is the
only place the reason can be recorded.

Flow control frames are deliberately not traced. They are transport
bookkeeping rather than anything the node decided, and a serial write between
a Flow Control arriving and the next consecutive frame leaving -- about 8 ms
at 115200 for a line that long -- lands in the one window where the transport
is being paced. Set `DEBUG_FRAMES` to `false` at the top of either sketch to
silence it entirely; the code still compiles either way, so it cannot rot.

## The website

Scan Hippo has no site of its own, so
[hippoherd.com/scanhippo](https://hippoherd.com/scanhippo/) **is** its site --
the same arrangement Roll Hippo and Maze Hippo have. The page is written here,
under `website/`, and copied across by:

    make site        # rsync website/ -> ../../../js/projects/hippoherd/website/scanhippo/

That is the only direction the copy ever goes. hippoherd's generator skips
that one directory rather than overwriting it (`externalSite` in its
`content/hippos.mjs`), so do not hand-edit the copy that lands there -- the
next `make site` replaces it with `rsync --delete`. Commit and push in
hippoherd afterwards; its Pages workflow deploys.

The page is the story above, told for a reader who has not seen this file:
the repair, the wiring, what the A side exposes, and links to the sketches.
It deliberately offers nothing to download.

## Setup

    ./src/tools/link-libraries.sh          # symlink CanObd into ~/Documents/Arduino/libraries

Also install **mcp_can** by Cory J. Fowler from Library Manager.

Then flash `leader` to the Nano ESP32 and `follower1` / `follower2` to the two
Nanos. Open the leader's serial monitor at 115200 and type `help`.

## The app

    make debug      # run on an attached device, tethered to this Mac
    make install    # put a standalone release build on the phone
    make apk        # standalone Android build, for sideloading
    make icon       # redraw the app icon into the platform catalogues

`make debug` is the bring-up loop -- hot reload, and the Dart VM attached over
the cable. The price is that the phone only runs the app for as long as the Mac
is hosting it, which is no way to take anything to a driveway.

`make install` is the build that goes in the car. It compiles the app AOT in
release mode, installs it, and stops: no VM service, no host, nothing left
plugged in. The app then sits on the home screen and launches like any other.
Nothing is lost by dropping the debug session, because the board's output was
never in the `flutter run` log to begin with -- it is in the app's own console
page, which is the whole point of that screen.

One trap is worth knowing about. `flutter install` does not build. Left to
itself it ships whatever is already sitting in `build/ios/iphoneos`, and after
a `make debug` that is the JIT bundle -- installed quietly, under a
release-sounding command. That is why the `install` target depends on
`release`.

Signing rides on the Apple Developer team already set in the Xcode project
(`2C564TQ2FY`, automatic), so the installed app is good until the team
provisioning profile expires -- 5 August 2027 for the current one, rather than
the seven days a free Apple ID would allow. `flutter build ipa` is a different
errand and will still fail here: it wants an App Store Connect account signed
into Xcode. That is a submission problem, not a driveway one.

The leader advertises as **scanhippo** over BLE, carrying a Nordic UART
Service. That service is not a new protocol: it is the same line-based console
the USB serial monitor drives, teed to both pipes by the firmware. A command
sent from the phone and one typed into the serial monitor take an identical
path, so the app can never exercise firmware the bench has not already covered
— and during bring-up any generic BLE terminal can stand in for the app.

BLE needs a real device; simulators have no radio.

> **Licence note.** `flutter_blue_plus` is no longer BSD. Since v2 it ships
> under the FlutterBluePlus License: free for personal, educational and
> nonprofit use, **paid for any for-profit use**. The code declares
> `License.nonprofit`, which is honest today. Shipping this commercially means
> buying a licence or switching to `universal_ble` (BSD-3) or
> `bluetooth_low_energy` (MIT). Decide before submission, not after.

### The icon

The app wears the herd's mark for Scan Hippo -- the same green hippo the
website puts in its nav and its header, with two bit times of a CAN frame
drawn across the snout where Roll Hippo has three dice pips. The drawing of
record is `src/app/assets/scanhippo.svg`, copied from
`hippoherd/website/marks/scanhippo.svg`; nothing loads it at runtime.

    make icon       # 15 iOS sizes, 7 macOS, 5 Android buckets x 3 layers

`src/app/tool/app_icon.dart` is that SVG transcribed into a canvas, shape for
shape and number for number, and run as a widget test so it can use the
engine's rasteriser. There is no SVG renderer in this toolchain and adding one
to draw four circles, two rounded rectangles and a square wave would have more
moving parts than the thing it draws -- so **change the SVG and change
`paintMark` with it**, then run `make icon` and commit what comes out. The
green appears in three places that have to agree: the painter, Android's
`values/ic_launcher_background.xml`, and the page's `<meta name="theme-color">`.

Each platform gets what it actually asks for rather than one file resized.
iOS gets the full square, opaque and with no alpha channel at all -- App Store
validation rejects an icon that merely *has* a channel it could have been
transparent through, and iOS cuts its own corners anyway. macOS gets the
rounded mark on Apple's 824-of-1024 grid, so it sits the same size as its
neighbours in the dock instead of a fifth larger. Android gets the pre-adaptive
square, plus an adaptive foreground and a monochrome layer for Material You --
two files and not one, because the launcher tints the monochrome layer flat,
and eyes that stayed green would arrive as a blank head. The animal occupies
72 of the adaptive layer's 108 dp, which puts its furthest corner 29.2 dp from
the centre, inside the 33 dp the safe circle promises.

## BLE security

The console can clear stored faults, send arbitrary request bytes and drive
service 08 on a live vehicle bus. Until now anything within radio range could
do all three. `src/libraries/CanObd/BleAccess.h` is the door.

**Pairing** is a static passkey with MITM and LE Secure Connections, bonded.
Every characteristic carrying CAN data is `ENC_MITM` at the attribute level, so
an unauthenticated link does not get a reduced view of the board -- it gets an
empty one. The passkey is one constant at the top of that file and is printed to
the **USB serial console only**: once this is running, the BLE console is behind
the very characteristic you need the passkey to reach, so USB is the only
bootstrap channel there is.

**Lockdown.** Two phones may be enrolled (`maxBonds`, held in NVS, clamped 1-2,
changeable at runtime from a bonded phone). Once the slots are full the board
advertises to those two and refuses further pairing. Both may be connected at
once; the *console* is claimed by one of them, because one receive ring and one
line buffer cannot serve two people typing.

**Recovery** is the part worth being paranoid about, because every mistake in
the first two lands there -- a dongle sealed behind a dash holding a bond for a
phone that no longer exists has to come out with a trim tool. Two ways back:

1. **A jumper on D7.** Held to ground for three seconds, every bond is erased
   and pairing reopens. Level-and-hold rather than an edge, because the
   alternative is a chafed wire wiping the bonds on a speed bump.
2. **The fob.** Five unlock presses inside three seconds with the ignition off
   *arms* the reset; five lock presses cancel it; the next ignition-on spends
   it. Two stages because one is not safe: a spurious arm costs nothing and is
   visible in the app, and it takes a deliberate second act, with the key, to
   spend it. The armed flag lives in NVS because the board loses power between
   the two.

The fob half is written and tested but **deliberately inert** -- see the TODO in
`setup()`. Three separate things stop a fob frame reaching it: the acceptance
filters pass only OBD response IDs, the rail policy powers the CAN half down
while parked, and this car's body bus is 125 kbit/s against a controller
initialised at 500. That last one is a different bus, not a filter setting. So
the matchers are left unbound, which makes them inert by construction rather
than merely unlikely to fire -- the only safe state for a placeholder whose job
is erasing bonds.

### Four traps in the ESP32 BLE wrapper

Verified against the installed core (`2.0.18-arduino.5`), and all four are
silent -- the same shape of problem as the `mcp_can` traps below.

1. `BLESecurity::setStaticPIN()` **finishes by setting `ESP_LE_AUTH_REQ_SC_ONLY`**
   -- no MITM bit, no bonding bit. Call it *before* `setAuthenticationMode()`,
   never after. Get this backwards and pairing still succeeds, still shows a
   passkey prompt, and stores no bond: every reboot asks again and lockdown can
   never engage.
2. `BLEDevice::whiteListAdd()` hardcodes `BLE_WL_ADDR_TYPE_PUBLIC` -- the core's
   own source comments it `// HACK!!!`. A phone's bonded identity address is
   random-static, so that entry sits in the controller matching nothing. Call
   `esp_ble_gap_update_whitelist()` directly with the type taken from the bond.
3. **Attribute permissions are captured when the service starts**, not when the
   attribute is written. `BLEService::start()` hands `m_permissions` to
   `esp_ble_gatts_add_char()`; a `setAccessPermissions()` after that is a no-op
   against an attribute already published.
4. **A write is answered `ESP_GATT_OK` before `onWrite()` is invoked**, so no
   application-level ATT error is reachable. Every refusal is reported instead
   through the state characteristic, with a sequence number -- without it a
   client cannot tell "refused" from "never arrived".

And one that is not the wrapper's fault: `ESP_GATT_PERM_READ_ENC_MITM` on a
notify-only characteristic does nothing, because read permissions are never
consulted for a notification the server pushes. **The CCCD's write permission is
the entire gate** on the board-to-phone direction, and it defaults to wide open.

### Where this is weak

- **The passkey is a repo constant**, as specified. A stolen repo is then a
  master key for every unit built from it. Deriving it from the efuse MAC at
  first boot, with the constant as an override, is one function at the same call
  site.
- **Forget-peer takes a bare index.** The bond list reorders after a removal, so
  a write that races a reconnect drops the wrong phone. The state characteristic
  publishes a generation counter and the app refuses a stale index, which
  narrows the window rather than closing it; carrying the address would close
  it.
- **The whitelist is a discoverability control, not an access control.**
  Matching a phone that rotates its address depends on the controller's
  resolving list being populated from the bond's IRK, and it is the single most
  likely thing here to behave differently on real hardware. The design is
  arranged so that failing open is cosmetic: a stranger who slips past sees an
  empty, unreadable GATT database. `whitelist` on the console prints what was
  actually filed, and with which address type.
- **Listening for fob presses while parked contradicts the power budget.** It
  means the CAN half stays powered -- 23 mA that `docs/power-budget.html` is
  explicitly trying to remove, in a car with a history of flat batteries. The
  MCP2515's sleep mode with wake-on-bus-activity preserves both, but only if the
  transceiver has a standby pin. The TJA1050 does not, which is part of why the
  transceiver swap is on the list.

## Listen-only by default

The node boots **passive** and stays that way until somebody asks otherwise.
The MCP2515 is put in Listen-Only mode, which is not a software convention: the
protocol engine is disconnected from the bus and drives nothing at all — no
transmitted frames, **no ACK bits**, no error frames. A bus analyser on the
same wires cannot tell this node is attached.

    mode                 report it
    mode write           allow transmission
    mode listen          go back

Three properties, in the order they matter:

1. **Listen-only is what a `BusMode` *is*.** The member is initialised to it, so
   a `BusMode` nobody configured is passive and forgetting a call fails towards
   silence rather than towards a live transmitter.
2. **Write mode is never persisted, and cannot be.** `BusMode` holds no store
   and takes none — no `Preferences`, no template parameter, nothing. That is
   the guarantee. A comment saying "do not save this" is one careless commit
   from being false; a class with nowhere to write it cannot become false.
   Reboot, brown-out and ignition cycle all land back in listen-only because
   RAM is the only place the state ever was.
3. **The silicon is the enforcement.** `allowTransmit()` exists to fail fast and
   say why, not to be the wall — gating `sendMsgBuf()` in software would leave
   the controller ACKing every frame it accepted, and a node that ACKs is a node
   that is participating. (It also hides a real failure: on a bus where this is
   the only listener, its ACK is what stops the actual transmitter
   error-flagging.)

Everything that transmits follows from it. `scan`, `dtc`, `clear`, `raw`, the
lamp buttons and `mon` are all refused with a message rather than a timeout,
because a request that vanishes into a silent chip reads as a wiring fault. Flow
control is a transmission too, so `IsoTpRx` grows a `silent` flag: a single-frame
reply still reassembles, and a segmented one is abandoned rather than left
waiting on a clear-to-send that can never be sent.

**The opening `scan` in `setup()` is gone**, and its absence is the point. It
would now be refused on every boot, training whoever reads the console to skip
the one message saying the bus is protected — and a tool that starts by talking
to a car it has just been plugged into is the wrong default anyway.

One ordering trap, and it is the `mcp_can` traps all over again: `mcp2515_init()`
ends with `mcpMode = MCP_LOOPBACK` and leaves the chip there, and
`init_Mask`/`init_Filt` walk it through configuration mode and back to whatever
`mcpMode` last held. So the mode has to be re-asserted after `begin()` **and**
after every filter change, which is why `canApplyFilters()` in `leader.ino` does
both together and nothing else calls either half on its own.

### The read-only toggle, in both apps

Both builds get a **read-only toggle** in Settings, defaulted on, and a small
translucent **status icon** in the top-right corner of the main screen. Two
things about the toggle are load-bearing:

- It renders `AccessState.busModeWrite` — what the board reported — and there is
  no local "intended" value to fall back on. That is what makes it visibly reset
  itself on reconnect rather than appearing to remember the last session.
- Firmware from before this feature sends a seven-byte state packet with no mode
  in it, and the app says so rather than drawing a confident "read-only". That
  is the safe state, and claiming it without hearing it is exactly the failure a
  read-only indicator exists to prevent.

The badge is weighted unevenly on purpose: listen-only is a low-opacity outline
that sits behind whatever the screen is for, and write mode is opaque, filled and
warn-coloured. An indicator drawn with equal weight in both states is one nobody
reads, and the state worth noticing is the riskier one.

## The CAN sniffer

    sniff on         stream every id on the bus
    sniff off        filters back to 0x7E8-0x7EF
    sniff            counters

The forwarding-every-frame version of this does not survive contact with a car.
A 500 kbit/s bus at half load is a few thousand frames a second — roughly
130 kB/s once formatted as text — into a BLE link that carries about 2 kB/s at a
100 ms connection interval. Three orders of magnitude short, and the queue grows
without bound.

So `Sniffer.h` collapses the feed where the whole picture is:

- **One entry per ID**, and a repeated frame with an unchanged payload is
  counted and dropped. The grid wants the *current* value of each ID; a frame
  that changed nothing carries none. A 10 ms heartbeat costs one line, ever.
- **Two rate limits**: 25 ms between any two lines (40 lines/s, ~1.3 kB/s) and
  200 ms per ID, so one fast-changing ID cannot own the budget.
- **Round robin.** The scan for the next line resumes after the last one sent
  rather than restarting at zero. This is the part that makes the feature work:
  the point of the grid is spotting the *one* ID that answers a brake pedal, and
  a scan that restarted at index 0 would spend every line on whatever chatter
  sits at the top of the table and starve it forever.
- **Dropped, not queued.** What did not fit the budget is discarded rather than
  buffered, so every line carries the payload current when it went out. A queue
  would grow without bound and eventually emit a recording of the past.

The wire format rides the ordinary console pipe, because there is only ever one
console:

    !R                              reset — a session starts, drop every row
    !1A0 8 00 11 22 33 44 55 66 77  this ID now holds these bytes

The app routes `!` lines to the grid and keeps them out of the console log; at
40 rows a second they would evict a minute of useful output inside a minute.

**Sniffing opens the acceptance filters completely**, which deliberately gives up
the protection `canObdSetFilters()` exists to provide. On a busy bus frames
*will* be dropped. A sniffer survives that — the next frame carrying an ID puts
its row right — and a transaction does not, which is why this is a mode rather
than something left on. `canObdAcceptAll()` says so at the call site.

### The grid, on the Mac

One row per CAN ID, in ID order, updated in place; eight fixed byte columns so a
changing byte stays in the same place; the tag, if there is one. A changed byte
lights green and fades back over three seconds, **per byte rather than per row**,
because knowing *which* column answered the pedal is most of the information.

**The noise filter** is a manual toggle, and its asymmetry is the whole workflow
rather than an oversight:

- while it is on, any row whose payload moves is hidden, so the ambient chatter
  drains away;
- turning it **off does not bring them back** — that is the point. Now press the
  brake pedal, and the only rows that appear or light up are the ones that
  answered it. Restoring on the way out would drown the second half of the
  sequence in the chatter the first half just removed;
- nothing is discarded. Hidden rows keep updating in the background and
  **Restore hidden** brings every one back with its current value.

**Tags** are per vehicle and survive between sessions, in
`tags.json` in the app support directory. Two scopes and a precedence:

| Scope | Key | Applies to |
|---|---|---|
| Unique by VIN | the 17 characters | this exact car |
| Unique by vehicle type | VIN chars 1–8 + char 10 | every car built to the same pattern |

The type key is WMI + VDS + model-year code — manufacturer, model, body, engine,
series and year — and deliberately **not** the check digit, plant code or serial,
which are exactly what make one car different from an identical one. Two 2016
Outbacks of the same trim share `4S4BSBNCG`; a 2017 does not.

**A VIN tag always wins over an inherited vehicle-type tag.** Trim levels differ
on the bus — a higher trim carries modules the base car does not — so a single
car has to be correctable without corrupting the library shared with every other
one. Both scopes are offered on every edit, whatever the setting says; the
setting only picks which is offered first.

The key is built from raw characters, never from the decoded year or
manufacturer name. Those are display conveniences, they can be wrong for a
manufacturer that does not follow the North American conventions, and a library
keyed on them would be corrupted by a bad lookup table.

The VIN is read over standard mode 09 PID 02 — which is a **request**, so it
needs write mode. The grid is a listen-mode tool and none of it may depend on
that, so: the last VIN is remembered between sessions, and one can be typed in
by hand. The check digit is validated and a failure is *flagged rather than
rejected* — it is mandatory in North America and optional elsewhere, so
legitimate VINs fail it, but a VIN mis-transcribed from a windscreen otherwise
becomes a permanent, separate library for a car that does not exist.

Mac-only, and the reason is the table: eight byte columns plus an ID and a tag,
read at a glance while your other hand is on a control. That wants a desk.

## Where the bus mode and the sniffer are weak

- **Listen-only protects the bus, not the car.** Any bonded phone can turn write
  mode on; there is no second permission tier, as specified. It is a guard
  against an accident and against booting into an unattended transmitting state,
  not against somebody who already has the passkey.
- **The mode is confirmed, but only as far as the chip's own register.**
  `mcp2515_requestNewMode()` writes CANCTRL in a loop and reads CANSTAT back,
  failing after 200 ms if the chip never reports the mode — so a `setMode()`
  returning `CAN_OK` is a read-back rather than a hope, and `BusMode` treats a
  non-OK return as "this node does not have the mode it asked for". A chip that
  reports a mode it is not in is undetectable from here, and would need a second
  node on the bench to catch.
- **Sniffing drops frames on a busy bus.** Two receive buffers against a frame
  every 222–260 µs, with the filters wide open. A row that updates late is
  harmless; an ID that appears exactly once in a session can be missed
  altogether, which matters for one-shot events and not for anything periodic.
- **The vehicle-type key trusts the VDS to encode trim.** It does on the cars
  this was built against, but the VDS is manufacturer territory — where a maker
  does not put the series in it, "unique by vehicle type" is broader than it
  reads, and a shared tag can be wrong on a car that shares the key. The VIN
  override is the answer, which is why it is always offered.
- **Automatic VIN identification needs write mode**, because mode 09 PID 02 is a
  request. Remembering the last VIN and accepting a typed one keeps the grid
  usable while passive, but the *automatic* half of "recognises which car it is
  plugged into" is only automatic once you have allowed transmission at least
  once for that car.

## Power

The node draws about **64 mA** as it stands, against a 20–30 mA target. The
firmware already runs at 80 MHz, advertises at 100 ms and transmits at −12 dBm;
`docs/power-budget.html` has the full tally, the three-step ladder down, and the
measurement plan. Short version: light sleep is the step that matters, and the
TJA1050's 13 mA — with no sleep mode and no published typical — is what stops
the last stretch being a firmware problem.

## Verification

    make check                  # firmware suites + app analyze + app tests
    make -C src/test/host check # firmware only

Four suites, 235 firmware checks and 51 app tests, none of which needs
hardware. The shim in
`src/test/host/shim/` must agree with the real driver on type *identity*, not
just on width -- it once typedef'd `INT32U` to `uint32_t`, which made the
`readMsgBuf` mismatch described below impossible to reproduce here: both suites
passed and the board rejected the same source. A shim more permissive than the
thing it stands in for cannot fail the way the real build fails.

A second rule the shim has to follow, learned the same way: it must define
every name the sketches use, including the ones that look like they come for
free. `leader.ino` names pins as `D2`/`D10`/`D13` rather than as bare integers,
and until those constants were added to `shim/Arduino.h` the integration suite
did not compile at all -- so the whole thing reported as one build error rather
than as 44 failures, which is a much easier failure to walk past. The values
mirror Arduino's remapped block (`Dn == n`), not Espressif's, because that is
the core the board is built with.

- **unit** -- ISO-TP frame bytes, flow control, block size and STmin pacing,
  the timeout paths, DTC and PID codecs, and the MCP2515 mask/filter register
  encoding.
- **busmode** -- the bus mode and the sniffer, neither of which needs a sketch:
  that a default-constructed `BusMode` is passive, that a transmit issued anyway
  never reaches the bus, that a controller refusing the mode falls back to
  listen-only rather than staying write, that the mode survives a filter
  rewrite, and -- the one worth having -- that a slow-changing ID is not starved
  by a fast one.
- **reset** -- the two-stage BLE reset trigger: the press window across a
  `millis()` rollover, the ignition gate, idempotent arming (asserted on the
  *write count*, not just the flag, because a toggle that rewrites the same
  value burns flash on every fob press), and the power-cut-between-stages case
  that the whole feature exists for.
- **integration** -- the three real sketches compiled unmodified and run
  against each other on a simulated bus, exchanging actual transactions. It now
  opens by proving the node boots passive: a `scan` puts nothing on the wire,
  and the frame count either side of it is the assertion. The shim models the
  MCP2515's operating mode for that -- including `begin()` leaving the chip in
  loopback, which is what `mcp2515_init()` actually does and what would
  otherwise let a forgotten `setMode()` pass on the host and fail on the board.

The app's own tests cover the pieces a screen would only hide: what counts as a
change, what the noise filter does to a row and what "recoverable" means, VIN
decoding and the two tag scopes, and the seven-versus-eight-byte state packet.

## Addressing

Standard ISO 15765-4, so nothing changes between the bench and a real car:

| ID | Meaning |
|---|---|
| `0x7DF` | functional request -- every ECU answers |
| `0x7E0`+n | physical request to ECU n |
| `0x7E8`+n | ECU n's response |

500 kbit/s, 11-bit identifiers, every frame padded to DLC 8.

## Three traps in mcp_can 1.5.1

Verified against the installed source, and all three are silent failures:

1. `begin(MCP_ANY, ...)` **disables the acceptance filters entirely.** Use
   `MCP_STDEXT` or the filter calls do nothing.
2. `init_Mask` / `init_Filt` do **not** take an 11-bit ID the way `sendMsgBuf`
   does. They read the standard ID from bits 16-26, so masks and filters must
   be shifted left by 16. `init_Mask(0, 0, 0x7FF)` writes a mask of *zero*,
   which accepts every frame on the bus.
3. The low 16 bits of a standard-ID mask are not ignored -- the MCP2515 reuses
   them to filter on the first two data bytes. Leave them clear.

`canObdSetFilters()` in `src/libraries/CanObd/CanObd.h` handles all three.

A fourth, toolchain rather than library, and this one is easy to get exactly
backwards: `readMsgBuf` takes `INT32U *`, and `mcp_can_dfs.h` defines that as a
bare `#define INT32U unsigned long` -- on every target, with no width test
behind it. On the ESP32 `uint32_t` is `unsigned int`, which is a *different
type* from `unsigned long` even though both are 32 bits, and a pointer to one
does not convert to a pointer to the other. So passing `uint32_t *` is a hard
compile error:

    invalid conversion from 'uint32_t*' {aka 'unsigned int*'}
                         to 'long unsigned int*' [-fpermissive]

Declare receive IDs as **`INT32U`** -- the library's own spelling, which stays
right whatever the toolchain thinks `uint32_t` is. Only `readMsgBuf` is
affected; `sendMsgBuf`, `init_Mask` and `init_Filt` all take `INT32U` *by
value*, where the same mismatch is a silent, correct integer conversion.

## Next

The CAN front end. Replacing the MCP2515 is now the thing that unblocks
everything else: it is the 23 mA the power budget cannot reach, it is why the
reset trigger is wired but deaf, and until it lands the fob and ignition frame
IDs cannot be captured at all -- `sniff on` is now the tool that would capture
them, and it is pointed at the wrong bus. The body network this car puts the fob
on is 125 kbit/s on A6/A16, against a controller initialised at 500 on A17/A7.
That is a second front end, not a filter setting.

Sleep with wake-on-bus-activity is the property to select for -- without it,
listening while parked and hitting 20-30 mA remain mutually exclusive.
