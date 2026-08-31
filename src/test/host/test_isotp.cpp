/*
   Host-side verification of the ISO-TP layer and the OBD-II codecs.
   Builds against the shims in shim/, so no hardware and no Arduino toolchain.

       make -C src/test/host check
*/

#include <Arduino.h>
#include <mcp_can.h>
#include <SPI.h>
#include <cstdio>
#include <cstring>
#include <string>

uint32_t g_millis = 0;
uint32_t g_micros = 0;

#include "../../libraries/CanObd/CanObd.h"
#include "../../libraries/CanObd/Obd2Pids.h"

static int g_fail = 0, g_pass = 0;

static void ok(bool cond, const char *what) {
  if (cond) { g_pass++; printf("  ok   %s\n", what); }
  else      { g_fail++; printf("  FAIL %s\n", what); }
}

static std::string hex(const uint8_t *d, uint8_t n) {
  std::string s;
  char b[4];
  for (uint8_t i = 0; i < n; i++) { snprintf(b, sizeof b, "%02X ", d[i]); s += b; }
  if (!s.empty()) s.pop_back();
  return s;
}

static void okFrame(const Frame &f, uint32_t id, const char *expect, const char *what) {
  bool good = (f.id == id) && (f.len == 8) && (hex(f.d, 8) == expect);
  if (!good) printf("       got id=%03X len=%u [%s]\n", f.id, f.len, hex(f.d, f.len).c_str());
  ok(good, what);
}

// --------------------------------------------------------------- fixtures

static const char VIN[] = "CANBENCHECU000001";           // 17 chars

// 49 02 01 + 17 VIN bytes = 20 bytes: one First Frame plus two Consecutive.
static uint16_t buildVinPayload(uint8_t *out) {
  out[0] = OBD_POSITIVE(OBD_SVC_VEHICLE_INFO);
  out[1] = OBD_INFO_VIN;
  out[2] = 0x01;                                          // number of data items
  memcpy(out + 3, VIN, 17);
  return 20;
}

// --------------------------------------------------------------- tests

static void test_single_frame() {
  printf("\nsingle frame (service 01 PID 0C, 3200 rpm)\n");
  Bus bus; MCP_CAN can(&bus);
  IsoTpTx<64> tx; tx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);

  uint16_t raw = 3200 * 4;                                // J1979 sends quarter-rpm
  uint8_t payload[4] = { OBD_POSITIVE(OBD_SVC_CURRENT_DATA), 0x0C,
                         (uint8_t)(raw >> 8), (uint8_t)(raw & 0xFF) };
  tx.send(can, payload, 4);

  ok(bus.frames.size() == 1, "one frame on the wire");
  okFrame(bus.frames[0], 0x7E8, "04 41 0C 32 00 00 00 00", "SF padded to DLC 8");
  ok(!tx.busy(), "sender idle after a single frame");

  IsoTpRx<128> rx; rx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
  rx.feed(can, bus.frames[0].id, bus.frames[0].d, bus.frames[0].len);
  ok(rx.ready() && rx.length() == 4, "receiver completes on the SF");
  ok(memcmp(rx.data(), payload, 4) == 0, "payload matches");
}

