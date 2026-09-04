# Host-side verification.  No board, no Arduino toolchain -- the shims in
# shim/ stand in for the core and for the MCP2515 driver.
#
#   make check        every suite
#   make unit         ISO-TP framing, OBD-II codecs, filter register encoding,
#                     the two-stage BLE reset trigger, the bus mode and frame
#                     sniffer, and the TWAI controller wrapper
#   make simulator    the vehicle simulator inside follower1: the noise
#                     filter's premises
#   make integration  all three sketches talking to each other on a fake bus

CXXFLAGS = -std=c++17 -Wall -Wextra -Wno-unused-parameter -O1 -I shim -I ../../libraries/CanObd
LIB      = ../../libraries/CanObd/*.h
SKETCHES = ../../sketches/leader/leader.ino ../../sketches/follower1/follower1.ino ../../sketches/follower2/follower2.ino
SIMULATOR = ../../sketches/follower1/follower1.ino

.PHONY: check unit simulator integration clean

check: unit simulator integration

unit: test_isotp test_reset test_busmode test_twai
	./test_isotp
	./test_reset
	./test_busmode
	./test_twai

simulator: test_simulator
	./test_simulator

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

# TwaiBus and the acceptance-filter arithmetic.  Needs no sketch: the module
# depends only on the driver shim and CanFrame, which is what keeps the
# inverted-mask check quick enough to run on every edit.
test_twai: test_twai.cpp $(LIB)
	$(CXX) $(CXXFLAGS) -o $@ $<

# The vehicle simulator now lives inside follower1, so this suite and the
# integration suite compile the same .ino -- separately, and that is the point.
# What is asserted here is the app's noise filter: fifty identifiers, the
# categories that must survive it and the categories that must drain away.  The
# integration suite asks a different question (does the transport carry an OBD
# transaction between three nodes), and answering both in one binary would mean
# one failure could not be read without untangling the other.
test_simulator: test_simulator.cpp $(LIB) $(SIMULATOR)
	$(CXX) $(CXXFLAGS) -o $@ $<

integration_test: integration_test.cpp $(LIB) $(SKETCHES)
	$(CXX) $(CXXFLAGS) -o $@ $<

clean:
	rm -f test_isotp test_reset test_busmode test_twai test_simulator integration_test
