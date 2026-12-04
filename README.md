# scanhippo

An OBD-II diagnostic tool: an Arduino Nano ESP32 on the car's CAN bus — its own
TWAI controller driving a TJA1051T/3 transceiver — feeding a phone app over
Bluetooth LE. Hardware and software live in one repository.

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

### The leader's own pins

Arduino pin numbers on the left, raw GPIO on the right, because the difference
matters: every ESP-IDF call — `driver/twai.h`, `esp_sleep.h`, `driver/gpio.h` —
takes the **GPIO** number and does not go through the Nano ESP32's pin remap.
Hand one of them `D9` and you configure GPIO 9, which is the red LED. `setup()`
prints what it resolved and `can` reprints it on demand; read that rather than
this table.

| Pin | GPIO | Function |
|---|---|---|
| D3 | 6 | Button — toggle ECU 0's lamp (follower1, 0x7E0/0x7E8) |
| D4 | 7 | Button — toggle ECU 1's lamp (follower2, 0x7E1/0x7E9) |
| D5 | 8 | LED green — something was acknowledged |
| D6 | 9 | LED red — a fault; dark 5 s later, the record kept until `can clear` |
| D7 | 10 | BLE bond-reset jumper, held 3 s |
| D8 | 17 | Accessory sense, **active low** — A20 on the car connector |
| D9 | 18 | TJA1051 RXD |
| D10 | 21 | TJA1051 TXD |
| D11 | 38 | TJA1051 S (silent), driven high whenever the bus is passive |

**On a bench, ground D8 or the leader will park itself.** The pin has a pull-up,
so an unwired accessory line reads "off", which is correct in a car and means
"stop talking to the bus" — the node forces listen-only about a second after
boot and transmits nothing. `setup()` warns when it sees this. Set `ACC_PIN` to
`-1` on a rig with no accessory line and the node never parks.

D2, D12 and D13 are free — they were the MCP2515's interrupt line and SPI bus.
D2 is RTC-capable and is where a transceiver load switch would go, if the
parked current ever has to come down (see `## Power`).

The transceiver is an **Adafruit CAN Pal (5708, TJA1051T/3)**: 3.3 V in, its own
charge pump for the 5 V the transceiver wants, and V_IO holding the logic at
3.3 V — so nothing drives 5 V into a GPIO and the level-shifting the MCP2515
module needed is gone. Its on-board termination switch goes **on** at the two
ends of the bus and **off** on anything in the middle.

## Layout

    docs/       circuit design notes and generated schematics
    images/     the StarLink connector and the microphone 5V jumper
    website/    the project's public page -- served from hippoherd.com
    src/
      app/          the Flutter app — iOS, Android, macOS
      sketches/     Arduino sketches
        leader/       the tester -- Nano ESP32, goes in the car
        follower1/    bench mock ECU #0, "engine", and the
                      vehicle simulator: 50 ids          (test rig only)
        follower2/    bench mock ECU #1, "transmission"  (test rig only)
      libraries/
        CanObd/       ISO-TP transport + OBD-II codecs, shared by all four
                      plus the two controller front ends: TwaiBus (the leader,
                      ESP32-S3 native CAN) and CanObd.h's MCP2515 filter
                      arithmetic (the ATmega nodes)
                      plus the BLE access layer: BleAccess, BleConsole,
                      ResetTrigger, CanFrame
                      plus the bus mode and frame sniffer: BusMode, Sniffer

`IsoTp` and `BusMode` are templated on the driver rather than naming one, which
is what lets the leader move to TWAI while the three ATmega nodes stay on the
MCP2515 — deduction picks the right one at each call site, with no vtable on a
part with 2 kB of SRAM. `follower1` and `follower2` needed no edit for the
change.
      test/host/    host verification: no board, no Arduino toolchain
      tools/        link-libraries.sh

The two followers are scaffolding. They exist so the hard
paths -- segmented responses, several ECUs answering one broadcast, an ECU that
stays silent, a bus busy enough to need filtering -- can be exercised on a desk
instead of on a driveway. They are not part of the shipped product.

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
                     # then run hippoherd's generator, which fills the page's
                     # changelog and previous/next slots above its footer