static void test_vin_multiframe() {
  printf("\nmulti-frame VIN, full flow-control handshake\n");
  Bus ecuBus, testerBus;
  MCP_CAN ecuCan(&ecuBus), testerCan(&testerBus);

  IsoTpTx<64>  tx; tx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
  IsoTpRx<128> rx; rx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);

  uint8_t payload[64];
  uint16_t len = buildVinPayload(payload);
  ok(len == 20, "VIN payload is 20 bytes");

  tx.send(ecuCan, payload, len);
  okFrame(ecuBus.frames[0], 0x7E8, "10 14 49 02 01 43 41 4E", "First Frame, length 0x014 = 20");

  // Tester consumes the FF and answers with flow control.
  rx.feed(testerCan, ecuBus.frames[0].id, ecuBus.frames[0].d, 8);
  ok(testerBus.frames.size() == 1, "tester emitted flow control");
  okFrame(testerBus.frames[0], 0x7DF, "30 00 00 00 00 00 00 00", "FC clear-to-send, BS 0, STmin 0");

  // ECU sees the FC and drains the rest.
  tx.onFrame(testerBus.frames[0].id, testerBus.frames[0].d, 8);
  for (int i = 0; i < 8 && tx.busy(); i++) { tx.poll(ecuCan); advance_us(300); }

  ok(ecuBus.frames.size() == 3, "FF + 2 CF = 3 frames total");
  okFrame(ecuBus.frames[1], 0x7E8, "21 42 45 4E 43 48 45 43", "CF sequence 1");
  okFrame(ecuBus.frames[2], 0x7E8, "22 55 30 30 30 30 30 31", "CF sequence 2");

  for (size_t i = 1; i < ecuBus.frames.size(); i++)
    rx.feed(testerCan, ecuBus.frames[i].id, ecuBus.frames[i].d, 8);

  ok(rx.ready(), "reassembly complete");
  ok(rx.length() == 20, "reassembled length is 20");
  ok(memcmp(rx.data(), payload, 20) == 0, "reassembled bytes match the original");
  char got[18] = {0};
  memcpy(got, rx.data() + 3, 17);
  ok(std::string(got) == VIN, "VIN decodes back to the source string");
}

static void test_interleaved_ecus() {
  printf("\ntwo ECUs answering one 0x7DF broadcast, frames interleaved\n");
  Bus busA, busB, testerBus;
  MCP_CAN canA(&busA), canB(&busB), testerCan(&testerBus);

  IsoTpTx<64> txA; txA.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
  IsoTpTx<64> txB; txB.begin(OBD_RSP_ID(1), OBD_ID_FUNCTIONAL);

  uint8_t pa[64], pb[64];
  uint16_t la = buildVinPayload(pa);
  const char *name = "TCM-BENCH-NODE-2    ";
  pb[0] = OBD_POSITIVE(OBD_SVC_VEHICLE_INFO); pb[1] = OBD_INFO_ECU_NAME; pb[2] = 0x01;
  memcpy(pb + 3, name, 20);
  uint16_t lb = 23;

  txA.send(canA, pa, la);
  txB.send(canB, pb, lb);

  IsoTpRx<128> rx[2];
  rx[0].begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
  rx[1].begin(OBD_RSP_ID(1), OBD_ID_FUNCTIONAL);

  // Interleave the two First Frames, which is exactly what a real bus does.
  for (int ch = 0; ch < 2; ch++) {
    Bus &b = ch ? busB : busA;
    for (int k = 0; k < 2; k++) rx[k].feed(testerCan, b.frames[0].id, b.frames[0].d, 8);
  }
  ok(testerBus.frames.size() == 2, "one flow control per responding ECU");

  for (auto &f : testerBus.frames) { txA.onFrame(f.id, f.d, 8); txB.onFrame(f.id, f.d, 8); }
  for (int i = 0; i < 10 && (txA.busy() || txB.busy()); i++) {
    txA.poll(canA); txB.poll(canB); advance_us(300);
  }

  // Drain both, alternating, so a shared buffer would splice them.
  size_t n = busA.frames.size() > busB.frames.size() ? busA.frames.size() : busB.frames.size();
  for (size_t i = 1; i < n; i++) {
    if (i < busA.frames.size())
      for (int k = 0; k < 2; k++) rx[k].feed(testerCan, busA.frames[i].id, busA.frames[i].d, 8);
    if (i < busB.frames.size())
      for (int k = 0; k < 2; k++) rx[k].feed(testerCan, busB.frames[i].id, busB.frames[i].d, 8);
  }

  ok(rx[0].ready() && rx[0].length() == la, "ECU 0 reassembled independently");
  ok(memcmp(rx[0].data(), pa, la) == 0, "ECU 0 payload intact despite interleaving");
  ok(rx[1].ready() && rx[1].length() == lb, "ECU 1 reassembled independently");
  ok(memcmp(rx[1].data(), pb, lb) == 0, "ECU 1 payload intact despite interleaving");
}

