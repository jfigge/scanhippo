/*
   follower1.ino -- bench ECU #0, "engine control module", and the whole fake
   vehicle around it.

   Two jobs on one Nano, because they were never really separable.

   AS AN ECU it answers OBD-II requests the way a real ECM does: it listens on
   the functional broadcast 0x7DF and on its own physical address 0x7E0, and it
   always replies on 0x7E8.  Live values move, so the leader's polling looks
   like a running engine rather than a constant.  What that proves, which a car
   cannot conveniently prove at 3am on a driveway:

     - segmented responses.  Its DTC list is 8 bytes and its VIN is 20, both
       past the 7-byte ceiling of one CAN frame, so both exercise the full
       First Frame / Flow Control / Consecutive Frame handshake.
     - selective silence.  On a functional request for something it does not
       support it says nothing at all, which is what real ECUs do and what
       trips up testers that wait forever for a reply that is never coming.

   AS A VEHICLE it generates ambient traffic.  The scanner's sniffer grid
   claims it can strip the chatter off a CAN bus and leave the one message that
   answered the brake pedal.  That claim cannot be tested against a mock ECU
   that speaks only when spoken to -- the grid's whole problem is traffic nobody
   asked for.  So this node produces it: fifty-two distinct identifiers on their
   own intervals, phase-staggered so frames interleave rather than arriving in
   bursts, across seven behaviours chosen because each one lands differently on
   the grid:

     static     ten ids whose payload never moves.  These MUST survive the
                filter.  If one of them disappears, the filter is broken.
     slow       eleven ids that step every few seconds.  These are the awkward
                middle: they are not chatter, but they will eventually move and
                be hidden, which is a property worth seeing rather than
                discovering on a car.
     fast       fourteen ids where every byte changes on every frame, and
                changes to a value with no relation to the last one.  This is
                the chatter.  All fourteen must drain away.
     smooth     six ids whose first four bytes sweep and whose last four are
                frozen.  These exist because the grid tells a sensor from a
                checksum by STEP SIZE rather than by range: a wheel speed has
                inertia behind it and moves in small increments, a checksum has
                nothing behind it and lands anywhere.  A bench where every fast
                byte was uniform noise could not tell whether that test worked,
                because both halves of it would look the same.
     counter    three ids that are otherwise static, but carry a rolling
                counter and a checksum.  These were the old noise filter's blind
                spot -- nothing on the vehicle is happening and the row never
                looks idle -- and they are kept to prove the per-byte classifier
                sees through what the filter could not.
     heart      two ids carrying four behaviours in ONE frame: a sweeping value,
                a rolling code, four frozen bytes, a nibble counter and a real
                checksum.  This is the case the whole per-byte design exists
                for, and no other category can produce it: a message-level
                verdict has one answer to give and is wrong about most of the
                row whichever way it gives it.
     event      five ids that appear every few seconds, first one at t+1.4s and
                the last not until t+7.2s, so the grid has to cope with a row
                that turns up long after the session started.

   WHY THE COUNTER IDS ARE SLOW.  They transmit at 1.2 to 2 seconds where a
   real one runs at 50 Hz, and that is a deliberate bench compromise rather than
   realism.  The leader's sniffer collapses on change and rate limits twice --
   25 ms between any two lines, 200 ms per identifier -- so with a couple of
   dozen identifiers permanently dirty the round robin hands each of them a line
   about every 500 ms.  A counter transmitting at 50 Hz reaches the app having
   advanced by twenty-odd and wrapped somewhere in the middle, and no test for
   "steps by one" could see it.  A period longer than that cycle means every
   frame is sent.  On a real car the decimation is still there; see the README.

   Plus the one that matters:

     brake      0x224, transmitted every 10 ms whether or not the pedal is
                pressed -- like a real vehicle, where it is the payload that
                changes and not the presence of the message.  At rest byte 0 is
                a hard zero and the frame is bit-for-bit steady, so the filter
                keeps it; turn the pot and the row lights up green.  That is
                the headline test case, and it is why 0x224 deliberately does
                NOT carry a rolling counter even though the real Toyota frame
                at that address does.  The counter category above is where that
                behaviour lives, so the bench gives you both shapes and you can
                see what each does to the grid.

   WHY ONE NODE AND NOT TWO.  The generator used to live in its own sketch,
   and it could never be run at the same time as this one: both answer as ECU 0
   on 0x7E8, and two nodes transmitting the same identifier is the one CAN
   fault that looks like data corruption rather than like a collision.  Merging
   them removes the conflict at its source rather than documenting it.

   THE KEY FOB is two buttons rather than a generated message.  D6 sends a lock
   press and D7 an unlock press, both on 0x511, both debounced, and both on the
   press edge only -- holding a button is one event, exactly as a real fob
   behaves.  They transmit whether or not the ambient traffic is running, which
   is the case they are most useful in: one frame arriving on an otherwise
   silent bus is the cleanest possible test of the sniffer grid.

   THE TRAFFIC IS OFF AT BOOT.  This node comes up as a plain ECM, so a bench
   session that only wants OBD-II gets a quiet bus.  Start the traffic with
   `sim on` here, or from the leader with `sim 0 1` -- service 08, test id 0x02,
   acknowledged the same way the lamp is.

   YOU STILL NEED A SECOND NODE ON THE BUS.  A CAN frame is only transmitted
   successfully if some other node acknowledges it, and ACK is generated by the
   protocol engine before acceptance filtering -- so follower2 acknowledges all
   fifty of these identifiers while its own filters keep it silent about every
   one of them.  The leader boots in listen-only, where the controller drives
   nothing onto the wire at all, ACK included.  This node alone with a passive
   leader is a bus with no acknowledger: every frame fails, the transmit error
   counter climbs, and it goes error-passive and then bus-off having put
   nothing on the wire.  `stats` is where that shows up -- a lost count that
   outruns the sent count means nobody is acknowledging.  Power up follower2,
   or put the leader in `mode write`.

   HARDWARE
     Arduino Nano (classic, 5V, ATmega328P).  Not the Nano ESP32; this node has
     no BLE and needs none.

     MCP2515  VCC -> 5V,  GND -> GND
              CS  -> D10, SI -> D11, SO -> D12, SCK -> D13, INT -> D2
     LED      D3 -> 220R -> LED anode, LED cathode -> GND
     Pot      10k linear.  Wiper -> A0, ends -> 5V and GND.
     Buttons  D6 -> switch -> GND   key fob LOCK
              D7 -> switch -> GND   key fob UNLOCK
              No external resistors: both pins use the internal pull-up, so
              the switch only ever has to short the pin to ground.

     Bus at 500 kbit/s, 11-bit identifiers, on a properly terminated pair.

   Library: "mcp_can" by Cory J. Fowler, plus CanObd from this repo
            (run src/tools/link-libraries.sh once).

   Serial console at 115200 -- type `help`.
*/

#include <SPI.h>
#include <mcp_can.h>
#include <CanObd.h>

// ---------------------------------------------------------------- config

const uint8_t CAN_CS_PIN  = 10;
const uint8_t CAN_INT_PIN = 2;
const uint8_t LED_PIN     = 3;
const uint8_t BRAKE_PIN   = A0;

// The key-fob buttons, wired to ground and held up by the ATmega's internal
// pull-ups -- so an unwired pin reads HIGH (released) rather than floating and
// inventing presses.  Active low: pressed is LOW.
const uint8_t FOB_LOCK_PIN   = 6;
const uint8_t FOB_UNLOCK_PIN = 7;

// The WWZMDiB modules ship an 8 MHz crystal; the blue "niren" clones are
// 16 MHz.  Getting this wrong does not fail loudly -- it produces a node that
// initialises cleanly and then talks at the wrong bit rate.
#define MCP_CRYSTAL MCP_8MHZ
#define CAN_BITRATE CAN_500KBPS

// ECU index: 0 -> requests on 0x7E0, responses on 0x7E8.  Same address the ECM
// owns on a real car, which is where a tester expects to find the VIN.
const uint8_t MY_ECU = 0;

const uint32_t SERIAL_BAUD = 115200;

// ---------------------------------------------------------------- identity

/*
   The VIN this fake vehicle reports, and it is not arbitrary.

   `4S4BSBNC7G3283471` is a well-formed 2016 Subaru Outback VIN whose CHECK
   DIGIT IS CORRECT -- position 9 computes to 7 under the NHTSA weighting, and
   test_simulator.cpp recomputes it rather than taking this comment's word for
   it.  That matters because the app flags a bad check digit, and a bench rig
   that permanently displayed a warning would train you to ignore the warning.

   Its vehicle-type key -- VIN characters 1-8 plus character 10 -- is
   `4S4BSBNCG`, which is the exact key the README works through for the
   tags-per-vehicle feature.  So typing `vin 4S4BSBNC8G3299999` here produces a
   different car that shares the same type library, and `vin 4S4BSBNC4H3200001`
   produces a 2017 that does not.  Both scopes are reachable from the keyboard.
*/
char vin[18] = "4S4BSBNC7G3283471";

