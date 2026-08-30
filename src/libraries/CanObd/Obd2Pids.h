/*
   Obd2Pids.h -- service 01 PID metadata and scaling, tester side only.

   Every formula here is the SAE J1979 one.  The scalings are not decorative:
   PID 0x0C is transmitted in quarter-revolutions so that 16 bits can reach
   16383.75 rpm, and reading it as a plain integer gives you a tachometer that
   reads four times high -- a classic first-week OBD bug.

   Included by the leader only.  A follower has no reason to carry the table.
*/

#ifndef CANOBD_OBD2PIDS_H
#define CANOBD_OBD2PIDS_H

#include <Arduino.h>
#include "Obd2.h"

struct ObdPidInfo {
  uint8_t     pid;
  uint8_t     bytes;      // payload bytes after the service and PID echo
  const char *name;
  const char *unit;
};

static const ObdPidInfo OBD_PID_TABLE[] = {
  { 0x04, 1, "Engine load",        "%"    },
  { 0x05, 1, "Coolant temp",       "C"    },
  { 0x0C, 2, "Engine speed",       "rpm"  },
  { 0x0D, 1, "Vehicle speed",      "km/h" },
  { 0x0F, 1, "Intake air temp",    "C"    },
  { 0x10, 2, "MAF flow",           "g/s"  },
  { 0x11, 1, "Throttle position",  "%"    },
  { 0x1F, 2, "Run time",           "s"    },
  { 0x2F, 1, "Fuel level",         "%"    },
  { 0x42, 2, "Module voltage",     "V"    },
  { 0x46, 1, "Ambient air temp",   "C"    },
  { 0x5C, 1, "Engine oil temp",    "C"    },
};

static const uint8_t OBD_PID_TABLE_LEN =
    sizeof(OBD_PID_TABLE) / sizeof(OBD_PID_TABLE[0]);

inline const ObdPidInfo *obdPidLookup(uint8_t pid) {
  for (uint8_t i = 0; i < OBD_PID_TABLE_LEN; i++) {
    if (OBD_PID_TABLE[i].pid == pid) return &OBD_PID_TABLE[i];
  }
  return NULL;
}

/*
   Applies the J1979 scaling for a PID.  d points at the first byte after the
   PID echo, so d[0] is "A", d[1] is "B".  Returns false for a PID this table
   does not cover, or one whose payload arrived short.
*/
inline bool obdPidScale(uint8_t pid, const uint8_t *d, uint8_t n, float *out) {
  const ObdPidInfo *info = obdPidLookup(pid);
  if (info == NULL || n < info->bytes) return false;

  uint16_t ab = (n >= 2) ? (uint16_t)(((uint16_t)d[0] << 8) | d[1]) : 0;

  switch (pid) {
    case 0x04: *out = d[0] * 100.0f / 255.0f;  return true;   // A*100/255 %
    case 0x05: *out = (float)d[0] - 40.0f;     return true;   // A-40 C
    case 0x0C: *out = ab / 4.0f;               return true;   // ((256A)+B)/4 rpm
    case 0x0D: *out = (float)d[0];             return true;   // A km/h
    case 0x0F: *out = (float)d[0] - 40.0f;     return true;   // A-40 C
    case 0x10: *out = ab / 100.0f;             return true;   // ((256A)+B)/100 g/s
    case 0x11: *out = d[0] * 100.0f / 255.0f;  return true;   // A*100/255 %
    case 0x1F: *out = (float)ab;               return true;   // ((256A)+B) s
    case 0x2F: *out = d[0] * 100.0f / 255.0f;  return true;   // A*100/255 %
    case 0x42: *out = ab / 1000.0f;            return true;   // ((256A)+B)/1000 V
    case 0x46: *out = (float)d[0] - 40.0f;     return true;   // A-40 C
    case 0x5C: *out = (float)d[0] - 40.0f;     return true;   // A-40 C
    default:   return false;
  }
}

#endif