static void test_block_size_and_stmin() {
  printf("\nflow control with block size 2 and STmin 10 ms\n");
  Bus ecuBus, testerBus;
  MCP_CAN ecuCan(&ecuBus), testerCan(&testerBus);

  IsoTpTx<64> tx; tx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
  uint8_t payload[40];
  for (int i = 0; i < 40; i++) payload[i] = (uint8_t)i;
  tx.send(ecuCan, payload, 40);                       // FF(6) + 5 CF (7,7,7,7,6)

  uint8_t fc[3] = { ISOTP_PCI_FC | ISOTP_FS_CTS, 2, 0x0A };
  tx.onFrame(OBD_ID_FUNCTIONAL, fc, 3);

  for (int i = 0; i < 40 && tx.status() == IsoTpTx<64>::Sending; i++) { tx.poll(ecuCan); advance_us(1000); }
  ok(ecuBus.frames.size() == 3, "stops after 2 CFs, one full block");
  ok(tx.status() == IsoTpTx<64>::WaitFC, "waiting for the next flow control");

  tx.onFrame(OBD_ID_FUNCTIONAL, fc, 3);
  uint32_t t0 = g_micros;
  tx.poll(ecuCan);                                    // first CF of a block is immediate
  ok(ecuBus.frames.size() == 4, "resumes on the second FC");
  tx.poll(ecuCan);
  ok(ecuBus.frames.size() == 4, "second CF withheld until STmin elapses");
  advance_us(10000);
  tx.poll(ecuCan);
  ok(ecuBus.frames.size() == 5, "released after 10 ms");
  ok(g_micros - t0 >= 10000, "gap is at least the requested STmin");

  ok(isotpStMinToMicros(0x0A) == 10000, "STmin 0x0A decodes to 10 ms");
  ok(isotpStMinToMicros(0xF1) == 100,   "STmin 0xF1 decodes to 100 us");
  ok(isotpStMinToMicros(0xF9) == 900,   "STmin 0xF9 decodes to 900 us");
  ok(isotpStMinToMicros(0x80) == 127000, "reserved STmin falls back to the slowest legal rate");
}