static const char ECU_NAME[] = "ECM-BENCH-NODE-1    ";     // exactly 20

// Supported-PID maps, verified in test/host: bit31 is the first PID of the
// block, bit0 is the last and also means "the next block exists".
const uint32_t PIDS_01_20 = 0x981B8003UL;   // 01 04 05 0C 0D 0F 10 11 1F + 20
const uint32_t PIDS_21_40 = 0x00020001UL;   // 2F + 40
const uint32_t PIDS_41_60 = 0x44000010UL;   // 42 46 5C, chain ends here
const uint32_t INFO_00_20 = 0x40400000UL;   // mode 09: 02 and 0A

// Three stored faults, so service 03 has to segment.
const uint16_t DTCS[] = { 0x0133, 0x0301, 0x0420 };        // P0133 P0301 P0420
uint8_t dtcCount = sizeof(DTCS) / sizeof(DTCS[0]);
bool    milOn    = true;

// ---------------------------------------------------------- message table

/*
   The five payload behaviours.  This is the "payload-generator" column of the
   table below: adding a message is one row, and the row says what the payload
   does as plainly as it says how often it is sent.
*/
enum Kind : uint8_t {
  KStatic = 0,   // never changes -- must survive the noise filter
  KSlow,         // steps once every SLOW_STEP_MS
  KFast,         // every byte changes on every frame -- this is the chatter
  KCounter,      // static, plus a rolling counter and a checksum
  KEvent,        // appears rarely, and moves when it does
  KBrake,        // the pot on A0, in a continuously transmitted frame
  KSmooth,       // sensors that sweep -- the checksum test's other half
  KHeartbeat     // every interesting behaviour at once, in one frame
};

struct MsgDef {
  uint16_t id;
  uint8_t  dlc;
  uint16_t period;      // milliseconds between frames
  uint8_t  kind;
  char     name[15];    // 14 characters plus the terminator
};

/*
   In PROGMEM, and that is not premature.  Measured, by building it both ways
   for arduino:avr:nano:cpu=atmega328:

     table in flash   830 bytes of SRAM, 40%, 1218 left for locals and stack
     table in RAM    1880 bytes of SRAM, 91%,  168 left

   168 bytes is not a tight fit, it is a crash: the ISO-TP send path alone puts
   two 8-byte frame buffers and a 24-byte table row on the stack under an
   interrupt-driven serial ring.  The table is read one row at a time into a
   stack copy, and only when a message comes due.

   (Those two figures are the generator on its own, measured when the table held
   fifty rows.  With the ECU and the fob buttons folded in beside it and the
   table now at fifty-two, the whole sketch measures 1157 bytes of SRAM, 56%,
   891 left, and 18848 bytes of flash, 61% -- still more than five times the
   stack margin the RAM-table variant would have left.)

   The DLCs are deliberately not all 8.  A grid that assumed eight bytes would
   look right on a bench where everything is eight bytes and then mis-render a
   real body-bus frame.
*/
static const MsgDef TABLE[] PROGMEM = {
  // -- static: config and identification.  The filter must never hide these.
  { 0x300, 8, 1000, KStatic,  "ECU_ID_A"       },
  { 0x301, 8, 1000, KStatic,  "ECU_ID_B"       },
  { 0x310, 8, 1000, KStatic,  "HW_PART_NO"     },
  { 0x311, 8, 1000, KStatic,  "SW_PART_NO"     },
  { 0x320, 8, 1000, KStatic,  "CAL_ID"         },
  { 0x321, 8, 1000, KStatic,  "CAL_VERIF_NO"   },
  { 0x330, 8,  500, KStatic,  "OPTION_CODES"   },
  { 0x331, 8,  500, KStatic,  "MARKET_CONFIG"  },
  { 0x340, 6,  500, KStatic,  "TYRE_CONFIG"    },
  { 0x341, 4,  500, KStatic,  "AXLE_RATIO"     },

  // -- slow: sensors that drift.  Byte 0 steps every 3 s, the rest is fixed,
  //    so the row is mostly still and one column moves -- which is exactly the
  //    case where per-byte highlighting earns its keep over per-row.
  { 0x400, 8,  500, KSlow,    "COOLANT_TEMP"   },
  { 0x401, 8,  500, KSlow,    "OIL_TEMP"       },
  { 0x402, 8,  500, KSlow,    "INTAKE_TEMP"    },
  { 0x403, 4, 1000, KSlow,    "AMBIENT_TEMP"   },
  { 0x410, 8, 1000, KSlow,    "FUEL_LEVEL"     },
  { 0x411, 8,  200, KSlow,    "FUEL_PRESSURE"  },
  { 0x420, 8,  200, KSlow,    "BATTERY_VOLTS"  },
  { 0x421, 8,  200, KSlow,    "ALT_LOAD"       },
  { 0x430, 8, 1000, KSlow,    "ODOMETER"       },
  { 0x431, 8, 1000, KSlow,    "TRIP_DISTANCE"  },
  { 0x440, 6,  500, KSlow,    "CABIN_SETPOINT" },

  // -- fast: the ambient chatter the filter exists to strip out.  Real cars
  //    put wheel speeds and steering on 10-20 ms and the torque and airflow
  //    frames on 50, which is why these are not all the same rate: a filter
  //    that only coped with one period would look correct here.
  { 0x0B8, 8,   20, KFast,    "THROTTLE_POS"   },
  { 0x0C0, 8,   20, KFast,    "STEER_ANGLE"    },
  { 0x0C4, 8,   50, KFast,    "STEER_TORQUE"   },
  { 0x0D0, 8,   50, KFast,    "YAW_RATE"       },
  { 0x0D4, 8,   50, KFast,    "ACCEL_LAT"      },
  { 0x0D8, 8,   50, KFast,    "ACCEL_LONG"     },
  { 0x0E0, 8,   50, KFast,    "ENGINE_TORQUE"  },
  { 0x0E4, 8,   50, KFast,    "TRANS_TORQUE"   },
  { 0x120, 8,   50, KFast,    "MASS_AIRFLOW"   },
  { 0x124, 8,  100, KFast,    "IGNITION_ADV"   },
  { 0x130, 8,   50, KFast,    "ABS_WHEEL_ST"   },
  { 0x140, 4,  100, KFast,    "GEAR_SELECT"    },
  { 0x150, 8,   50, KFast,    "ACCEL_PEDAL"    },
  { 0x160, 6,  100, KFast,    "CRUISE_STATE"   },

  // -- smooth: sensors that sweep rather than jump.  Bytes 0..3 are four
  //    triangles at unrelated rates and bytes 4..7 are frozen, so one frame
  //    carries four continuous columns and four constants.
  //
  //    These were KFast until the classifier arrived, and the change is the
  //    point: uniform noise and a physically-constrained sensor are told apart
  //    by *step size*, and a bench where every fast byte was uniform noise
  //    could not tell whether that test worked.  A wheel speed does not jump
  //    from 5 km/h to 200 and back between two frames; random bytes do.
  { 0x0A0, 8,   20, KSmooth,  "WHEEL_SPD_FL"   },
  { 0x0A1, 8,   20, KSmooth,  "WHEEL_SPD_FR"   },
  { 0x0A2, 8,   20, KSmooth,  "WHEEL_SPD_RL"   },
  { 0x0A3, 8,   20, KSmooth,  "WHEEL_SPD_RR"   },
  { 0x0B0, 8,   20, KSmooth,  "ENGINE_RPM"     },
  { 0x0B4, 8,   20, KSmooth,  "VEHICLE_SPEED"  },

  /*
     -- counter + checksum: the old noise filter's known failure mode, kept.
     Bytes 0..5 are frozen, byte 6's low nibble counts 0-15 on every frame,
     byte 7 is the checksum that follows it.  Nothing on the vehicle is
     happening and the row never stops moving.

     THE PERIODS ARE SLOW ON PURPOSE, and they used to be 20, 50 and 100 ms.
     The board's sniffer collapses on change and rate limits twice -- 25 ms
     between any two lines, 200 ms per identifier -- so with a couple of dozen
     identifiers permanently dirty the round robin hands each of them a line
     roughly every 500 ms.  A counter transmitting at 50 Hz therefore reaches
     the app having advanced by twenty-odd, wrapped somewhere in the middle,
     and no test for "steps by one" could ever see it.  A period longer than
     that cycle means the identifier is dirty at most once per visit, so every
     frame is sent and the counter arrives as the counter it is.

     This is a bench fixture, not a fix: a real car's counter still transmits
     at 50-100 Hz and still arrives decimated.  See the README.
  */
  { 0x1A0, 8, 1200, KCounter, "ABS_COUNTED"    },
  { 0x1A4, 8, 1600, KCounter, "EPS_COUNTED"    },
  { 0x1A8, 8, 2000, KCounter, "ACC_COUNTED"    },

  /*
     -- the heartbeat.  One frame carrying four different behaviours at once,
     which is the case the whole per-byte classifier exists for and the one
     thing the categories above cannot produce between them.

     Modelled on a lock-state heartbeat: byte 0 a slowly sweeping value, byte 1
     a rolling code, bytes 2..5 fixed, byte 6 a nibble counter, byte 7 the
     checksum over all of it.

     Byte 1 is why the rolling code is there at all.  An additive checksum over
     an otherwise frozen payload moves by exactly the same +1 as the counter it
     is protecting -- which is what 0x1A0 above does, and why that frame's
     byte 7 reads as a *counter* rather than a checksum.  A checksum only looks
     like a checksum when something underneath it is genuinely moving.
  */
  { 0x1B0, 8, 1400, KHeartbeat, "LOCK_STATE"   },
  { 0x1B4, 8, 2600, KHeartbeat, "IMMO_STATE"   },

  // -- event: rows that arrive late.  Periods are mutually prime-ish so they
  //    do not settle into a pattern that looks periodic to the eye.
  { 0x500, 4, 3000, KEvent,   "DOOR_STATUS"    },
  { 0x510, 3, 7000, KEvent,   "KEY_FOB"        },
  { 0x520, 2, 4000, KEvent,   "TURN_SIGNAL"    },
  { 0x530, 6, 5000, KEvent,   "HVAC_REQUEST"   },
  { 0x540, 8,11000, KEvent,   "DIAG_HEARTBEAT" },

  // -- the brake.  Last, so it is the easiest row to find in a dump.
  { 0x224, 8,   10, KBrake,   "BRAKE_PRESSURE" },
};

