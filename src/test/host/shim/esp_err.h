/*
   shim/esp_err.h -- ESP-IDF error codes, valued exactly as the real header
   values them.

   The values matter, not just the names.  Firmware that distinguishes
   ESP_ERR_NOT_SUPPORTED (listen-only refused the transmit -- expected, and the
   thing BusMode relies on) from ESP_ERR_INVALID_STATE (the driver is not
   running -- a bug) has to see the same numbers here as on the board, or the
   host proves a branch the board never takes.
*/
#ifndef HOST_ESP_ERR_H
#define HOST_ESP_ERR_H

typedef int esp_err_t;

#define ESP_OK                   0
#define ESP_FAIL                -1
#define ESP_ERR_NO_MEM           0x101
#define ESP_ERR_INVALID_ARG      0x102
#define ESP_ERR_INVALID_STATE    0x103
#define ESP_ERR_INVALID_SIZE     0x104
#define ESP_ERR_NOT_SUPPORTED    0x106
#define ESP_ERR_TIMEOUT          0x107

#endif