static void test_error_paths() {
  printf("\nerror paths\n");
  {
    Bus b; MCP_CAN can(&b);
    IsoTpRx<128> rx; rx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
    uint8_t ff[8] = { 0x10, 0x14, 0x49, 0x02, 0x01, 'A', 'B', 'C' };
    rx.feed(can, OBD_RSP_ID(0), ff, 8);
    uint8_t cf[8] = { 0x23, 1, 2, 3, 4, 5, 6, 7 };       // expected 0x21
    rx.feed(can, OBD_RSP_ID(0), cf, 8);
    ok(rx.status() == IsoTpRx<128>::Aborted, "out-of-order consecutive frame aborts");
  }
  {
    Bus b; MCP_CAN can(&b);
    IsoTpRx<128> rx; rx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
    uint8_t ff[8] = { 0x10, 0x14, 0x49, 0x02, 0x01, 'A', 'B', 'C' };
    rx.feed(can, OBD_RSP_ID(0), ff, 8);
    ok(rx.status() == IsoTpRx<128>::Assembling, "assembling before the timeout");
    advance_ms(ISOTP_N_CR_MS + 1);
    rx.poll();
    ok(rx.status() == IsoTpRx<128>::Aborted, "N_Cr timeout drops a truncated transfer");
  }
  {
    Bus b; MCP_CAN can(&b);
    IsoTpRx<16> rx; rx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
    uint8_t ff[8] = { 0x10, 0x40, 1, 2, 3, 4, 5, 6 };    // 64 bytes into a 16-byte buffer
    rx.feed(can, OBD_RSP_ID(0), ff, 8);
    ok(rx.status() == IsoTpRx<16>::Aborted, "oversized transfer refused");
    ok(b.frames.size() == 1 && b.frames[0].d[0] == 0x32, "and answered with FC overflow");
  }
  {
    Bus b; MCP_CAN can(&b);
    IsoTpRx<128> rx; rx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
    uint8_t sf[8] = { 0x03, 0x41, 0x0D, 0x50, 0, 0, 0, 0 };
    ok(!rx.feed(can, OBD_RSP_ID(1), sf, 8), "frame from another ECU is not this channel's");
    ok(rx.status() == IsoTpRx<128>::Idle, "and leaves the channel untouched");
  }
  {
    Bus b; MCP_CAN can(&b);
    IsoTpTx<64> tx; tx.begin(OBD_RSP_ID(0), OBD_ID_FUNCTIONAL);
    uint8_t payload[20]; memset(payload, 0xAA, 20);
    tx.send(can, payload, 20);
    ok(tx.status() == IsoTpTx<64>::WaitFC, "sender parked waiting for FC");
    advance_ms(ISOTP_N_BS_MS + 1);
    tx.poll(can);
    ok(tx.status() == IsoTpTx<64>::Failed, "N_Bs timeout fails the send");
  }
}

static void test_obd_codecs() {
  printf("\nOBD-II codecs\n");
  char s[6];
  obdDtcFormat(0x0133, s); ok(std::string(s) == "P0133", "0x0133 -> P0133");
  obdDtcFormat(0x0301, s); ok(std::string(s) == "P0301", "0x0301 -> P0301");
  obdDtcFormat(0x0420, s); ok(std::string(s) == "P0420", "0x0420 -> P0420");
  obdDtcFormat(0x0700, s); ok(std::string(s) == "P0700", "0x0700 -> P0700");
  obdDtcFormat(0x4123, s); ok(std::string(s) == "C0123", "chassis prefix");
  obdDtcFormat(0x8123, s); ok(std::string(s) == "B0123", "body prefix");
  obdDtcFormat(0xC123, s); ok(std::string(s) == "U0123", "network prefix");
  ok(obdDtcEncode('P', 0x0133) == 0x0133, "encode P0133");
  ok(obdDtcEncode('U', 0x0100) == 0xC100, "encode U0100");

  // The three supported-PID maps the ECM advertises, recomputed from scratch.
  uint32_t m1 = 0;
  const uint8_t ecm1[] = { 0x01,0x04,0x05,0x0C,0x0D,0x0F,0x10,0x11,0x1F,0x20 };
  for (uint8_t p : ecm1) m1 |= obdPidBit(p, 0x00);
  ok(m1 == 0x981B8003UL, "ECM block 01-20 map == 0x981B8003");

  uint32_t m2 = obdPidBit(0x2F, 0x20) | obdPidBit(0x40, 0x20);
  ok(m2 == 0x00020001UL, "ECM block 21-40 map == 0x00020001");

  uint32_t m3 = obdPidBit(0x42, 0x40) | obdPidBit(0x46, 0x40) | obdPidBit(0x5C, 0x40);
  ok(m3 == 0x44000010UL, "ECM block 41-60 map == 0x44000010");

  uint32_t t1 = 0;
  const uint8_t tcm1[] = { 0x01,0x0C,0x0D,0x1F };
  for (uint8_t p : tcm1) t1 |= obdPidBit(p, 0x00);
  ok(t1 == 0x80180002UL, "TCM block 01-20 map == 0x80180002");

  uint32_t i9 = obdPidBit(0x02, 0x00) | obdPidBit(0x0A, 0x00);
  ok(i9 == 0x40400000UL, "mode 09 map == 0x40400000");

  ok(obdPidInMap(0x981B8003UL, 0x0C, 0x00), "0x0C reads as supported");
  ok(!obdPidInMap(0x981B8003UL, 0x0B, 0x00), "0x0B reads as unsupported");
  ok(obdPidBit(0x21, 0x00) == 0, "a PID outside the block contributes nothing");

  // J1979 scalings.
  float v;
  uint8_t rpm[2] = { 0x32, 0x00 };                       // 12800 quarter-rpm
  ok(obdPidScale(0x0C, rpm, 2, &v) && v == 3200.0f, "PID 0C: 0x3200 -> 3200 rpm");
  uint8_t temp[1] = { 0x82 };
  ok(obdPidScale(0x05, temp, 1, &v) && v == 90.0f, "PID 05: 0x82 -> 90 C");
  uint8_t volts[2] = { 0x35, 0xE8 };                     // 13800 mV
  ok(obdPidScale(0x42, volts, 2, &v) && v == 13.8f, "PID 42: 0x35E8 -> 13.800 V");
  uint8_t full[1] = { 0xFF };
  ok(obdPidScale(0x11, full, 1, &v) && v == 100.0f, "PID 11: 0xFF -> 100.0 %");
  ok(!obdPidScale(0x0C, rpm, 1, &v), "short payload is rejected, not misread");
  ok(!obdPidScale(0xEE, rpm, 2, &v), "unknown PID is rejected");
}