const uint8_t MSG_COUNT = (uint8_t)(sizeof(TABLE) / sizeof(TABLE[0]));

static const char KIND_NAMES[][8] PROGMEM = {
  "static", "slow", "fast", "counter", "event", "brake", "smooth", "heart"
};

// ---------------------------------------------------------------- tuning

// How often a slow-changing value steps.  Quantised on purpose: a value that
// moved on every transmission would be indistinguishable from the fast group,
// and the whole point of this category is that it sits still for a while.
#define SLOW_STEP_MS 3000UL

/*
   How finely a KSmooth value is quantised, and how long each byte takes to
   sweep the full range and back.

   40 ms a step with a few hundred steps to a sweep means the byte moves about
   one count at a time on the wire -- which is the property being modelled.  The
   app does not see the wire, though: it sees the sniffer feed, which hands each
   busy identifier a line roughly every 500 ms.  Sixteen seconds for the fastest
   sweep is 510 counts in 16 s, so about 19 counts between two lines the app
   actually receives -- comfortably inside what a physical quantity can do, and
   nowhere near the 85 that two independent random bytes average.

   Four unrelated sweep lengths so the four columns of one frame do not move
   together and read as one wide value.
*/
#define SMOOTH_STEP_MS 40UL
static const uint16_t SMOOTH_SWEEP[4] = { 400, 500, 650, 850 };

// A slow value sweeps up and back over this many steps -- 40 x 3 s = a
// two-minute round trip, slow enough to watch and short enough to see finish.
#define SLOW_SWEEP_STEPS 40

/*
   Phase stagger.

   Every message's first transmission is offset by (index * PHASE_STEP) modulo
   its own period, which spreads each period class evenly rather than firing
   all fifty at t=0 and then in periodic clumps forever after.

   379 is prime and divides none of the periods in the table (10, 20, 50, 100,
   200, 500, 1000, 1200, 1400, 1600, 2000, 2600, 3000, 4000, 5000, 7000,
   11000), so within any one period the
   offsets are a full cyclic walk and no two messages of the same period can
   collide.  Change a period to a multiple of 379 and that guarantee is gone --
   test_simulator.cpp asserts on the resulting burst size, so it would be
   caught rather than merely regretted.
*/
#define PHASE_STEP 379U

/*
   Brake deadband, in ADC counts of 1023.

   A floating or slightly noisy wiper moves 2-4 counts on a Nano's 10-bit ADC.
   24 counts is 2.3% of travel and six to twelve times that noise, so byte 0 is
   a hard zero at rest -- which is the entire premise of the headline test.  A
   brake frame that jittered while released would be hidden by the noise filter
   along with the chatter, and the test would silently measure nothing.

   Integer truncation in the scaling below widens this a little further: the
   output byte does not reach 1 until raw >= 28, about 2.7% of travel.  That is
   free margin and it is left in deliberately.
*/
#define BRAKE_DEADBAND 24
#define BRAKE_ADC_MAX  1023

/*
   The key fob.

   0x511 is NOT in the table above, and that is the design rather than an
   oversight.  The table's contract is "id, DLC, period, behaviour", and a
   button has no period -- it fires when a person presses it.  Keeping it out
   means the whole table's arithmetic (fifty ids, 832 frames/s, 18.3% of the
   bus) stays true, and `dump` still describes every scheduled message.

   It is also deliberately not 0x510, the KEY_FOB row in the table.  That one
   is ambient chatter whose byte 0 walks 1<<(seq&7) -- so it takes the values
   0x01 and 0x02 on its own, which are exactly the lock and unlock codes below.
   Sharing the identifier would put phantom button presses on the bus every
   seven seconds and make "did my button work?" unanswerable.  0x511 is silent
   until somebody presses something.

   The press counter in byte 1 mirrors a real fob's rolling code, and it has
   the same consequence as the counter category: the row never looks idle to a
   noise filter.  That is wanted here -- two presses of the same button should
   be two visible events, not one event and one frame the filter swallowed.
*/
#define FOB_ID          0x511
#define FOB_DLC         3
#define FOB_BIT_LOCK    0x01
#define FOB_BIT_UNLOCK  0x02

/*
   Debounce, in milliseconds.

   A tactile switch settles in 1-5 ms; a cheap panel button can bounce for 15.
   25 ms covers both with margin and is still far below the ~150 ms floor of
   deliberate human repetition, so it cannot swallow a genuine double press.
   Without it one press puts a burst of identical frames on the wire, which is
   indistinguishable from the chatter this whole node exists to help you filter
   out.
*/
#define FOB_DEBOUNCE_MS 25

// Brake-light bit, with hysteresis so it cannot chatter on the threshold.  A
// real switch closes well before meaningful pressure builds, which is why this
// is far below mid-travel: it gives a bit-level change to watch that leads the
// byte-level one.
#define BRAKE_LIGHT_ON  8
#define BRAKE_LIGHT_OFF 4

// ---------------------------------------------------------------- state

MCP_CAN     CAN(CAN_CS_PIN);
IsoTpTx<64> tp;
bool        lampOn = false;

/*
   The traffic generator's master switch, and it is off at boot.

   One flag, not two: the console's `pause`/`resume`, the local `sim on|off`
   and the leader's service-08 request all drive this same bool, so there is
   exactly one answer to "is this node transmitting" no matter who last asked.
   Per-identifier silencing is separate, and lives in MsgState::paused.
*/
bool simOn = false;

/*
   Per-message runtime state.  Eight bytes each, 400 for the table, which is
   what the PROGMEM decision above buys.

     next    when this message is next due, as a millis() stamp
     rng     the fast generator's LCG state, seeded from the index so a bench
             run is reproducible frame for frame
     seq     the rolling counter (KCounter) or the appearance count (KEvent)
     paused  set by `pause <id>` from the console
*/
struct MsgState {
  uint32_t next;
  uint16_t rng;
  uint8_t  seq;
  bool     paused;
};

MsgState state[MSG_COUNT];

int16_t  brakeForce  = -1;            // -1 = read the pot; 0..255 = override
uint16_t brakeRaw    = 0;            // last ADC reading, for `stats`
bool     brakeLight  = false;
uint32_t framesSent  = 0;
uint32_t framesLost  = 0;            // controller refused; see tick()
uint32_t tStart      = 0;
uint8_t  cursor      = 0;            // round-robin scan position

/*
   Fob button state, one slot per button, indexed by the FOB_PINS order below.

   Arrays and an index rather than a struct passed by reference: the Arduino
   build inserts generated prototypes above everything the sketch declares, so
   a function taking a locally-defined struct produces a prototype naming a type
   the compiler has not met yet.  leader.ino needs a whole header to work around
   that; two arrays and a uint8_t need nothing.
*/
static const uint8_t FOB_PINS[2] = { FOB_LOCK_PIN, FOB_UNLOCK_PIN };
uint8_t  fobLastRead[2] = { HIGH, HIGH };
uint8_t  fobStable[2]   = { HIGH, HIGH };
uint32_t fobChanged[2]  = { 0, 0 };
uint16_t fobPresses     = 0;          // rolling; byte 1 of the frame, and `stats`

