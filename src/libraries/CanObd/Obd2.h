/*
   Obd2.h -- SAE J1979 service identifiers, ISO 15765-4 addressing, DTC codec.

   Addressing is the part worth internalising, because it is what makes this
   bench rig transferable to a real car without changing a line:

     0x7DF          functional request -- every ECU on the bus answers
     0x7E0 + n      physical request to ECU n  (n = 0..7)
     0x7E8 + n      that ECU's response
*/

#ifndef CANOBD_OBD2_H
#define CANOBD_OBD2_H

#include <Arduino.h>

// ---------------------------------------------------------------- addressing

#define OBD_ID_FUNCTIONAL 0x7DFUL
#define OBD_ID_REQ_BASE   0x7E0UL
#define OBD_ID_RSP_BASE   0x7E8UL
#define OBD_ECU_COUNT     8

#define OBD_REQ_ID(n) (OBD_ID_REQ_BASE + (n))
#define OBD_RSP_ID(n) (OBD_ID_RSP_BASE + (n))

// ---------------------------------------------------------------- services

#define OBD_SVC_CURRENT_DATA  0x01
#define OBD_SVC_FREEZE_FRAME  0x02
#define OBD_SVC_STORED_DTC    0x03
#define OBD_SVC_CLEAR_DTC     0x04
#define OBD_SVC_O2_TEST       0x05
#define OBD_SVC_ONBOARD_TEST  0x06
#define OBD_SVC_PENDING_DTC   0x07
#define OBD_SVC_CONTROL       0x08
#define OBD_SVC_VEHICLE_INFO  0x09
#define OBD_SVC_PERMANENT_DTC 0x0A

// A positive response echoes the service with bit 6 set: 0x01 -> 0x41.
#define OBD_POSITIVE(svc) ((uint8_t)((svc) + 0x40))

#define OBD_NEGATIVE_RESPONSE 0x7F

// Negative response codes worth handling.  0x78 is the one that changes the
// tester's behaviour rather than just its error message: it means "still
// working", and the deadline widens from P2 to P2*.
#define OBD_NRC_SERVICE_NOT_SUPPORTED     0x11
#define OBD_NRC_SUBFUNCTION_NOT_SUPPORTED 0x12
#define OBD_NRC_BUSY_REPEAT_REQUEST       0x21
#define OBD_NRC_CONDITIONS_NOT_CORRECT    0x22
#define OBD_NRC_REQUEST_OUT_OF_RANGE      0x31
#define OBD_NRC_RESPONSE_PENDING          0x78

// ---------------------------------------------------------------- timing

// ISO 15765-4 application timing.  P2 is how long the tester waits for a
// reply; P2* replaces it once an ECU has answered 0x78.  Widening P2 past 50 ms
// to "fix" a flaky bench node hides a genuine spec violation -- find out why
// the node is late instead.
#define OBD_P2_MS       50
#define OBD_P2_STAR_MS  5000

// ---------------------------------------------------------------- mode 09

#define OBD_INFO_SUPPORTED_PIDS 0x00
#define OBD_INFO_VIN            0x02
#define OBD_INFO_ECU_NAME       0x0A

// ------------------------------------------------- service 08 (bench-local)

// J1979 service 08 is "control operation of an on-board component"; the test
// IDs inside it are manufacturer territory.  0x01 here drives the node's LED,
// which is what turns the old fire-and-forget button into a transaction with
// an acknowledgement -- request 08 01 <state>, response 48 01 <state>.
#define OBD_TID_INDICATOR_LAMP 0x01

// 0x02 starts and stops the bench vehicle simulator's traffic generator --
// request 08 02 <0|1>, response 48 02 <0|1>.  Only follower1 carries the
// generator; every other node answers this the way it answers any subfunction
// it does not implement, which is what makes "nothing happened" distinguishable
// from "that node cannot do it".
#define OBD_TID_SIM_TRAFFIC 0x02

// ---------------------------------------------------------------- DTC codec

/*
   A DTC is two bytes.  The top two bits pick the letter, the next two are the
   first digit, and the remaining three nibbles are the last three digits:

     b15 b14 | b13 b12 | b11..b0
      letter |  digit1 | digits 2-4, one nibble each

     00 = P (powertrain)   01 = C (chassis)
     10 = B (body)         11 = U (network)

   So 0x0133 -> P0133, and 0x8001 -> B0001.
*/

inline uint16_t obdDtcEncode(char letter, uint16_t digits) {
  uint8_t cat = 0;
  switch (letter) {
    case 'P': cat = 0; break;
    case 'C': cat = 1; break;
    case 'B': cat = 2; break;
    default:  cat = 3; break;      // 'U'
  }
  // digits is read as hex-ish decimal: 0133 -> 0x0133, matching how the code
  // is printed rather than how it would arithmetically decompose.
  return (uint16_t)(((uint16_t)cat << 14) | (digits & 0x3FFF));
}

// Writes 6 characters (5 + NUL) into out, e.g. "P0133".
inline void obdDtcFormat(uint16_t dtc, char *out) {
  const char letters[4] = { 'P', 'C', 'B', 'U' };
  out[0] = letters[(dtc >> 14) & 0x03];
  out[1] = (char)('0' + ((dtc >> 12) & 0x03));
  const char *hex = "0123456789ABCDEF";
  out[2] = hex[(dtc >> 8) & 0x0F];
  out[3] = hex[(dtc >> 4) & 0x0F];
  out[4] = hex[dtc & 0x0F];
  out[5] = '\0';
}

// ---------------------------------------------------------- supported-PID map

/*
   PID 0x00 answers with a 32-bit map of PIDs 0x01..0x20, most significant bit
   first: bit31 is PID 0x01, bit0 is PID 0x20.  If bit0 is set, PID 0x20 exists
   and describes the next block, and so on up the chain -- which is how a scan
   tool discovers what a car supports without asking 255 questions.
*/
inline uint32_t obdPidBit(uint8_t pid, uint8_t blockBase) {
  uint8_t offset = (uint8_t)(pid - blockBase);        // 1..32 inside the block
  if (offset < 1 || offset > 32) return 0;
  return 1UL << (32 - offset);
}

inline bool obdPidInMap(uint32_t map, uint8_t pid, uint8_t blockBase) {
  uint32_t bit = obdPidBit(pid, blockBase);
  return bit != 0 && (map & bit) != 0;
}

#endif