That is the only direction the copy ever goes. hippoherd's generator skips
that one directory rather than overwriting it (`externalSite` in its
`content/hippos.mjs`), so do not hand-edit the copy that lands there -- the
next `make site` replaces it with `rsync --delete`. Commit and push in
hippoherd afterwards; its Pages workflow deploys.

The page is the story above, told for a reader who has not seen this file:
the repair, the wiring, what the A side exposes, and links to the sketches.
It deliberately offers nothing to download.

Each change gets a line in `CHANGELOG.md`, under Unreleased, in the commit that
makes it; `make release` turns Unreleased into the version's section (the
standalone iOS build that used to be `make release` is now `make ios-release`).
hippoherd.com shows the changelog under "What's changed".

## Setup

    ./src/tools/link-libraries.sh          # symlink CanObd into ~/Documents/Arduino/libraries

Also install **mcp_can** by Cory J. Fowler from Library Manager. The leader no
longer needs it — it drives the ESP32-S3's own CAN controller — but the three
ATmega nodes still do.

Then flash `leader` to the Nano ESP32 and `follower1` / `follower2` to the
spare Nanos. That gives you OBD-II transactions straight away; `follower1` also
carries the vehicle simulator, off at boot and started with `sim 0 1` from the
leader when you want ambient traffic. Keep `follower2` (0x7E9) running beside
it either way, for its ACK bits rather than its replies. See below. Open the
leader's serial monitor at 115200 and type `help`.

## The app

    make debug      # run on an attached device, tethered to this Mac
    make install    # put a standalone release build on the phone
    make release VERSION=x.y.z   # CHANGELOG.md + pubspec version, commit, tag, push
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
  means the CAN half stays powered, in a car with a history of flat batteries.
  Wake-on-bus-activity would preserve both, but it needs a transceiver with a
  standby pin and the TJA1051T/3 fitted does not have one — the swap happened
  and this is the property it did not buy. See `## Power` for the two parts
  that would.

## Listen-only by default

The node boots **passive** and stays that way until somebody asks otherwise.
The controller is installed in `TWAI_MODE_LISTEN_ONLY`, which is not a software
convention: the protocol engine is disconnected from the bus and drives nothing
at all — no transmitted frames, **no ACK bits**, no error frames. A bus analyser
on the same wires cannot tell this node is attached. The TJA1051's own `S` pin
is asserted alongside it, so the transceiver's transmitter is disabled too:
two independent locks, neither relying on the other being right.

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
   say why, not to be the wall — gating the transmit in software would leave
   the controller ACKing every frame it accepted, and a node that ACKs is a node
   that is participating. (It also hides a real failure: on a bus where this is
   the only listener, its ACK is what stops the actual transmitter
   error-flagging.) On TWAI this is stronger than it was on the MCP2515:
   `twai_transmit()` returns `ESP_ERR_NOT_SUPPORTED` in listen-only and refuses
   the call outright, rather than queueing a frame that never leaves.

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

**The ordering trap this section used to describe is gone.** On the MCP2515
`mcp2515_init()` ended with `mcpMode = MCP_LOOPBACK` and left the chip there,
and `init_Mask`/`init_Filt` walked it through configuration mode and back — so
the mode had to be re-asserted after `begin()` **and** after every filter
change, and a sketch that forgot received nothing and looked unwired.

On TWAI the window cannot exist. Mode and acceptance filter are both fixed at
`twai_driver_install()` and there is no runtime setter for either, so changing
one is a full stop → uninstall → install → start carrying both. `canApplyFilters()`
still does the two together, and `TwaiBus` makes each setter idempotent so that
`BusMode` re-asserting a mode it already holds — which it does, often — costs
nothing instead of tearing the controller down. The integration suite keeps the
assertion that opening the filters leaves the node in write mode, because
"sniffing quietly made the node passive" is a real failure whatever the
mechanism.

### The read-only toggle, in both apps

Both builds get a **read-only toggle** in Settings, defaulted on, and a small
translucent **status badge** in the top-right corner of the main screen. Two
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

**Tapping the badge flips the mode**, without leaving the screen. It reads as a
status light and behaves as a switch, which is a real tension — the defence is
that the trip to Settings and back was three steps around the one thing most
likely to be changed while standing at a car, and the gear icon two inches away
still goes to the same page. There is no confirmation on the way into write
mode: the board is what refuses, it refuses out loud with a reason, and the
change is one more tap to undo. When there is nothing to toggle — no connection,
or a board with no mode to report — the tap opens Settings instead, where the
disabled switch already explains which of the two it is in full sentences.