char    line[48];
uint8_t lineLen = 0;

// ---------------------------------------------------------------- debug out
//
// Each bench node has its own USB serial, and this is what makes a transaction
// readable from the ECU's side rather than only from the tester's: what came
// in, what went back, and -- the case that is otherwise completely invisible
// -- where this node deliberately said nothing.
//
// The tag is never "[ECU n". That spelling belongs to the leader, and
// integration_test.cpp asserts on its ABSENCE to prove the TCM stayed quiet on
// a VIN it does not own. A follower borrowing it would turn that check green
// by accident, which is worse than no check at all.
//
// Only requests and replies are traced, never flow control. FC frames are
// transport bookkeeping rather than anything this node decided, and tracing
// them would put a serial write between a Flow Control arriving and the next
// consecutive frame leaving -- ~8 ms at 115200 for a line this long, spent in
// the one window where the transport is being paced.
static const char DBG_TAG[] = "[ECM] ";

// Compiled in whichever way this is set, so the tracing cannot rot while
// switched off; the branch folds away when it is false.
static const bool DEBUG_FRAMES = true;

static void dbgHex2(uint8_t v) {
  // "0" and not '0': a char literal is an int, it would bind to print(int),
  // and the pad would come out as "48".
  if (v < 0x10) Serial.print("0");
  Serial.print((unsigned long)v, HEX);
}

static void dbgBytes(const char *what, uint32_t id, const uint8_t *d, uint16_t n) {
  if (!DEBUG_FRAMES) return;
  Serial.print(DBG_TAG);
  Serial.print(what);
  Serial.print(" 0x");
  Serial.print((unsigned long)id, HEX);
  Serial.print(" [");
  Serial.print((unsigned long)n);
  Serial.print("]");
  for (uint16_t i = 0; i < n; i++) { Serial.print(" "); dbgHex2(d[i]); }
  Serial.println();
}

// The silent paths. A tester cannot tell "not supported" from "wire fell off",
// and neither can anyone reading a bus trace -- so the node that made the
// decision is the only place the reason can be recorded.
static void dbgSilent(const char *why) {
  if (!DEBUG_FRAMES) return;
  Serial.print(DBG_TAG);
  Serial.print("-- silent: ");
  Serial.println(why);
}

// ---------------------------------------------------------------- printing
//
// Serial.print rather than snprintf: the full formatter is about 1.5 kB of
// flash on an ATmega and this sketch prints numbers in three shapes.  Note
// that every integer is cast before printing -- an unsigned char argument
// promotes to int, and on a platform where that binds to a different overload
// the value comes out as the wrong thing rather than as a compile error.

static void printHex(uint32_t v, uint8_t digits) {
  const char *hex = "0123456789ABCDEF";
  for (int8_t s = (int8_t)((digits - 1) * 4); s >= 0; s -= 4) {
    // A two-character string, not a char: a char literal is an int and would
    // print as its decimal value.  Same trap dbgHex2 above documents.
    char c[2] = { hex[(v >> s) & 0x0F], '\0' };
    Serial.print(c);
  }
}

static void printNumPad(uint32_t v, uint8_t width) {
  uint32_t decade = 10;
  uint8_t  n      = 1;
  while (v >= decade && n < 10) { decade *= 10; n++; }
  for (uint8_t i = n; i < width; i++) Serial.print(" ");
  Serial.print((unsigned long)v);
}

static void printStrPad(const char *s, uint8_t width) {
  Serial.print(s);
  for (uint8_t i = (uint8_t)strlen(s); i < width; i++) Serial.print(" ");
}

// ------------------------------------------------------- bus arithmetic
//
// Both figures below are computed from the table rather than written down, so
// editing a row cannot leave `dump` lying about the load it produces.

/*
   Bit times on the wire for one standard 11-bit data frame.

   Fixed overhead is 44 bits -- SOF 1, identifier 11, RTR 1, IDE 1, r0 1,
   DLC 4, CRC 15, CRC delimiter 1, ACK slot 1, ACK delimiter 1, EOF 7 -- plus
   8 per data byte, plus the 3-bit intermission that must precede the next
   frame.  So 47 + 8*DLC, which is 111 bits for a DLC-8 frame: 222 us at
   500 kbit/s.

   Bit stuffing adds to that.  The stuffed region runs from SOF to the end of
   the CRC, 34 + 8*DLC bits, and a stuff bit is inserted after every five
   identical bits, so the worst case adds floor((33 + 8*DLC)/4) -- 24 bits for
   a DLC-8 frame, taking it to 135 bits and 270 us.  Real payloads land nearer
   8-10 stuff bits; `dump` prints both ends and lets you place the truth
   between them.
*/
static uint16_t frameBits(uint8_t dlc, bool worstCase) {
  uint16_t bits = (uint16_t)(47 + 8 * dlc);
  if (worstCase) bits += (uint16_t)((33 + 8 * dlc) / 4);
  return bits;
}

// Offered frames per second across the whole table, in thousandths so that an
// 11-second event message is not rounded away to nothing.
static uint32_t offeredMilliHz() {
  uint32_t total = 0;
  for (uint8_t i = 0; i < MSG_COUNT; i++) {
    MsgDef d;
    memcpy_P(&d, &TABLE[i], sizeof d);
    total += 1000000UL / d.period;
  }
  return total;
}

// Bus occupancy in tenths of a percent.  Microseconds of wire time per second
// of wall time, divided by 10000.
static uint32_t loadPerMille(bool worstCase) {
  uint32_t us = 0;
  for (uint8_t i = 0; i < MSG_COUNT; i++) {
    MsgDef d;
    memcpy_P(&d, &TABLE[i], sizeof d);
    // bits * 2 us/bit * (1000/period) frames per second, kept in integers.
    us += (uint32_t)frameBits(d.dlc, worstCase) * 2000UL / d.period;
  }
  return us / 1000UL;
}

// ------------------------------------------------------ payload generators

/*
   A constant byte derived from the identifier and the byte position, so no two
   static frames look alike and a row can be recognised on sight without a tag.
   Reproducible across resets, which is what makes "this row did not change"
   a claim you can check between two sessions rather than only within one.
*/
static uint8_t signatureByte(uint16_t id, uint8_t b) {
  return (uint8_t)((id * 7u) + (b * 29u) + 0x5A);
}

// 16-bit LCG.  a-1 is divisible by 4 and c is odd, so by Hull-Dobell the
// period is the full 65536 and no seed can land it in a short cycle.
static uint16_t lcg(uint16_t x) { return (uint16_t)(x * 25173u + 13849u); }

// A triangle over `steps`, so a slow value sweeps up and back rather than
// sawtoothing -- a discontinuity every sweep would read as an event.
static uint8_t triangle8(uint32_t n, uint32_t steps) {
  uint32_t p    = n % steps;
  uint32_t half = steps / 2;
  return (uint8_t)((p < half) ? (p * 255UL / half) : ((steps - p) * 255UL / half));
}

/*
   The Toyota/Lexus checksum, chosen because it is a real one rather than
   invented here: the sum of every payload byte ahead of it, plus both halves
   of the identifier, plus the DLC, truncated to eight bits.  Anyone who has
   reverse-engineered one of these buses will recognise it, and
   test_simulator.cpp recomputes it independently.
*/
static uint8_t toyotaChecksum(uint16_t id, const uint8_t *d, uint8_t dlc) {
  uint8_t sum = (uint8_t)(id & 0xFF) + (uint8_t)(id >> 8) + dlc;
  for (uint8_t i = 0; i + 1 < dlc; i++) sum += d[i];
  return sum;
}

/*
   The brake pedal, in ADC counts, honouring the console override.

   Sampled here rather than on its own timer: analogRead costs about 112 us on
   a 16 MHz ATmega and the frame goes out at 100 Hz, so the whole feature costs
   11 ms of every second.  A separate sampling loop would buy nothing and would
   put the reading a variable age behind the frame that carries it.
*/
static uint8_t readBrake() {
  if (brakeForce >= 0) return (uint8_t)brakeForce;

  brakeRaw = (uint16_t)analogRead(BRAKE_PIN);
  if (brakeRaw <= BRAKE_DEADBAND) return 0;

  uint32_t span = (uint32_t)(BRAKE_ADC_MAX - BRAKE_DEADBAND);
  uint32_t v    = (uint32_t)(brakeRaw - BRAKE_DEADBAND) * 255UL / span;
  return (v > 255) ? 255 : (uint8_t)v;
}

