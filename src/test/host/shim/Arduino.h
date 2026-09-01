// Minimal Arduino shim so the transport layer can be compiled and exercised
// on the host.  Time is driven by the test, not by a wall clock, which is what
// makes the STmin and N_Cr timeout cases deterministic.
#ifndef HOST_ARDUINO_H
#define HOST_ARDUINO_H
#include <stdint.h>
#include <string.h>
#include <stddef.h>

extern uint32_t g_millis;
extern uint32_t g_micros;
inline uint32_t millis() { return g_millis; }
inline uint32_t micros() { return g_micros; }
inline void advance_ms(uint32_t ms) { g_millis += ms; g_micros += ms * 1000UL; }
inline void advance_us(uint32_t us) { g_micros += us; g_millis += us / 1000UL; }

// ---- enough of the Arduino core to compile a sketch on the host ----------
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>

#define HIGH 1
#define LOW  0
#define INPUT        0
#define OUTPUT       1
#define INPUT_PULLUP 2
#define DEC 10
#define HEX 16
#define F(x) (x)

/*
   The Nano ESP32's Dn constants.

   The leader names pins as D2/D10/D13 rather than as bare integers, because the
   board has two mappings and a bare integer silently means a different pin
   under each: Arduino's own core builds this variant with BOARD_HAS_PIN_REMAP,
   where D7 is GPIO 7, while Espressif's core makes D7 GPIO 10.

   These mirror the remapped block of
   variants/arduino_nano_nora/pins_arduino.h -- Dn == n -- because that is the
   core the board is actually built with, and because integration_test.cpp's
   digitalRead() answers for the MCP2515 INT line on pin 2, which is D2 only
   under this mapping.  A shim that guessed the other one would compile and test
   a sketch wired to different pins than the board runs.
*/
static constexpr uint8_t D0  = 0,  D1  = 1,  D2  = 2,  D3  = 3;
static constexpr uint8_t D4  = 4,  D5  = 5,  D6  = 6,  D7  = 7;
static constexpr uint8_t D8  = 8,  D9  = 9,  D10 = 10, D11 = 11;
static constexpr uint8_t D12 = 12, D13 = 13;

inline void pinMode(uint8_t, uint8_t) {}
inline void digitalWrite(uint8_t, uint8_t) {}
// The sketches poll the MCP2515 INT pin.  In the integration test the
// "current node" is set before its loop() runs, so digitalRead(2) answers for
// whichever node is executing.
class MCP_CAN;
extern MCP_CAN *g_activeCan;
extern int      g_pinState;
int digitalRead(uint8_t pin);
inline void delay(uint32_t ms) { g_millis += ms; g_micros += ms * 1000UL; }

#include <string>
extern std::string g_log;      // everything printed, so a test can assert on it

// Mirrors the real Arduino Print: write() is the virtual the subclasses hook,
// and every print() overload routes through it -- which is what lets the
// sketch's ConsoleTee capture output the same way here as on the board.
class Print {
public:
  virtual ~Print() {}
  virtual size_t write(uint8_t c) = 0;
  virtual size_t write(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) write(b[i]);
    return n;
  }
  size_t write(const char *s) { return s ? write((const uint8_t *)s, strlen(s)) : 0; }
  virtual void flush() {}

  void print(const char *s) { write(s); }
  void print(unsigned long v, int base = DEC) {
    char b[24];
    snprintf(b, sizeof b, base == 16 ? "%lX" : "%lu", v);
    write(b);
  }
  void print(int v) { char b[24]; snprintf(b, sizeof b, "%d", v); write(b); }
  void println() { write("\n"); }
  void println(const char *s) { write(s); write("\n"); }
  void println(unsigned long v, int base = DEC) { print(v, base); println(); }
};

class SerialClass : public Print {
  std::string in;
public:
  using Print::write;
  void begin(unsigned long) {}
  void feed(const char *s) { in += s; }      // "type" a console command
  int  available() { return (int)in.size(); }
  int  read() {
    if (in.empty()) return -1;
    char c = in[0];
    in.erase(in.begin());
    return (int)c;
  }
  size_t write(uint8_t c) override { g_log += (char)c; fputc((int)c, stdout); return 1; }
};

extern SerialClass Serial;

#endif