Nothing about the tap moves the icon. It draws the board's state and only that,
so a tap is a request: the badge shows a spinner until the verdict arrives (out
of band, up to three seconds — see the trap below), then moves, or does not move
at all and puts the board's reason in a snackbar.

### The accessory dot

Underneath it, a second and much simpler indicator: green when the car's
accessory line is live, muted and translucent when it is not.

It reports the **line**, not the node's `parked` flag. The two differ on purpose
and the difference is the whole reason this is worth drawing — a node cannot
park while a phone is connected, so with the app open `parked` is false almost
always and would read "on" permanently. What the line says instead is whether
the car has power, which is a thing the board knows and the person holding the
phone under a dashboard often does not.

The pair says something neither says alone. Only parking forces listen-only, and
a connected phone prevents parking, so **a bolt above a dimmed dot is a real and
reachable state**: the car is off and the board is still allowed to transmit,
because this app is what is holding it awake.

It is the *debounced* line — the same one-second value parking decides on, not
the raw pin. Cranking drops the accessory line for a few hundred milliseconds,
and an indicator that blinked off on every engine start would put the failure
`ACC_DEBOUNCE_MS` exists to prevent straight back on the phone. The host
integration suite asserts both halves at the same dropout: the icon does not
blink, and a sustained loss does get through.

There is no third state and no question mark. Firmware without the ninth state
byte gets **no dot at all** — a smaller lie than a green one nobody reported,
and a smaller design than a glyph that vanishes the moment the board is
reflashed. A board built with `ACC_PIN = -1` has no sense line, reads live by
construction and never parks, and shows green: correct for a bench rig that is
powered whenever it is on.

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

Eight fixed byte columns so a changing byte stays in the same place, an ID that
links to that identifier's own page, and the tag if there is one. A changed byte
lights green and fades back over three seconds, **per byte rather than per row**,
because knowing *which* column answered the pedal is most of the information.

**A row is one distinct payload an identifier has been seen holding**, not one
row per identifier, and rows are in the arrival order of their first sighting.
That sounds like more rows, and with nothing hidden it is. What it buys is what
happens when a behaviour is switched off.

#### Per-byte classification

The first version of this asked one question of a whole message — did anything
move? — and on a real bus the answer is always yes, so it hid everything. Worse,
it hid the interesting messages first: a lock-state heartbeat whose payload
barely moves still carries a sequence counter, and the counter alone made the
row look like chatter. Press unlock on the fob and the byte that answered had
already been filtered away.

So the question is asked of each byte position instead, independently, and the
answers compose. Six classes, cascading, first match wins:

| Class | Test |
|---|---|
| `constant` | one distinct value, ever |
| `binary` | exactly two |
| `counter` | steps by one and wraps at its own width |
| `enumerated` | three to eight values — a gear position, a door state, a mode |
| `checksum` | many values, and consecutive ones effectively independent |
| `continuous` | many values, moving in small steps — something with inertia |

Below six sightings a byte is `unclassified` and stays raw. Classifications are
**revisable, never frozen**: a byte that looks binary over six frames can prove
enumerated at frame forty, and a coolant temperature that sat on two values at
idle becomes continuous once the engine warms.

**Checksum against continuous is decided by step size, not by value range.** A
sensor is physically constrained — a coolant temperature cannot jump from 0x12
to 0xC8 and back between two frames — so its deltas cluster near zero however
wide its range. A checksum has no such constraint, and two independent random
bytes differ by `(n²−1)/3n` on average, which for `n = 256` is **85.33**. A
running mean of the absolute delta separates them at 40, and nothing needs a
histogram. The checksum is found wherever it sits rather than assumed to be the
last byte, because it usually is and occasionally is not.

Two places depart from the obvious reading, and each is here because the obvious
way round produces a classifier that fails on a real car rather than on the
bench:

- **Counter is tested before enumerated.** A Honda powertrain counter is two
  bits wide, so it takes four values, lands inside the enumerated band and would
  never reach the counter test. A two-bit sequence counter on a heartbeat is
  exactly what this feature was built to see through.
- **A counter wraps to the lowest value it takes, not to zero.** Counters are
  routinely packed into part of a byte whose remaining bits are a fixed
  signature, so the byte runs `0xA0..0xAF` and wraps to `0xA0`. A zero-wrap rule
  scores every wrap as a miss and the byte never classifies at all.

