# Host-side verification.  No board, no Arduino toolchain -- the shims in
# shim/ stand in for the core and for the MCP2515 driver.
#
#   make check        both suites
#   make unit         ISO-TP framing, OBD-II codecs, filter register encoding
#   make integration  all three sketches talking to each other on a fake bus

CXXFLAGS = -std=c++17 -Wall -Wextra -Wno-unused-parameter -O1 -I shim -I ../../libraries/CanObd
LIB      = ../../libraries/CanObd/*.h
SKETCHES = ../../sketches/leader/leader.ino ../../sketches/follower1/follower1.ino ../../sketches/follower2/follower2.ino

.PHONY: check unit integration clean

check: unit integration

unit: test_isotp
	./test_isotp

integration: integration_test
	./integration_test

test_isotp: test_isotp.cpp $(LIB)
	$(CXX) $(CXXFLAGS) -o $@ $<

integration_test: integration_test.cpp $(LIB) $(SKETCHES)
	$(CXX) $(CXXFLAGS) -o $@ $<

sketch_check: sketch_check.cpp $(LIB) $(SKETCHES)
	$(CXX) $(CXXFLAGS) -o $@ $<

clean:
	rm -f test_isotp integration_test sketch_check