static void test_acceptance_filters() {
  printf("\nMCP2515 acceptance filter encoding\n");

  // The leader wants 0x7E8..0x7EF: mask 0x7F8 ignores the low three bits.
  Bus b; MCP_CAN can(&b);
  canObdSetFilters(can, 0x7F8, 0x7E8, 0x7E8);

  ok(can.masks[0].stdId() == 0x7F8, "RXM0 lands on 0x7F8 in the SID registers");
  ok(can.masks[1].stdId() == 0x7F8, "RXM1 constrained too, not left wide open");
  ok(can.filts[0].stdId() == 0x7E8, "RXF0 lands on 0x7E8");
  ok(can.filts[5].stdId() == 0x7E8, "RXF5 set, so RXB1 cannot accept the whole bus");
  ok(can.masks[0].eidBits() == 0 && can.filts[0].eidBits() == 0,
     "EID bits left clear, so data-byte filtering stays off");

  // What the same call would have produced without the shift: a mask of zero,
  // which accepts every frame on the bus.
  Bus b2; MCP_CAN can2(&b2);
  can2.init_Mask(0, 0, 0x7F8);
  ok(can2.masks[0].stdId() == 0, "unshifted mask really does collapse to accept-all");

  // Every ID the leader should and should not see.
  for (uint32_t id = 0x7E8; id <= 0x7EF; id++)
    ok((id & 0x7F8) == 0x7E8, "response ID accepted by mask/filter");
  ok((0x7DFUL & 0x7F8) != 0x7E8, "0x7DF rejected");
  ok((0x7E0UL & 0x7F8) != 0x7E8, "0x7E0 request rejected");

  // A follower matches two exact IDs instead, so its mask is 0x7FF.
  Bus b3; MCP_CAN can3(&b3);
  canObdSetFilters(can3, 0x7FF, OBD_ID_FUNCTIONAL, OBD_REQ_ID(0));
  ok(can3.masks[0].stdId() == 0x7FF, "follower mask is an exact match");
  ok(can3.filts[0].stdId() == 0x7DF, "follower accepts the functional broadcast");
  ok(can3.filts[1].stdId() == 0x7E0, "follower accepts its physical address");
}

int main() {
  printf("ISO-TP / OBD-II host verification\n");
  test_single_frame();
  test_vin_multiframe();
  test_interleaved_ecus();
  test_block_size_and_stmin();
  test_error_paths();
  test_obd_codecs();
  test_acceptance_filters();
  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