/*
   Build one frame's payload.  Every branch fills exactly `d.dlc` bytes.
*/
static void buildPayload(const MsgDef &d, MsgState &s, uint8_t *out) {
  switch (d.kind) {

    case KStatic:
      for (uint8_t b = 0; b < d.dlc; b++) out[b] = signatureByte(d.id, b);
      break;

    case KSlow: {
      // Each message is skewed by its own identifier so the eleven of them do
      // not all step on the same 3-second boundary, which would look like one
      // event rather than eleven independent sensors.
      uint32_t step = (millis() + (uint32_t)d.id * 37UL) / SLOW_STEP_MS;
      for (uint8_t b = 0; b < d.dlc; b++) out[b] = signatureByte(d.id, b);
      out[0] = triangle8(step, SLOW_SWEEP_STEPS);
      break;
    }

    case KFast:
      // Every byte redrawn, every frame.  Two consecutive frames could in
      // principle come out identical -- one chance in 2^(8*DLC), so once every
      // few thousand years at this rate -- and the filter would simply hide the
      // row one frame later.
      for (uint8_t b = 0; b < d.dlc; b++) {
        s.rng = lcg(s.rng);
        out[b] = (uint8_t)(s.rng >> 8);
      }
      break;

    case KCounter: {
      // Frozen payload, moving frame.  The counter is a nibble rather than a
      // byte because a nibble is the harder case to spot by eye: the upper half
      // of byte 6 never moves, so the column looks half-idle.
      for (uint8_t b = 0; b < d.dlc; b++) out[b] = signatureByte(d.id, b);
      uint8_t cbyte = (uint8_t)(d.dlc - 2);
      out[cbyte] = (uint8_t)((signatureByte(d.id, cbyte) & 0xF0) | (s.seq & 0x0F));
      out[d.dlc - 1] = toyotaChecksum(d.id, out, d.dlc);
      s.seq = (uint8_t)((s.seq + 1) & 0x0F);
      break;
    }

    case KEvent:
      // Moves on each appearance.  A row that arrived late and then froze would
      // be indistinguishable from a static frame the sniffer happened to miss,
      // and those two cases want different reactions from whoever is watching.
      for (uint8_t b = 0; b < d.dlc; b++) out[b] = signatureByte(d.id, b);
      out[0] = (uint8_t)(1u << (s.seq & 0x07));
      if (d.dlc > 1) out[1] = s.seq;
      s.seq++;
      break;

    case KSmooth: {
      // Bytes 0..3 sweep, bytes 4..7 hold. Skewed by identifier and position so
      // four wheel speeds are four different-looking rows rather than one row
      // printed four times.
      for (uint8_t b = 0; b < d.dlc; b++) out[b] = signatureByte(d.id, b);
      const uint32_t step = millis() / SMOOTH_STEP_MS;
      for (uint8_t b = 0; b < 4 && b < d.dlc; b++) {
        const uint16_t sweep = SMOOTH_SWEEP[b];
        out[b] = triangle8(step + (uint32_t)d.id * (b + 1u), sweep);
      }
      break;
    }

    case KHeartbeat: {
      // Constant, continuous, counter and checksum, in that order of column.
      for (uint8_t b = 0; b < d.dlc; b++) out[b] = signatureByte(d.id, b);
      out[0] = triangle8((millis() + (uint32_t)d.id * 37UL) / SLOW_STEP_MS,
                         SLOW_SWEEP_STEPS);
      // The rolling code. Without something genuinely moving under it the
      // checksum below would track the counter by exactly one and classify as
      // a counter -- see the table.
      s.rng  = lcg(s.rng);
      out[1] = (uint8_t)(s.rng >> 8);

      uint8_t cbyte = (uint8_t)(d.dlc - 2);
      out[cbyte] = (uint8_t)((signatureByte(d.id, cbyte) & 0xF0) | (s.seq & 0x0F));
      out[d.dlc - 1] = toyotaChecksum(d.id, out, d.dlc);
      s.seq = (uint8_t)((s.seq + 1) & 0x0F);
      break;
    }

    case KBrake: {
      // Byte 0 pressure, byte 1 bit 0 the lamp, the rest a fixed signature.
      // No counter and no checksum here, deliberately -- see the header.
      for (uint8_t b = 0; b < d.dlc; b++) out[b] = signatureByte(d.id, b);
      uint8_t force = readBrake();

      if (!brakeLight && force >= BRAKE_LIGHT_ON)  brakeLight = true;
      if (brakeLight  && force <= BRAKE_LIGHT_OFF) brakeLight = false;

      out[0] = force;
      if (d.dlc > 1) out[1] = brakeLight ? 0x01 : 0x00;
      break;
    }
  }
}

// ---------------------------------------------------------------- key fob

/*
   Put one fob event on the wire.

   Sent whether or not the traffic generator is running, and that is deliberate.
   The most useful thing this bench can show is a single fob frame arriving on
   an otherwise silent bus -- press the button, watch exactly one row appear in
   the sniffer grid.  Requiring `sim on` first would make the buttons look
   broken on a quiet bus, which is the case they are most wanted for.
*/
static void sendFob(uint8_t bits) {
  uint8_t payload[FOB_DLC];
  fobPresses++;

  payload[0] = bits;
  payload[1] = (uint8_t)fobPresses;                  // the rolling code
  payload[2] = signatureByte(FOB_ID, 2);

  if (CAN.sendMsgBuf(FOB_ID, 0, FOB_DLC, payload) == CAN_OK) framesSent++;
  else                                                       framesLost++;

  Serial.print(F("fob "));
  Serial.print((bits & FOB_BIT_LOCK) ? F("lock") : F("unlock"));
  Serial.print(F(" -> 0x511 press "));
  Serial.println((unsigned long)fobPresses);
}

/*
   True once per press, on the falling edge and only after the reading has held
   still for FOB_DEBOUNCE_MS.

   Edge and not level: a held button is one event, not a frame every pass
   through loop().  A real fob behaves the same way -- holding lock does not
   transmit continuously.
*/
static bool fobEdge(uint8_t i) {
  uint8_t reading = (uint8_t)digitalRead(FOB_PINS[i]);

  if (reading != fobLastRead[i]) {
    fobLastRead[i] = reading;
    fobChanged[i]  = millis();
  }

  // Rollover-safe, same as tick(): millis() wraps every 49.7 days.
  if ((uint32_t)(millis() - fobChanged[i]) > FOB_DEBOUNCE_MS && reading != fobStable[i]) {
    fobStable[i] = reading;
    return (fobStable[i] == LOW);            // the press, never the release
  }
  return false;
}

static void pollFob() {
  if (fobEdge(0)) sendFob(FOB_BIT_LOCK);
  if (fobEdge(1)) sendFob(FOB_BIT_UNLOCK);
}

// ---------------------------------------------------------------- schedule

/*
   Lay the whole table out from `t0`, spreading each message inside its own
   period.  Called whenever the generator starts, and again after anything that
   stalls the loop long enough to leave dozens of messages overdue -- a table
   dump is 50 lines, and at 115200 that is about 175 ms in which nothing is
   transmitted.  Without this, resuming would fire every overdue message back
   to back and put a 50-frame burst on the wire, which is the one shape this
   node exists to avoid producing.
*/
static void scheduleFrom(uint32_t t0) {
  for (uint8_t i = 0; i < MSG_COUNT; i++) {
    MsgDef d;
    memcpy_P(&d, &TABLE[i], sizeof d);
    state[i].next = t0 + (uint32_t)((PHASE_STEP * (uint16_t)i) % d.period);
  }
  cursor = 0;
}

/*
   The one place `simOn` is written.  Starting always re-lays the schedule, so
   however long the generator was stopped -- a second or an afternoon -- it
   resumes staggered rather than dumping the whole backlog onto the wire.
*/
static void setSimTraffic(bool on) {
  if (on && !simOn) scheduleFrom(millis());
  simOn = on;
}

/*
   Send at most one due frame.

   One per pass, and the scan resumes after the message last sent rather than
   restarting at index 0 -- the same round robin Sniffer.h uses, for the same
   reason.  A scan that restarted at zero would serve the 20 ms wheel-speed
   frames at the top of the table first on every pass and could starve the
   brake frame at the bottom under load, which would break the one test this
   whole node exists to support.
*/
static void tick() {
  if (!simOn) return;

  const uint32_t now = millis();

  for (uint8_t k = 1; k <= MSG_COUNT; k++) {
    uint8_t   i = (uint8_t)((cursor + k) % MSG_COUNT);
    MsgState &s = state[i];

    if (s.paused) continue;
    // Unsigned difference cast to signed: rollover-safe, and millis() wraps
    // every 49.7 days.  A bench rig left running over a long weekend is well
    // inside that, but one left plugged in for a month is not.
    if ((int32_t)(now - s.next) < 0) continue;

    MsgDef d;
    memcpy_P(&d, &TABLE[i], sizeof d);

    uint8_t payload[8];
    buildPayload(d, s, payload);

    if (CAN.sendMsgBuf(d.id, 0, d.dlc, payload) == CAN_OK) framesSent++;
    else                                                   framesLost++;

    // The schedule advances whether or not the frame made it.  A real node in
    // that position misses a cycle rather than queueing a retry -- queueing
    // would bunch the retry behind the next scheduled frame and make the jitter
    // worse at exactly the moment it is already bad.
    //
    // Two different failures land here, and on a bench it is nearly always the
    // second: CAN_GETTXBFTIMEOUT, no free transmit buffer, meaning the bus is
    // saturated; or CAN_SENDMSGTIMEOUT, TXREQ never cleared within 2500 us,
    // meaning the frame never completed on the wire.  Nobody acknowledging is
    // the usual reason for the latter -- see the header.  `stats` is the first
    // thing to read when the grid stays empty, because a climbing lost count
    // says the problem is here and a climbing sent count says it is downstream.
    s.next += d.period;
    if ((int32_t)(now - s.next) >= 0) s.next = now + d.period;

    cursor = i;
    return;
  }
}