And one rule comes from the transport rather than from the data: **a byte that
has been seen once and has not moved for ten seconds is constant.** `Sniffer.h`
sends a row only when its payload moves, so a wholly static identifier arrives
exactly once — and would sit at `unclassified` for the whole session,
unhideable, despite being the most settled thing on the bus.

#### Class filters

One chip per class, lit meaning shown, and **nothing is hidden until you hide
it** — the opposite of the toggle it replaces, whose failure mode was draining
away the row you were looking for.

Switching a class off **blanks** every byte that holds it. That is the mechanism,
not decoration: two payload states that differed only in a blanked byte now read
identically, so they collapse into one row with a `×n` beside it. Blank enough
and an identifier that never stops chattering folds to a single line; blank every
byte it carries and the line has nothing left to say, so it goes. Turning the
class back on un-collapses exactly what it merged — nothing was ever thrown away.

**A byte that breaks its own established pattern is forced back on screen for
three seconds whatever the chips say**, lit amber, and its row is pinned against
ageing out. This is the part that makes the workflow reliable, because
reclassification alone is not enough: a counter that skips is still a counter,
and a constant that gains a second value becomes binary — which you may also
have hidden. A `checksum` is the one class that cannot violate, having no
pattern to break, and its tooltip says so.

Payload states that have not recurred for 60 seconds drop out of the grid, so it
describes what the bus is doing rather than what it used to do. Pinned ones never
do.

#### The per-identifier page

The ID in the grid is a link. Behind it: every distinct payload that identifier
has been seen holding, newest first, read as a diff so the column that moved is
obvious — and **not** aged out, because this is where you go to study something
the grid has moved on from.

Each column header carries its classification as a dropdown, with `Auto` to hand
it back. **A manual override sticks** — the classifier will not quietly take it
back as frames arrive — and is marked as manual so nobody later mistakes a
decision for an inference. Overrides are filed against the vehicle exactly as
tags are, at both scopes and with the same precedence, and resolved *per byte*:
a VIN-scoped correction to byte 6 does not discard what the vehicle-type library
knows about bytes 0 to 5.

Naming an identifier lives here too, rather than on the grid row. With several
rows sharing an identifier, a tap on any one of them opening a rename dialogue
for all of them was no longer honest about what it was editing.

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

## The bench vehicle

The grid's claim is that a manual filter strips the chatter and leaves the one
message that answered the pedal. Neither follower can test that: they speak only
when spoken to, and the grid's whole problem is traffic nobody asked for. A car
can test it, at 3am, on a driveway, once.

So `follower1` is a fake vehicle as well as a mock ECU. Fifty-two identifiers on
their own intervals, phase-staggered, in seven categories chosen because each one
lands differently on the grid:

| Category | IDs | What it proves |
|---|---|---|
| static | 10 | must **survive** the filters. If one vanishes, something is broken |
| slow | 11 | steps every 3 s — not chatter, but it will eventually be hidden |
| fast | 14 | every byte, every frame, unrelated to the last. All fourteen must drain away |
| smooth | 6 | bytes 0–3 sweep, 4–7 frozen. **Continuous against checksum**: the two are told apart by step size, and a bench of pure noise could not test that |
| counter | 3 | frozen payload, rolling counter, never looks idle — the old filter's blind spot, kept to prove the classifier sees through it |
| heart | 2 | **four behaviours in one frame**: sweep, rolling code, constants, counter, checksum. The case a message-level verdict cannot describe |
| event | 5 | rows that arrive between 1.4 s and 7.2 s in, long after the session opened |
| brake | 1 | the headline case |

The counter and heartbeat identifiers transmit at 1.2–2.6 s where a real one runs
at 50 Hz, and that is a bench compromise rather than realism: the leader hands a
busy identifier a line about every 500 ms, so a counter faster than that reaches
the app having advanced by twenty-odd and cannot be recognised as one at all. See
the weaknesses section — the compromise does not travel to a car.

