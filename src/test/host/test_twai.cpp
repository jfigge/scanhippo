/*
   The ESP32's own CAN controller, on the host.

   TwaiBus is the one new module in the front-end change, and the part of it
   worth testing without a board is the arithmetic -- because the arithmetic is
   inverted relative to the part it replaces and looks plausible when wrong.

   Four things, each a way the board can misbehave while the code reads fine:

     - THE ACCEPTANCE FILTER.  A TWAI mask bit of 1 means DON'T CARE, the
       opposite of the MCP2515.  Port the old mask across unchanged and you get
       a filter that accepts nearly everything: fine on a three-node bench,
       drowning on a car.  Checked exhaustively over all 2048 standard ids
       against a set computed a different way -- a plain range comparison,
       not the same shift-and-mask the implementation uses.  Two spellings of
       the same claim agreeing is worth something; one spelling agreeing with
       itself is not.

     - THE PIN REMAP.  D9 is Arduino pin 9 and GPIO 18, and every twai_* call
       takes the latter.  This project has been bitten by that twice.

     - REINSTALL SEMANTICS.  Mode and filter are fixed at install time and
       there is no runtime setter for either, so changing one is a full
       stop/uninstall/install/start.  A caller that re-asserts what it already
       has must not pay for it -- BusMode does exactly that, often.

     - LISTEN-ONLY.  twai_transmit() refuses the call outright.  That is the
       property BusMode's central claim rests on.

       make -C src/test/host twai
*/

#include <Arduino.h>
#include <bus.h>
#include <driver/twai.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <cstdio>
#include <string>

uint32_t    g_millis = 0;
uint32_t    g_micros = 0;
int         g_pinState = HIGH;
std::string g_log;
SerialClass Serial;
class MCP_CAN;
MCP_CAN    *g_activeCan = nullptr;
int digitalRead(uint8_t) { return HIGH; }

Bus       g_defaultBus;
TwaiMock  g_twai;
GpioMock  g_gpio;
SleepMock g_sleep;

#include <TwaiBus.h>

static int g_fail = 0, g_pass = 0;

static void ok(bool cond, const char *what) {
  if (cond) { g_pass++; printf("  ok   %s\n", what); }
  else      { g_fail++; printf("  FAIL %s\n", what); }
}