// ---------------------------------------------------------- simulated data
//
// The ECU half's live values.  Separate from the traffic generator above:
// these answer polled OBD-II requests and move whether or not the bus chatter
// is running, because an ECM that went flat the moment you stopped the noise
// would make the two features look coupled when they are not.

// Integer-only so the ATmega does not drag in the float formatter.
static uint16_t triangle(uint32_t t, uint32_t period, uint16_t lo, uint16_t hi) {
  uint32_t half = period / 2;
  uint32_t p    = t % period;
  uint32_t up   = (p < half) ? p : (period - p);
  return (uint16_t)(lo + ((uint32_t)(hi - lo) * up) / half);
}

static uint16_t simRpm()      { return triangle(millis(), 8000, 780, 3200); }
static uint8_t  simSpeed()    { uint16_t r = simRpm(); uint16_t v = r / 27; return v > 160 ? 160 : (uint8_t)v; }
static uint8_t  simThrottle() { return (uint8_t)triangle(millis(), 8000, 12, 78); }   // percent

// A 60-second warm-up from 20 C to 90 C, then held -- the shape a real
// coolant sensor traces, and the reason PID 05 is worth watching on startup.
static uint8_t simCoolantC() {
  uint32_t t = millis();
  if (t > 60000UL) t = 60000UL;
  return (uint8_t)(20 + (70UL * t) / 60000UL);
}

// ---------------------------------------------------------------- responses

// Appends "<pid> <data...>" for one service 01 PID.  Returns bytes written,
// or 0 if this ECU does not support it.
static uint8_t appendPid(uint8_t pid, uint8_t *o) {
  o[0] = pid;
  switch (pid) {
    case 0x00: { uint32_t m = PIDS_01_20; o[1]=(uint8_t)(m>>24); o[2]=(uint8_t)(m>>16); o[3]=(uint8_t)(m>>8); o[4]=(uint8_t)m; return 5; }
    case 0x20: { uint32_t m = PIDS_21_40; o[1]=(uint8_t)(m>>24); o[2]=(uint8_t)(m>>16); o[3]=(uint8_t)(m>>8); o[4]=(uint8_t)m; return 5; }
    case 0x40: { uint32_t m = PIDS_41_60; o[1]=(uint8_t)(m>>24); o[2]=(uint8_t)(m>>16); o[3]=(uint8_t)(m>>8); o[4]=(uint8_t)m; return 5; }

    // Monitor status: bit 7 of A is the MIL, bits 0-6 the stored fault count.
    // Only that first byte is modelled honestly here; the readiness bits in
    // B/C/D are plausible filler, not a simulated monitor.
    case 0x01: o[1] = (uint8_t)((milOn ? 0x80 : 0x00) | dtcCount);
               o[2] = 0x07; o[3] = 0x00; o[4] = 0x00; return 5;

    case 0x04: o[1] = (uint8_t)(((uint16_t)simThrottle() * 255) / 100); return 2;  // load
    case 0x05: o[1] = (uint8_t)(simCoolantC() + 40);                    return 2;
    case 0x0C: { uint16_t q = simRpm() * 4;                                        // quarter-rpm
                 o[1] = (uint8_t)(q >> 8); o[2] = (uint8_t)(q & 0xFF); return 3; }
    case 0x0D: o[1] = simSpeed();                                       return 2;
    case 0x0F: o[1] = 25 + 40;                                          return 2;  // intake air
    case 0x10: { uint16_t maf = (uint16_t)(simRpm() / 4);                          // g/s * 100
                 o[1] = (uint8_t)(maf >> 8); o[2] = (uint8_t)(maf & 0xFF); return 3; }
    case 0x11: o[1] = (uint8_t)(((uint16_t)simThrottle() * 255) / 100); return 2;
    case 0x1F: { uint16_t s = (uint16_t)(millis() / 1000UL);
                 o[1] = (uint8_t)(s >> 8); o[2] = (uint8_t)(s & 0xFF); return 3; }
    case 0x2F: o[1] = (uint8_t)((78 * 255) / 100);                      return 2;  // fuel level
    case 0x42: { uint16_t mv = 13800 + triangle(millis(), 5000, 0, 200);           // millivolts
                 o[1] = (uint8_t)(mv >> 8); o[2] = (uint8_t)(mv & 0xFF); return 3; }
    case 0x46: o[1] = 22 + 40;                                          return 2;  // ambient
    case 0x5C: o[1] = (uint8_t)(simCoolantC() - 5 + 40);                return 2;  // oil
    default:   return 0;
  }
}

static void sendNegative(uint8_t svc, uint8_t nrc) {
  uint8_t r[3] = { OBD_NEGATIVE_RESPONSE, svc, nrc };
  dbgBytes("tx", OBD_RSP_ID(MY_ECU), r, 3);
  tp.send(CAN, r, 3);
}

static void handleRequest(const uint8_t *d, uint8_t n, bool functional) {
  if (n < 1) return;
  uint8_t svc = d[0];

  // One transaction at a time, exactly like a real ECU.
  if (tp.busy()) {
    if (!functional) sendNegative(svc, OBD_NRC_BUSY_REPEAT_REQUEST);
    else             dbgSilent("busy with another transaction");
    return;
  }

  uint8_t  out[64];
  uint16_t len = 0;

  switch (svc) {
    case OBD_SVC_CURRENT_DATA: {
      if (n < 2) return;
      out[len++] = OBD_POSITIVE(svc);
      // J1979 allows up to six PIDs in one request; answering them together
      // is what makes a fast dashboard possible.
      uint8_t answered = 0;
      for (uint8_t i = 1; i < n && i <= 6; i++) {
        uint8_t w = appendPid(d[i], out + len);
        if (w) { len += w; answered++; }
      }
      if (!answered) {
        // Silence on a broadcast is the correct answer for "not mine".
        if (functional) { dbgSilent("no requested PID is supported here"); return; }
        sendNegative(svc, OBD_NRC_REQUEST_OUT_OF_RANGE);
        return;
      }
      break;
    }

    case OBD_SVC_STORED_DTC: {
      out[len++] = OBD_POSITIVE(svc);
      out[len++] = dtcCount;                       // the CAN variant carries a count
      for (uint8_t i = 0; i < dtcCount; i++) {
        out[len++] = (uint8_t)(DTCS[i] >> 8);
        out[len++] = (uint8_t)(DTCS[i] & 0xFF);
      }
      break;                                       // 8 bytes -> segmented
    }

    case OBD_SVC_CLEAR_DTC:
      dtcCount = 0;
      milOn    = false;
      out[len++] = OBD_POSITIVE(svc);
      break;

    /*
       Service 08 carries two test ids on this node, so the subfunction is a
       switch rather than the single equality test it used to be.  The shape of
       each arm is the same and it is the shape that matters: act, then echo
       the state actually reached -- never the state that was asked for.  The
       leader commits its model of the bus on that echo, so an arm that echoed
       its argument would let a node that failed to act still look obedient.
    */
    case OBD_SVC_CONTROL: {
      if (n < 3) {
        if (functional) { dbgSilent("control request too short"); return; }
        sendNegative(svc, OBD_NRC_SUBFUNCTION_NOT_SUPPORTED);
        return;
      }

      switch (d[1]) {
        case OBD_TID_INDICATOR_LAMP:
          lampOn = (d[2] != 0);
          digitalWrite(LED_PIN, lampOn ? HIGH : LOW);
          out[len++] = OBD_POSITIVE(svc);
          out[len++] = OBD_TID_INDICATOR_LAMP;
          out[len++] = lampOn ? 1 : 0;             // acknowledge the new state
          break;

        case OBD_TID_SIM_TRAFFIC:
          setSimTraffic(d[2] != 0);
          out[len++] = OBD_POSITIVE(svc);
          out[len++] = OBD_TID_SIM_TRAFFIC;
          out[len++] = simOn ? 1 : 0;
          break;

        default:
          if (functional) { dbgSilent("control subfunction not supported"); return; }
          sendNegative(svc, OBD_NRC_SUBFUNCTION_NOT_SUPPORTED);
          return;
      }
      break;
    }

    case OBD_SVC_VEHICLE_INFO: {
      if (n < 2) return;
      if (d[1] == OBD_INFO_SUPPORTED_PIDS) {
        out[len++] = OBD_POSITIVE(svc); out[len++] = d[1];
        out[len++] = (uint8_t)(INFO_00_20 >> 24); out[len++] = (uint8_t)(INFO_00_20 >> 16);
        out[len++] = (uint8_t)(INFO_00_20 >> 8);  out[len++] = (uint8_t)INFO_00_20;
      } else if (d[1] == OBD_INFO_VIN) {
        out[len++] = OBD_POSITIVE(svc); out[len++] = d[1]; out[len++] = 0x01;
        memcpy(out + len, vin, 17); len += 17;              // 20 bytes -> FF + 2 CF
      } else if (d[1] == OBD_INFO_ECU_NAME) {
        out[len++] = OBD_POSITIVE(svc); out[len++] = d[1]; out[len++] = 0x01;
        memcpy(out + len, ECU_NAME, 20); len += 20;         // 23 bytes -> FF + 3 CF
      } else {
        if (functional) { dbgSilent("mode 09 info PID not held here"); return; }
        sendNegative(svc, OBD_NRC_REQUEST_OUT_OF_RANGE);
        return;
      }
      break;
    }

    default:
      if (functional) { dbgSilent("service not supported"); return; }
      sendNegative(svc, OBD_NRC_SERVICE_NOT_SUPPORTED);
      return;
  }

  dbgBytes("tx", OBD_RSP_ID(MY_ECU), out, len);
  tp.send(CAN, out, len);
}