Everything is driven from one PROGMEM table — id, DLC, period, behaviour — so
adding a message is one row. That table is 1092 bytes, and putting it in flash
rather than RAM is not a flourish: built both ways for `arduino:avr:nano`, the
generator alone is 830 bytes of SRAM (40%) against 1880 (91%, leaving 168 bytes
of stack). With the ECU folded in beside it, the whole sketch measures **1157
bytes of SRAM (56%), 891 left for stack**, and 18,848 bytes of flash (61%).

**The load is computed from the table, not written down.** A standard 11-bit
frame is 47 + 8·DLC bits including the 3-bit intermission — 111 bits at DLC 8, so
222 µs at 500 kbit/s — and worst-case stuffing adds ⌊(33 + 8·DLC)/4⌋, taking it
to 135 bits and 270 µs. The table offers **755 frames/s**, which is **16.6%** of
the bus unstuffed and **20.2%** at the stuffing worst case. `dump` prints those
figures by summing the table, so editing a period cannot leave the number lying.

**The brake is the point.** `0x224` goes out every 10 ms whether or not the pedal
is pressed — like a real vehicle, where it is the payload that changes and not
the presence of the message. A 24-count deadband on the 10-bit ADC (2.3% of
travel, six to twelve times the wiper noise) holds byte 0 at a hard zero at rest,
so the frame is bit-for-bit steady and the filter keeps it; turn the pot and the
row lights up green while bytes 2–7 stay frozen beside it. A brake that jittered
while released would be hidden along with the chatter and the test would silently
measure nothing.

**The key fob is two real buttons**, on D6 (lock) and D7 (unlock), each a bare
switch to ground against the ATmega's internal pull-up — `INPUT_PULLUP`, so an
unwired or broken pin rests released instead of floating and inventing presses.
A press sends `0x511`: byte 0 is the button (`0x01` lock, `0x02` unlock), byte 1
a rolling press count, and that is the whole frame.

Three properties are deliberate. It fires on the **press edge**, so holding a
button is one event rather than a frame per loop — the same as a real fob.
It is **debounced at 25 ms**, above the ~15 ms a cheap panel button can chatter
for and far below the ~150 ms floor of deliberate human repetition, so a bounce
is one press and a fast double-press is still two. And it transmits **whether or
not the ambient traffic is running**, which is the case the buttons are most
wanted for: one frame arriving on an otherwise silent bus is the cleanest test
of the sniffer grid there is.

`0x511` is deliberately **not** in the PROGMEM table and deliberately **not**
`0x510`. Not in the table because the table's contract is *id, DLC, period,
behaviour* and a button has no period — keeping it out is what leaves the
fifty-two ids, the 755 frames/s and the 16.6% all true. Not `0x510` because that row's
byte 0 walks `1<<(seq&7)`, which takes the values `0x01` and `0x02` on its own:
sharing the identifier would put phantom fob presses on the bus every seven
seconds and make *did my button work?* unanswerable. `fob lock` / `fob unlock`
on the console does the same thing from the keyboard, for a board with no
buttons soldered on yet.

`0x224` deliberately carries **no rolling counter**, even though the real Toyota
frame at that address does. That behaviour lives in the counter category instead
— `0x1A0`, `0x1A4`, `0x1A8`, frozen payloads with a counter nibble and a Toyota
checksum — so the bench hands you both shapes and you can watch what each does to
the grid. The filter cannot hide those three, ever, and that is the known failure
mode reproduced on purpose rather than avoided.

It answers **mode 09 PID 02** on 0x7DF, so the VIN-scoping and
tags-per-vehicle feature is testable without a car. The VIN it reports,
`4S4BSBNC7G3283471`, has a **valid check digit** — the app flags a bad one, and a
bench rig that permanently showed a warning would train you to ignore the
warning. Its vehicle-type key is `4S4BSBNCG`, the same one the tag-scope table
above works through, so `vin 4S4BSBNC8G3299999` is a different car sharing the
library and `vin 4S4BSBNC4H3200001` is a 2017 that does not.

    help    sim on|off      dump    stats
    pause               pause 0A0      resume
    fob lock            fob unlock
    brake 128           brake pot
    vin                 vin <17 chars>

**The traffic is off at boot**, so `follower1` comes up as a plain ECM and a
session that only wants OBD-II gets a quiet bus. Start it with `sim on` on the
node's own console, or `sim 0 1` from the leader -- service 08, test id `0x02`,
acknowledged the same way the lamp is (`08 02 01` out, `48 02 01` back).
`follower2` answers that request with `7F 08 12`, sub-function not supported,
because it carries no generator: "that node cannot" and "nothing is listening"
should not look alike.

