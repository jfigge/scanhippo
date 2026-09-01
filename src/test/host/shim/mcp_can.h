// Mock MCP2515 driver: same call signatures as coryjfowler/mcp_can 1.5.1.
//
// Two jobs.  For the unit tests it is a frame recorder.  For the integration
// test it is a small but faithful bus: frames a node sends are visible to
// every other node, a node never hears itself, and -- the part that matters --
// acceptance filtering is modelled the way the real silicon does it, including
// the detail that MCP_ANY disables filtering outright.
#ifndef HOST_MCP_CAN_H
#define HOST_MCP_CAN_H
#include <stdint.h>
#include <string.h>
#include <vector>

#define CAN_OK 0
typedef uint8_t  INT8U;

// `unsigned long`, spelled exactly as mcp_can_dfs.h spells it, and NOT
// uint32_t.  The real header carries a bare `#define INT32U unsigned long`
// with no width test behind it, so on a target where uint32_t is `unsigned
// int` -- the ESP32, and every other 32-bit ARM or Xtensa core -- INT32U and
// uint32_t are two different types that happen to be the same size.  Passing
// `uint32_t *` to readMsgBuf(INT32U *) is then a hard compile error.
//
// This shim used to say `typedef uint32_t INT32U`, which quietly made that
// error impossible to reproduce here: the sketches declared `uint32_t rxId`,
// the host build accepted it, both suites passed, and the board rejected it.
// A shim that is more permissive than the thing it stands in for cannot fail
// the way the real build fails, so it must agree with the real header on type
// IDENTITY even where the host's width differs (this is 64-bit here, 32 on
// both boards -- immaterial for an 11- or 29-bit identifier).
#ifndef INT32U
#define INT32U unsigned long
#endif

#define MCP_ANY     3
#define MCP_STDEXT  0
#define MCP_8MHZ    2
#define MCP_16MHZ   1
#define CAN_500KBPS 13

// CANCTRL operation modes, spelled and valued as mcp_can_dfs.h spells them.
// LISTENONLY is the one that carries weight here: on the real part it stops
// the protocol engine driving the bus at all, ACK bit included, and that is a
// property no amount of `if` in the firmware can stand in for.
#define MCP_NORMAL     0x00
#define MCP_LOOPBACK   0x40
#define MCP_LISTENONLY 0x60

struct Frame {
  uint32_t    id;
  uint8_t     len;
  uint8_t     d[8];
  const void *from;
};

struct Bus {
  std::vector<Frame> frames;
};

struct MaskFilt {
  uint8_t sidh = 0, sidl = 0, eid8 = 0, eid0 = 0;
  uint16_t stdId()   const { return (uint16_t)(((uint16_t)sidh << 3) | (sidl >> 5)); }
  uint16_t eidBits() const { return (uint16_t)(((uint16_t)eid8 << 8) | eid0); }
};

extern Bus g_defaultBus;

class MCP_CAN {
public:
  explicit MCP_CAN(Bus *b) : bus(b) {}
  explicit MCP_CAN(INT8U csPin);

  Bus     *bus;
  MaskFilt masks[2];
  MaskFilt filts[6];
  bool     filtering = false;      // MCP_ANY leaves this false, as it must
  size_t   cursor    = 0;

  /*
     The operating mode, modelled rather than ignored.

     MCP_NORMAL by default so a directly-constructed mock node is usable
     without a bring-up sequence -- test_isotp builds several that way.
     begin() then moves it to LOOPBACK, which is not an approximation: it is
     what mcp2515_init() actually leaves behind, and it is why every sketch
     here has to call setMode() afterwards.  A shim that came up in NORMAL
     would make a forgotten setMode() pass on the host and fail on the board,
     which is the exact failure this shim's INT32U comment was written about.
  */
  INT8U mode      = MCP_NORMAL;
  bool  modeFails = false;         // let a test drive the refusal path

  INT8U begin(INT8U idmode, INT8U, INT8U) {
    filtering = (idmode != MCP_ANY);
    cursor    = bus->frames.size();
    mode      = MCP_LOOPBACK;
    return CAN_OK;
  }

  INT8U setMode(INT8U m) {
    if (modeFails) return 1;
    mode = m;
    return CAN_OK;
  }

  INT8U sendMsgBuf(INT32U id, INT8U ext, INT8U len, INT8U *buf) {
    (void)ext;
    // Listen-only means the transmitter is not connected to the bus at all.
    // The real part leaves TXREQ pending and the driver eventually reports a
    // timeout; what matters to every test above is that nothing reaches the
    // wire and the caller is told.  Loopback is silent to others for the same
    // reason -- the frame never leaves the chip.
    if (mode == MCP_LISTENONLY) return 1;
    if (mode == MCP_LOOPBACK)   return CAN_OK;

    Frame f;
    f.id   = id;
    f.len  = len;
    f.from = this;
    memset(f.d, 0, 8);
    memcpy(f.d, buf, len > 8 ? 8 : len);
    bus->frames.push_back(f);
    return CAN_OK;
  }

  // RXB0 is served by filters 0-1 under mask 0, RXB1 by filters 2-5 under
  // mask 1 -- which is why leaving mask 1 unset accepts the entire bus.
  bool accepts(uint32_t id) const {
    if (!filtering) return true;
    for (int i = 0; i < 2; i++)
      if ((id & masks[0].stdId()) == (filts[i].stdId() & masks[0].stdId())) return true;
    for (int i = 2; i < 6; i++)
      if ((id & masks[1].stdId()) == (filts[i].stdId() & masks[1].stdId())) return true;
    return false;
  }

  bool hasPending() {
    while (cursor < bus->frames.size()) {
      const Frame &f = bus->frames[cursor];
      if (f.from != this && accepts(f.id)) return true;
      cursor++;
    }
    return false;
  }

  INT8U readMsgBuf(INT32U *id, INT8U *len, INT8U *buf) {
    if (!hasPending()) return 1;
    const Frame &f = bus->frames[cursor++];
    *id  = f.id;
    *len = f.len;
    memcpy(buf, f.d, 8);
    return CAN_OK;
  }

  INT8U init_Mask(INT8U num, INT8U ext, INT32U ulData) {
    if (num > 1) return 1;
    writeMf(masks[num], ext, ulData);
    return CAN_OK;
  }
  INT8U init_Filt(INT8U num, INT8U ext, INT32U ulData) {
    if (num > 5) return 1;
    writeMf(filts[num], ext, ulData);
    return CAN_OK;
  }

private:
  // Transcribed from mcp_can.cpp 1.5.1, standard-ID branch.
  static void writeMf(MaskFilt &m, INT8U ext, INT32U id) {
    uint16_t canid = (uint16_t)(id & 0x0FFFF);
    if (ext == 1) {
      m.eid0 = (uint8_t)(canid & 0xFF);
      m.eid8 = (uint8_t)(canid >> 8);
      canid  = (uint16_t)(id >> 16);
      m.sidl = (uint8_t)((canid & 0x03) + ((canid & 0x1C) << 3) + 0x08);
      m.sidh = (uint8_t)(canid >> 5);
    } else {
      m.eid0 = (uint8_t)(canid & 0xFF);
      m.eid8 = (uint8_t)(canid >> 8);
      canid  = (uint16_t)(id >> 16);
      m.sidl = (uint8_t)((canid & 0x07) << 5);
      m.sidh = (uint8_t)(canid >> 3);
    }
  }
};

inline MCP_CAN::MCP_CAN(INT8U csPin) : bus(&g_defaultBus) { (void)csPin; }
#endif
