# Host-side verification.  No board, no Arduino toolchain -- the shims in
# shim/ stand in for the core and for the MCP2515 driver.
#
#   make check        every suite
#   make unit         ISO-TP framing, OBD-II codecs, filter register encoding,
#                     the two-stage BLE reset trigger, and the bus mode and
#                     frame sniffer
#   make integration  all three sketches talking to each other on a fake bus

CXXFLAGS = -std=c++17 -Wall -Wextra -Wno-unused-parameter -O1 -I shim -I ../../libraries/CanObd
LIB      = ../../libraries/CanObd/*.h
SKETCHES = ../../sketches/leader/leader.ino ../../sketches/follower1/follower1.ino ../../sketches/follower2/follower2.ino

.PHONY: check unit integration clean

check: unit integration

unit: test_isotp test_reset test_busmode
	./test_isotp
	./test_reset
	./test_busmode

integration: integration_test
	./integration_test

test_isotp: test_isotp.cpp $(LIB)
	$(CXX) $(CXXFLAGS) -o $@ $<

# No mcp_can, no SPI: ResetTrigger.h deliberately depends on neither, which is
# what lets this suite compile the same code the board runs.
test_reset: test_reset.cpp $(LIB)
	$(CXX) $(CXXFLAGS) -o $@ $<

# Neither module needs the sketches: BusMode depends only on mcp_can and
# Sniffer on CanFrame, which is what keeps this suite quick to run and
# impossible to break by editing a .ino.
test_busmode: test_busmode.cpp $(LIB)
	$(CXX) $(CXXFLAGS) -o $@ $<

integration_test: integration_test.cpp $(LIB) $(SKETCHES)
	$(CXX) $(CXXFLAGS) -o $@ $<

sketch_check: sketch_check.cpp $(LIB) $(SKETCHES)
	$(CXX) $(CXXFLAGS) -o $@ $<

clean:
	rm -f test_isotp test_reset test_busmode integration_test sketch_check
