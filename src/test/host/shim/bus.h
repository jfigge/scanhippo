/*
   shim/bus.h -- the simulated wire, shared by every driver mock.

   Extracted from mcp_can.h when the leader moved to the ESP32's own TWAI
   controller.  The extraction is the whole point: integration_test.cpp puts
   the leader and both followers on one bus, and after the split the leader is
   an MCU peripheral while the followers are still SPI parts.  Two mocks
   holding two different `Bus` objects would compile, run, and quietly assert
   nothing -- every node would be alone on its own wire and every "the reply
   came back" check would fail for a reason that looks like a transport bug.

   So the bus is a type in its own right, and both mocks include this header.

   `from` is the identity of the sending node, and it is a void* rather than a
   driver pointer for exactly that reason: the sender may be an MCP_CAN or the
   TWAI singleton, and neither mock should need to know the other's type to
   answer "was this mine?".
*/
#ifndef HOST_BUS_H
#define HOST_BUS_H
#include <stdint.h>
#include <vector>

struct Frame {
  uint32_t    id;
  uint8_t     len;
  uint8_t     d[8];
  const void *from;
};

struct Bus {
  std::vector<Frame> frames;
};

extern Bus g_defaultBus;

#endif