This used to be a separate `simulator` sketch that **replaced** follower1 --
both answer on 0x7E8, and two nodes transmitting one identifier is the single
CAN fault that looks like data corruption rather than like a collision. Folding
it in removes that conflict at its source rather than documenting it.

**follower2 still has to be on the bus, and not for its replies -- for its ACK
bits.** A CAN frame only transmits successfully if another node acknowledges it,
and the leader boots into listen-only, where the controller drives nothing onto
the bus at all, ACK included. The generator plus a passive leader is therefore a
bus with no acknowledger: every frame fails, the transmit error counter climbs,
and the node goes error-passive and then bus-off having put *nothing* on the
wire. Acknowledgement is generated by the protocol engine before acceptance
filtering, so follower2 acknowledges all fifty-two identifiers while its own filters
keep it silent about every one of them.

`mode write` on the leader works too, and costs you the passive default the whole
sniffer story is built on. A third node is the better answer.

**When the grid stays empty**, in order:

| Check | Meaning |
|---|---|
| `stats` on follower1 | `traffic` says whether the generator is even running. Then `frames lost` climbing with `frames sent` at zero means nothing reached the wire — no acknowledger, wrong bit rate, wrong crystal, or missing termination. `frames sent` climbing means the problem is downstream |
| `sniff on` on the leader | without it the filters are mask `0x7F8` / filter `0x7E8`, so **every** generated ID is rejected in silicon before it reaches the console |
| `sniff` on the leader | the counters: `frames seen` at zero confirms the bus is silent rather than the link being the problem |

## Where the bus mode, the sniffer and the bench vehicle are weak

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
- **The bench vehicle's identifiers are invented, and only its *shapes* are
  real.** The period distribution, the counter-plus-checksum form, the sweep
  rates, the DLC variety and the Toyota checksum are drawn from real buses;
  `0x0A0` meaning a front-left wheel speed is not. This matters more than it looks, because the
  VIN is a genuine Subaru pattern with a valid check digit: tag a row here and
  the app will file it under `4S4BSBNCG`, where it will be wrong and shared with
  every real car of that type. Tag the bench vehicle under a VIN you will not meet.
- **The rate limits break counter detection on a real car, and the bench cannot
  show it.** This is the sharpest limitation of the classifier and it is a
  property of the link, not of the maths. With a couple of dozen identifiers
  permanently dirty, the round robin hands each one a line roughly every 500 ms;
  a Honda powertrain counter transmits at 50–100 Hz, so between two lines the
  app receives it has advanced by twenty-odd and wrapped somewhere in the
  middle. It will classify as `checksum` or `enumerated`, never as `counter`.
  The bench counters were slowed to 1.2–2 s so the class is exercised at all,
  and that fix does not travel to a car. **The drop-in:** `Sniffer.h` already
  counts collapsed repeats in `e.hits`. Emit it as a trailing field and the app
  can test `v == (previous + hits) % width` instead of `previous + 1`, which
  works at any bus rate. It costs a wire-format change, a `SniffEvent.parse`
  change and a column in the capture CSV, which is why it has not been done yet.
- **The low byte of a 16-bit signal reads as a checksum.** Honda encodes RPM,
  wheel speeds and steering angle as 12–16 bit big-endian values; the low byte
  cycles the full range constantly, so its mean absolute delta approaches 85 and
  the checksum test claims it. The fix, if it becomes annoying, is to treat
  `(b[i] << 8 | b[i+1])` as a 16-bit word and ask whether *that* moves smoothly.
- **Honda packs the counter and the checksum into the same byte** — two bits of
  counter and four of checksum in the last byte of a powertrain frame. A
  per-byte classifier cannot separate them and will report `checksum` for the
  pair. Sub-byte classification is the real answer and is not built.
- **An additive checksum over a frozen payload is not random.** It moves by
  exactly the same +1 as the counter it protects, so it classifies as a
  `counter`. That is not a bug in the classifier — it is a true description of
  what the byte does — but it means a frame has to carry something genuinely
  moving before its checksum looks like one. `0x1A0` on the bench demonstrates
  the failure and `0x1B0` demonstrates the fix.
