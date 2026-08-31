#ifndef HOST_SPI_H
#define HOST_SPI_H
// The transfers themselves live inside mcp_can, which the shim mocks whole.
// What the sketch touches directly is begin()/end(), which it uses to release
// the bus pins before cutting the MCP2515's supply.
class SPIClass {
public:
  bool started = false;
  void begin() { started = true; }
  void end()   { started = false; }
};
extern SPIClass SPI;
#endif