static void pollBus() {
  if (digitalRead(CAN_INT_PIN) != LOW) return;

  // INT32U, not uint32_t: readMsgBuf takes INT32U* and the library defines
  // that as `unsigned long` on every target (a plain #define in
  // mcp_can_dfs.h, not a width-matched typedef). On the ESP32 uint32_t is
  // `unsigned int`, which is a DIFFERENT type from `unsigned long` even
  // though both are 32 bits -- and a pointer to one does not convert to a
  // pointer to the other. Taking the type from the library rather than
  // guessing its width is what keeps this compiling on any toolchain.
  INT32U  rxId;
  uint8_t len = 0;
  uint8_t buf[8];

  if (CAN.readMsgBuf(&rxId, &len, buf) != CAN_OK) return;
  rxId &= 0x1FFFFFFF;

  if (len < 1) return;
  if (rxId != OBD_ID_FUNCTIONAL && rxId != OBD_REQ_ID(MY_ECU)) return;

  uint8_t pci = buf[0] & ISOTP_PCI_MASK;
  if (pci == ISOTP_PCI_FC) {
    tp.onFrame(rxId, buf, len);              // the tester pacing our reply
  } else if (pci == ISOTP_PCI_SF) {
    uint8_t n = buf[0] & 0x0F;
    if (n >= 1 && n <= 7 && n < len) {
      dbgBytes("rx", rxId, buf + 1, n);
      handleRequest(buf + 1, n, rxId == OBD_ID_FUNCTIONAL);
    }
  }
  // A tester never segments an OBD request, so FF and CF are ignored.
}

// ---------------------------------------------------------------- console

static void printMapHeader() {
  Serial.println(F("  id   dlc  period  category  name"));
  Serial.println(F("  ---  ---  ------  --------  --------------"));
}

static void printMapRow(uint8_t i) {
  MsgDef d;
  memcpy_P(&d, &TABLE[i], sizeof d);
  char kind[8];
  memcpy_P(kind, KIND_NAMES[d.kind], sizeof kind);

  Serial.print(F("  "));
  printHex(d.id, 3);
  Serial.print(F("  "));
  printNumPad(d.dlc, 3);
  printNumPad(d.period, 8);
  Serial.print(F("  "));
  printStrPad(kind, 10);
  printStrPad(d.name, 14);
  if (state[i].paused) Serial.print(F(" (paused)"));
  Serial.println();
}

/*
   The message map, and the load it implies.

   This is printed on demand rather than at boot.  The generator starts
   stopped, so a banner announcing 832 frames/s would be describing traffic
   that is not running -- and in the host integration suite all three sketches
   write into one shared log that carries load-bearing negative assertions, so
   fifty lines of unrelated boot noise there is a hazard rather than a service.
*/
static void cmdDump() {
  Serial.print(F("bus         500 kbit/s, 11-bit ids, "));
  Serial.print((unsigned long)MSG_COUNT);
  Serial.println(F(" message ids"));

  Serial.print(F("offered     "));
  Serial.print((unsigned long)(offeredMilliHz() / 1000UL));
  Serial.println(F(" frames/s, computed from the table below"));

  uint32_t lo = loadPerMille(false);
  uint32_t hi = loadPerMille(true);
  Serial.print(F("bus load    "));
  Serial.print((unsigned long)(lo / 10));
  Serial.print(F("."));
  Serial.print((unsigned long)(lo % 10));
  Serial.print(F("% with no stuff bits, "));
  Serial.print((unsigned long)(hi / 10));
  Serial.print(F("."));
  Serial.print((unsigned long)(hi % 10));
  Serial.println(F("% at the stuffing worst case"));

  Serial.print(F("brake       0x224 byte 0, pot on A0, deadband "));
  Serial.print((unsigned long)BRAKE_DEADBAND);
  Serial.println(F(" of 1023"));

  Serial.print(F("fob         0x511 on the buttons at D6 (lock) and D7 (unlock),"));
  Serial.println(F(" unscheduled"));

  Serial.println();
  printMapHeader();
  for (uint8_t i = 0; i < MSG_COUNT; i++) printMapRow(i);

  // 50 lines at 115200 is about 175 ms of dead air.  Re-lay the schedule so
  // the backlog does not come out as one burst -- see scheduleFrom().
  if (simOn) scheduleFrom(millis());
}

static void cmdStats() {
  uint32_t upMs = millis() - tStart;
  if (upMs == 0) upMs = 1;

  Serial.print(F("uptime        "));
  Serial.print((unsigned long)(upMs / 1000UL));
  Serial.println(F(" s"));

  Serial.print(F("traffic       "));
  Serial.println(simOn ? F("on") : F("off  (`sim on`, or `sim 0 1` from the leader)"));

  Serial.print(F("frames sent   "));
  Serial.println((unsigned long)framesSent);

  Serial.print(F("frames lost   "));
  Serial.print((unsigned long)framesLost);
  Serial.println(F("  (never reached the wire)"));
  if (framesLost > framesSent) {
    Serial.println(F("  -- more lost than sent.  Nothing is acknowledging: is the"));
    Serial.println(F("     leader still in listen-only with no other node on the bus?"));
  }

  Serial.print(F("measured rate "));
  Serial.print((unsigned long)(framesSent * 1000UL / upMs));
  Serial.print(F(" frames/s, against "));
  Serial.print((unsigned long)(offeredMilliHz() / 1000UL));
  Serial.println(F(" offered"));

  Serial.print(F("lamp          "));
  Serial.println(lampOn ? F("on") : F("off"));

  Serial.print(F("fob presses   "));
  Serial.print((unsigned long)fobPresses);
  Serial.print(F("  (D6 lock "));
  Serial.print(fobStable[0] == LOW ? F("down") : F("up"));
  Serial.print(F(", D7 unlock "));
  Serial.print(fobStable[1] == LOW ? F("down") : F("up"));
  Serial.println(F(")"));

  Serial.print(F("brake         "));
  if (brakeForce >= 0) {
    Serial.print(F("override "));
    Serial.println((unsigned long)brakeForce);
  } else {
    Serial.print(F("pot raw "));
    Serial.print((unsigned long)brakeRaw);
    Serial.print(F(" of 1023 -> byte "));
    Serial.print((unsigned long)readBrake());
    Serial.print(F(", lamp "));
    Serial.println(brakeLight ? F("on") : F("off"));
  }
}

static void cmdHelp() {
  Serial.println(F("commands"));
  Serial.println(F("  sim on|off       start or stop the simulated bus traffic"));
  Serial.println(F("  dump             the message map, and the load it implies"));
  Serial.println(F("  stats            counters, measured rate, lamp, brake"));
  Serial.println(F("  pause            stop transmitting everything"));
  Serial.println(F("  resume           start again, re-staggered"));
  Serial.println(F("  pause  <id>      silence one id, hex, e.g. `pause 0A0`"));
  Serial.println(F("  resume <id>      bring it back"));
  Serial.println(F("  fob lock|unlock  a key fob press, as if D6/D7 were pushed"));
  Serial.println(F("  brake <0-255>    override the pot from the keyboard"));
  Serial.println(F("  brake pot        hand it back to A0"));
  Serial.println(F("  vin              show the reported VIN"));
  Serial.println(F("  vin <17 chars>   report a different vehicle"));
}