int main() {
  printf("scanhippo TWAI: acceptance filter arithmetic, pin remap, reinstall\n");

  // ------------------------------------------------------ the pin remap
  printf("\nArduino pin numbers are not GPIO numbers\n");
  ok(TwaiBus::gpioOf(D9)  == 18, "D9 resolves to GPIO 18, not 9");
  ok(TwaiBus::gpioOf(D10) == 21, "D10 resolves to GPIO 21, not 10");
  ok(TwaiBus::gpioOf(D11) == 38, "D11 resolves to GPIO 38, not 11");
  ok(TwaiBus::gpioOf(D8)  == 17, "D8, the accessory line, resolves to GPIO 17");
  ok(TwaiBus::gpioOf(D6)  ==  9,
     "and D6 is GPIO 9 -- which is what a raw D9 would have configured instead");

  // ---------------------------------------------- the acceptance filter
  printf("\nthe OBD acceptance filter accepts exactly 0x7E8-0x7EF\n");

  const twai_filter_config_t f = twaiFilterStdRange(OBD_ID_RSP_BASE, 3);
  ok(f.acceptance_code == 0xFD000000UL, "acceptance code is 0x7E8 shifted into bits 31..21");
  ok(f.acceptance_mask == 0x00FFFFFFUL, "acceptance mask frees the low 3 id bits, RTR and both data bytes");
  ok(f.single_filter, "single-filter mode, which is what that bit layout assumes");

  /*
     Recomputed independently: the wanted set is a range comparison, which
     shares no arithmetic with the shift-and-mask under test.
  */
  TwaiBus bus;
  bus.begin(D9, D10, D11, /*listenOnly=*/true, /*acceptAll=*/false);

  int wrong = 0, accepted = 0;
  for (uint32_t id = 0; id < 0x800; id++) {
    const bool want = (id >= 0x7E8 && id <= 0x7EF);
    const bool got  = bus.acceptsId(id);
    if (want != got) wrong++;
    if (got) accepted++;
  }
  ok(wrong == 0, "every one of the 2048 standard ids is filtered as the range says");
  ok(accepted == 8, "exactly eight ids get through -- one per ECU address");

  ok(!bus.acceptsId(0x7DF), "the functional broadcast is rejected: this node asks, it does not answer");
  ok(!bus.acceptsId(0x7E0), "and so are request ids -- those are ours going out");
  ok(!bus.acceptsId(0x7E7), "0x7E7 is one below the range and stays out");
  ok(!bus.acceptsId(0x7F0), "0x7F0 is one above it and stays out");

  /*
     The hardware filters on the first two data bytes as well, and the mask has
     to leave them free.  A filter that accidentally constrained them would
     drop frames for a reason no bus trace would explain.
  */
  bool dataIndifferent = true;
  for (int b0 = 0; b0 <= 0xFF; b0 += 0x55)
    for (int b1 = 0; b1 <= 0xFF; b1 += 0x55) {
      uint8_t d[8] = { (uint8_t)b0, (uint8_t)b1, 0, 0, 0, 0, 0, 0 };
      if (!g_twai.accepts(0x7E8, d, 8)) dataIndifferent = false;
    }
  ok(dataIndifferent, "and the payload never affects acceptance -- the mask leaves those bits free");

  // ----------------------------------------------------- accept-all mode
  printf("\nthe sniffer opens the filter completely\n");
  const uint32_t installsBefore = bus.installs();
  ok(bus.setAcceptAll(true), "opening the filters is accepted");
  ok(bus.installs() == installsBefore + 1,
     "and costs a reinstall -- the filter cannot be changed any other way");
  int openCount = 0;
  for (uint32_t id = 0; id < 0x800; id++) if (bus.acceptsId(id)) openCount++;
  ok(openCount == 0x800, "every standard id now gets through");
  ok(g_twai.f.acceptance_mask == 0xFFFFFFFFUL, "which is an all-ones mask: nothing is compared");

  ok(bus.setAcceptAll(false), "and closing them again is accepted");
  ok(bus.acceptsId(0x7E8) && !bus.acceptsId(0x123), "with the OBD range restored");

  // -------------------------------------------------------- idempotence
  printf("\nre-asserting a mode already held costs nothing\n");
  const uint32_t installs = bus.installs();
  bus.setAcceptAll(false);
  bus.setListenOnly(true);
  ok(bus.installs() == installs,
     "BusMode re-asserts its mode constantly; a reinstall each time would drop queued frames");

  // ------------------------------------------------------- listen-only
  printf("\nlisten-only is refused by the driver, not gated in software\n");
  uint8_t payload[3] = { 0x02, 0x01, 0x00 };
  ok(bus.listenOnly(), "the bus is passive");
  ok(bus.sendMsgBuf(0x7E0, 0, 3, payload) != 0, "a transmit does not succeed");
  ok(g_defaultBus.frames.empty(), "and nothing reached the wire");
  ok(bus.isSilent(), "the transceiver's S pin is asserted too -- a second, independent lock");

  ok(bus.setListenOnly(false), "write mode is taken");
  ok(!bus.isSilent(), "and the transceiver comes out of silent mode with the controller");
  ok(bus.sendMsgBuf(0x7E0, 0, 3, payload) == 0, "now a transmit succeeds");
  ok(g_defaultBus.frames.size() == 1, "and one frame reached the wire");

  /*
     Padding is the transport's job, not the driver's: isotpSendRaw always
     hands down eight bytes.  What matters here is that the driver passes
     through what it was given rather than helpfully trimming it.
  */
  ok(g_defaultBus.frames[0].len == 3, "carrying exactly the length it was given");
  ok(g_defaultBus.frames[0].id  == 0x7E0, "under the id it was given");

  // ------------------------------------------------- the BusMode overload
  printf("\nBusMode drives it through the same overload the MCP2515 uses\n");
  ok(canSetListenOnly(bus, true), "canSetListenOnly(TwaiBus&, true) resolves and succeeds");
  ok(bus.listenOnly() && bus.isSilent(), "leaving both locks set");

  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
