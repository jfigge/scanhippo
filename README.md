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

Two suites, 126 checks, neither needs hardware. The shim in
`src/test/host/shim/` must agree with the real driver on type *identity*, not
just on width -- it once typedef'd `INT32U` to `uint32_t`, which made the
`readMsgBuf` mismatch described below impossible to reproduce here: both suites
passed and the board rejected the same source. A shim more permissive than the
thing it stands in for cannot fail the way the real build fails.

- **unit** -- ISO-TP frame bytes, flow control, block size and STmin pacing,
  the timeout paths, DTC and PID codecs, and the MCP2515 mask/filter register
  encoding.
- **integration** -- the three real sketches compiled unmodified and run
  against each other on a simulated bus, exchanging actual transactions.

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

BLE. Everything the leader prints already goes through a single `Print *`, so
moving the console to a characteristic is a one-line change at that seam.