- **A `checksum` byte can never bring its own row back.** Having no pattern, it
  cannot violate one, so a frame whose only reaction to a control is its
  checksum stays hidden while that class is off. The chip's tooltip says so.
- **It cannot saturate the bus, so the sniffer's drop behaviour is untested
  here.** The table offers 16.6–20.2%, deliberately: it is ambient traffic, not
  a stress test. One classic Nano transmitting one frame per loop pass is not
  the instrument for reproducing a bus at half load, and the two-receive-buffer
  overflow the sniffer is documented to suffer needs one.
- **Every event ID here repeats.** The case the sniffer can genuinely lose --
  an ID that appears exactly once in a session -- is the one the bench cannot
  stage, because a frame sent once may simply have been dropped and the two
  outcomes are indistinguishable from the grid.
- **The pot is a linear stand-in for a sensor that is not linear.** Real brake
  pressure is nowhere near proportional to pedal travel. Byte 0 is right for
  testing that *a* byte moved and that the row lit up; it is not a model of
  anything, and calibration read off this rig would be fiction.

## Power

The node drew about **64 mA** against a 20–30 mA target. Replacing the front end
removes the MCP2515's share outright: there is no second controller and no
crystal, and the TJA1051T/3 replaces the TJA1050. `docs/power-budget.html` has
the full tally and the measurement plan; the numbers there need re-measuring
against the new board rather than adjusting on paper.

**The board is modified.** The Nano ESP32's 3V3 solder jumper — underside,
between its own step-down converter and the 3V3 rail — has been cut, and the
board is fed regulated 3.3 V on the **3V3 pin** from the supply in
`docs/can-monitor-power-schematics.md`. That was necessary rather than
opportunistic: the supply outputs 3.3 V, VIN wants 6–21 V, and driving 3V3 with
the on-board converter still connected back-feeds the output of an active buck.

It takes the on-board converter's quiescent current out of the sleep floor, by
an amount nobody has measured yet. Three consequences worth carrying around:
**USB alone no longer powers the board**, there is now **no protection** between
that supply and a part whose absolute maximum is 3.6 V, and the whole node's
current is in one 3.3 V lead — which makes every figure below far easier to
measure than it used to be. See the doc for the decoupling this needs at the
pin.

Two things now shape the rest, and both are worth knowing before anyone spends
a week on firmware:

- **The transceiver has no standby.** The TJA1051T/3 has exactly two states,
  Normal and Silent, and Silent only disables its transmitter — the receiver
  stays powered and I_CC barely moves. So the CAN Pal draws its quiescent
  current, roughly **8–10 mA from 3V3** through its charge pump, parked or not.
  That is a hardware floor; no firmware gets under it. Getting under it needs
  either a high-side load switch on the module's supply (D2 is free and
  RTC-capable) or a part that can actually sleep — **SN65HVD230** (370 µA
  standby, receiver alive, native 3.3 V) or **TJA1042T/3**, which is
  pin-compatible with what is fitted and has a real standby with bus wake-up.
- **Light sleep is still the step that matters for the MCU's ~22 mA**, and the
  parked state machine is built for it — but it is compiled out
  (`ENABLE_LIGHT_SLEEP`) pending one bench measurement. This core ships with
  `CONFIG_PM_ENABLE` unset and `CONFIG_BT_CTRL_MODEM_SLEEP` unset, so there is
  no automatic light sleep to hook into and the BLE controller has no sleep
  mode of its own. Sleeping with Bluedroid advertising is *expected* to
  interrupt advertising and drop a live connection. Expected, not measured —
  park the node, try to connect from a bonded phone, and pick a fallback only
  if it fails. See `## Next`.

## Verification

    make check                  # firmware suites + app analyze + app tests
    make -C src/test/host check # firmware only

Six suites, 374 firmware checks and 51 app tests, none of which needs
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
- **twai** -- the leader's controller: the acceptance filter checked
  exhaustively over all 2048 standard identifiers against a set computed a
  different way, the Arduino-pin-to-GPIO remap that has bitten this project
  twice, that a filter or mode change is a reinstall while re-asserting one
  already held is free, and that listen-only refuses the transmit at the driver
  rather than in software.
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
- **simulator** -- the bench vehicle simulator inside follower1, and specifically
  the premises the grid is judged against: that a static frame is bit-for-bit
  identical on every one of six seconds of transmissions, that the brake frame
  is equally steady across the whole ADC deadband and byte 0 is a hard zero,
  that a rolling-counter frame is *never* identical twice and wraps rather than
  sticking, that no millisecond carries more than four frames, and that the
  event rows turn up late. Thirty seconds of bus on top of that, for the
  fixtures the classifier is measured by: that a swept byte averages under 40
  counts between deliveries against the 85 two random bytes would, and that one
  heartbeat frame really does carry a sweep, four constants, a counter and a
  checksum that jumps. The checksum and the VIN check digit are recomputed
  independently rather than read back from the sketch that produced them.