// Returns MSG_COUNT if the identifier is not in the table.
static uint8_t indexOfId(uint16_t id) {
  for (uint8_t i = 0; i < MSG_COUNT; i++) {
    MsgDef d;
    memcpy_P(&d, &TABLE[i], sizeof d);
    if (d.id == id) return i;
  }
  return MSG_COUNT;
}

static void cmdPause(const char *arg, bool paused) {
  if (!arg) {
    // `pause`/`resume` with no argument are the master switch, the same one
    // the leader drives over service 08 -- so the two can never disagree.
    setSimTraffic(!paused);
    Serial.println(paused ? F("all transmission paused")
                          : F("transmitting again"));
    return;
  }

  uint16_t id = (uint16_t)strtoul(arg, NULL, 16);
  uint8_t  i  = indexOfId(id);
  if (i >= MSG_COUNT) {
    Serial.println(F("no such id in the table -- `dump` lists them"));
    return;
  }

  MsgDef d;
  memcpy_P(&d, &TABLE[i], sizeof d);
  state[i].paused = paused;
  if (!paused) state[i].next = millis() + (uint32_t)((PHASE_STEP * (uint16_t)i) % d.period);

  printHex(d.id, 3);
  Serial.print(F(" "));
  Serial.print(d.name);
  Serial.println(paused ? F(" paused") : F(" resumed"));
}

static void cmdSim(const char *arg) {
  if (!arg) {
    Serial.print(F("simulated traffic "));
    Serial.println(simOn ? F("on") : F("off"));
    return;
  }
  if (!strcmp(arg, "on")) {
    setSimTraffic(true);
    Serial.println(F("simulated traffic on"));
    return;
  }
  if (!strcmp(arg, "off")) {
    setSimTraffic(false);
    Serial.println(F("simulated traffic off"));
    return;
  }
  Serial.println(F("usage: sim | sim on | sim off"));
}

/*
   The buttons from the keyboard, for a board that has none wired yet -- and the
   only way the host suite can exercise the fob path, since it has no pins.
*/
static void cmdFob(const char *arg) {
  if (arg && !strcmp(arg, "lock"))   { sendFob(FOB_BIT_LOCK);   return; }
  if (arg && !strcmp(arg, "unlock")) { sendFob(FOB_BIT_UNLOCK); return; }
  Serial.println(F("usage: fob lock | fob unlock"));
}

static void cmdBrake(const char *arg) {
  if (!arg) {
    Serial.println(F("usage: brake <0-255>, or `brake pot`"));
    return;
  }
  if (!strcmp(arg, "pot") || !strcmp(arg, "auto")) {
    brakeForce = -1;
    Serial.println(F("brake follows the pot on A0"));
    return;
  }
  long v = strtol(arg, NULL, 10);
  if (v < 0)   v = 0;
  if (v > 255) v = 255;
  brakeForce = (int16_t)v;
  Serial.print(F("brake overridden to "));
  Serial.println((unsigned long)brakeForce);
}

static void cmdVin(const char *arg) {
  if (!arg) {
    Serial.print(F("vin "));
    Serial.println(vin);
    return;
  }
  if (strlen(arg) != 17) {
    Serial.println(F("a VIN is exactly 17 characters"));
    return;
  }
  // I, O and Q are excluded from VINs precisely because they are confusable
  // with 1 and 0, so a VIN carrying one was mis-transcribed and would create a
  // permanent tag library for a car that does not exist.
  for (uint8_t i = 0; i < 17; i++) {
    char c = arg[i];
    if (c == 'I' || c == 'O' || c == 'Q') {
      Serial.println(F("a VIN never contains I, O or Q -- check the transcription"));
      return;
    }
  }
  memcpy(vin, arg, 17);
  vin[17] = '\0';
  Serial.print(F("now reporting "));
  Serial.println(vin);
}

static void handleLine(char *s) {
  while (*s == ' ') s++;
  if (*s == '\0') return;

  // Tokenised once up front.  Pulling arguments out with further strtok calls
  // inside a branch does not work -- the earlier calls have already walked the
  // string.  Same note as leader.ino.
  char   *tok[3] = { NULL, NULL, NULL };
  uint8_t ntok   = 0;
  for (char *t = strtok(s, " "); t && ntok < 3; t = strtok(NULL, " ")) tok[ntok++] = t;
  if (ntok == 0) return;

  const char *cmd = tok[0];
  const char *a1  = (ntok > 1) ? tok[1] : NULL;

  if (!strcmp(cmd, "help"))   { cmdHelp();          return; }
  if (!strcmp(cmd, "sim"))    { cmdSim(a1);         return; }
  if (!strcmp(cmd, "dump"))   { cmdDump();          return; }
  if (!strcmp(cmd, "stats"))  { cmdStats();         return; }
  if (!strcmp(cmd, "pause"))  { cmdPause(a1, true); return; }
  if (!strcmp(cmd, "resume")) { cmdPause(a1, false); return; }
  if (!strcmp(cmd, "fob"))    { cmdFob(a1);         return; }
  if (!strcmp(cmd, "brake"))  { cmdBrake(a1);       return; }
  if (!strcmp(cmd, "vin"))    { cmdVin(a1);         return; }

  Serial.println(F("unknown command -- try `help`"));
}

static void pollConsole() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      line[lineLen] = '\0';
      handleLine(line);
      lineLen = 0;
    } else if (lineLen < sizeof(line) - 1) {
      line[lineLen++] = c;
    }
  }
}

// ---------------------------------------------------------------- setup

void setup() {
  Serial.begin(SERIAL_BAUD);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  pinMode(CAN_INT_PIN, INPUT);

  // INPUT_PULLUP, not INPUT: with nothing wired -- or a wire that falls off --
  // a bare input floats and picks up mains hum as a stream of phantom presses.
  // The internal pull-up makes released the resting state and lets the buttons
  // be nothing more than a switch to ground.
  pinMode(FOB_LOCK_PIN,   INPUT_PULLUP);
  pinMode(FOB_UNLOCK_PIN, INPUT_PULLUP);

  // MCP_STDEXT, not MCP_ANY: MCP_ANY hard-disables the acceptance filters, and
  // this node has to ignore its own bus traffic while still hearing 0x7DF.
  while (CAN.begin(MCP_STDEXT, CAN_BITRATE, MCP_CRYSTAL) != CAN_OK) {
    Serial.println(F("MCP2515 init failed -- check SPI wiring and crystal setting"));
    delay(1000);
  }

  // Exact matches on the broadcast and on this ECU's own request address.
  // Filters must be configured before leaving configuration mode.  Everything
  // this sketch transmits is invisible to itself, so the filters only ever see
  // a tester's traffic.
  canObdSetFilters(CAN, 0x7FF, OBD_ID_FUNCTIONAL, OBD_REQ_ID(MY_ECU));
  CAN.setMode(MCP_NORMAL);

  tp.begin(OBD_RSP_ID(MY_ECU), OBD_REQ_ID(MY_ECU));

  for (uint8_t i = 0; i < MSG_COUNT; i++) {
    // Seeded from the index, so a bench run reproduces frame for frame.
    state[i].rng    = (uint16_t)(0xACE1u + (uint16_t)i * 0x1F1Fu);
    state[i].seq    = 0;
    state[i].paused = false;
  }

  tStart = millis();
  scheduleFrom(tStart);

  Serial.print(F("ECM ready: requests 0x7DF/0x"));
  Serial.print(OBD_REQ_ID(MY_ECU), HEX);
  Serial.print(F(", responses 0x"));
  Serial.println(OBD_RSP_ID(MY_ECU), HEX);
  Serial.println(F("simulated traffic off -- `sim on` here, or `sim 0 1` from the leader"));
  Serial.println(F("`help` for the console commands, `dump` for the message map"));
}

// ---------------------------------------------------------------- loop

/*
   No delay() anywhere, and nothing here blocks: the console reader drains
   whatever has arrived, the bus reader takes at most one frame, the transport
   emits at most one consecutive frame, and tick() transmits at most one
   scheduled frame.

   One scheduled frame per pass is enough by a wide margin.  The table offers
   832 frames a second, so the loop has to complete 832 sending passes per
   second; a pass that sends costs roughly 300-400 us including the transmission
   itself, and a pass that does not costs tens of microseconds.  The headroom is
   several times over, and tick()'s backlog clamp absorbs whatever a long serial
   write takes away.
*/
void loop() {
  pollConsole();
  pollFob();
  pollBus();
  tp.poll(CAN);          // drives consecutive frames and the N_Bs timeout
  tick();
}