- **integration** -- the three real sketches compiled unmodified and run
  against each other on a simulated bus, exchanging actual transactions. It now
  opens by proving the node boots passive: a `scan` puts nothing on the wire,
  and the frame count either side of it is the assertion. The shims model each
  controller's operating mode for that -- the MCP2515's `begin()` leaving the
  chip in loopback, which is what `mcp2515_init()` actually does, and TWAI's
  refusal to install twice or to transmit in listen-only. Either would otherwise
  let a mistake pass on the host and fail on the board. It closes on the parked
  state machine: that a brief dropout does not park the node, that a sustained
  one does, that parking forces the bus passive rather than trusting it to
  already be, and — at the same dropout — that what the app is told follows the
  debounce rather than the pin, so the accessory dot does not blink off every
  time the engine cranks.

The app's own tests cover the pieces a screen would only hide: the six-way
classification cascade one branch at a time — including a counter packed under a
fixed signature, a two-bit counter that must not be read as an enumeration, and
an override that survives two hundred contradicting frames; the collapsing
rule, asserted byte for byte against the worked example the feature was specified
from; that seeking a replay lands on exactly the grid that playing to the same
point produces, which is what the event timestamps on `ReplaySink` are for; VIN
decoding and the two tag scopes; the state packet at all three of its lengths;
and both status badges — including that each draws nothing rather than a
confident zero for a field its packet was too short to carry.

## Addressing

Standard ISO 15765-4, so nothing changes between the bench and a real car:

| ID | Meaning |
|---|---|
| `0x7DF` | functional request -- every ECU answers |
| `0x7E0`+n | physical request to ECU n |
| `0x7E8`+n | ECU n's response |

500 kbit/s, 11-bit identifiers, every frame padded to DLC 8.

## Three traps in mcp_can 1.5.1 — history, and still live for the followers

The leader no longer uses this library: it drives the ESP32-S3's own TWAI
controller. `follower1` and `follower2` are ATmega328P boards and
still do, so none of this is deleted — but read it as applying to those three,
not to the tester.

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

The CAN front end is **done**. The leader runs on the ESP32-S3's own TWAI
controller with an Adafruit CAN Pal (TJA1051T/3) on D9/D10, and the MCP2515, its
crystal, its interrupt line and the SPI bus are gone from that board. The three
ATmega nodes are unchanged and still on the MCP2515.

What that unblocked, and what it did not:

1. **The 125 kbit/s body bus is now one constant, not a second front end.**
   `TWAI_BITRATE_CONFIG` in `TwaiBus.h` — brp 32 instead of 8, same 20 tq
   structure, same 80.0% sample point — against a controller that needs no
   matching crystal. The fob and ignition frame IDs on A6/A16 are a `sniff on`
   at that rate away. That is the next thing to actually do.
2. **The reset trigger is still deaf, for one fewer reason.** The rail policy
   that dropped the CAN half 60 s after the last request — exactly the parked
   state stage 1 had to listen in — no longer exists; the transceiver is
   powered whenever the board is. What is left is the acceptance filter (a
   choice now: `sniff on` opens it completely) and the bus rate above. Once the
   IDs are captured, `setArmFrame`/`setCancelFrame`/`setIgnitionFrame` can
   finally be called.
3. **Wake-on-bus-activity is still not available**, and the part chosen cannot
   provide it — see `## Power`. That was the property to select for and this
   transceiver does not have it. It is not currently needed, because the parked
   node wakes on the accessory line and on BLE rather than on traffic, but it
   is the reason listening while parked and hitting 20–30 mA are still not the
   same design.

The one open question with a cheap answer: **park the node and try to connect
from a bonded phone.** Everything about light sleep hangs off it, and it is a
five-minute bench measurement that no amount of reading settles.
