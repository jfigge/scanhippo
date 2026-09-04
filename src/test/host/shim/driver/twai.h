/*
   shim/driver/twai.h -- mock of the ESP32-S3's own CAN controller.

   Stands in for driver/twai.h from ESP-IDF v4.4, as shipped inside
   arduino-esp32 2.0.18.  Same job as shim/mcp_can.h and the same rule: a shim
   more permissive than the thing it stands in for cannot fail the way the real
   build fails.  Four behaviours are therefore modelled rather than waved
   through, because each one is a way the board can reject code the host
   accepted:

     1. MODE AND FILTER ARE FIXED AT INSTALL TIME.  There is no runtime setter
        for either -- no twai_set_mode(), no twai_set_filter().  Changing
        listen-only to write, or opening the filters for the sniffer, means
        stop -> uninstall -> install -> start.  Firmware written as though a
        register write would do it compiles fine and silently keeps the old
        mode, so the mock refuses a second install (ESP_ERR_INVALID_STATE) the
        way the driver does.

     2. LISTEN-ONLY REFUSES THE CALL.  twai_transmit() returns
        ESP_ERR_NOT_SUPPORTED, it does not queue and quietly drop.  This is
        stronger than the MCP2515, where the transmit was merely never
        acknowledged, and it is what lets BusMode claim the controller is the
        enforcement rather than the software gate.

     3. THE ACCEPTANCE MASK IS INVERTED relative to the MCP2515: a 1 bit means
        DON'T CARE.  Anyone porting the old 0x7F8-style mask arithmetic
        straight across gets a filter that accepts almost everything, which on
        a real bus looks like "the filters aren't working" rather than like an
        inverted constant.  Modelled exactly, bit layout and all.

     4. twai_receive() BLOCKS unless asked not to.  The mock honours
        ticks_to_wait == 0 by returning ESP_ERR_TIMEOUT on an empty queue; it
        cannot reproduce the hang, but the return code is the one the caller
        must handle.

   The controller is a singleton because the silicon is: one TWAI peripheral
   per chip.  There is no handle to pass around, and that is why the leader can
   be the only TWAI node on the simulated bus while both followers remain
   SPI parts on the same wire.
*/
#ifndef HOST_DRIVER_TWAI_H
#define HOST_DRIVER_TWAI_H
#include <stdint.h>
#include <string.h>
#include "../bus.h"
#include "../esp_err.h"
#include "gpio.h"

#ifndef HOST_TICKTYPE_DEFINED
#define HOST_TICKTYPE_DEFINED
typedef uint32_t TickType_t;
#define portMAX_DELAY      ((TickType_t)0xFFFFFFFF)
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms)  ((TickType_t)(ms))
#endif

#define ESP_INTR_FLAG_LEVEL1 (1 << 1)
#define TWAI_FRAME_MAX_DLC   8
#define TWAI_IO_UNUSED       ((gpio_num_t) -1)

// ---------------------------------------------------------------- alerts
#define TWAI_ALERT_TX_IDLE              0x00000001
#define TWAI_ALERT_TX_SUCCESS           0x00000002
#define TWAI_ALERT_RX_DATA              0x00000004
#define TWAI_ALERT_BELOW_ERR_WARN       0x00000008
#define TWAI_ALERT_ERR_ACTIVE           0x00000010
#define TWAI_ALERT_RECOVERY_IN_PROGRESS 0x00000020
#define TWAI_ALERT_BUS_RECOVERED        0x00000040
#define TWAI_ALERT_ARB_LOST             0x00000080
#define TWAI_ALERT_ABOVE_ERR_WARN       0x00000100
#define TWAI_ALERT_BUS_ERROR            0x00000200
#define TWAI_ALERT_TX_FAILED            0x00000400
#define TWAI_ALERT_RX_QUEUE_FULL        0x00000800
#define TWAI_ALERT_ERR_PASS             0x00001000
#define TWAI_ALERT_BUS_OFF              0x00002000
#define TWAI_ALERT_RX_FIFO_OVERRUN      0x00004000
#define TWAI_ALERT_TX_RETRIED           0x00008000
#define TWAI_ALERT_PERIPH_RESET         0x00010000
#define TWAI_ALERT_ALL                  0x0001FFFF
#define TWAI_ALERT_NONE                 0x00000000
#define TWAI_ALERT_AND_LOG              0x00020000

// ------------------------------------------------- enums, structs, macros
typedef enum {
  TWAI_STATE_STOPPED,
  TWAI_STATE_RUNNING,
  TWAI_STATE_BUS_OFF,
  TWAI_STATE_RECOVERING,
} twai_state_t;

typedef enum {
  TWAI_MODE_NORMAL,
  TWAI_MODE_NO_ACK,
  TWAI_MODE_LISTEN_ONLY,
} twai_mode_t;

typedef struct {
  union {
    struct {
      uint32_t extd: 1;
      uint32_t rtr: 1;
      uint32_t ss: 1;
      uint32_t self: 1;
      uint32_t dlc_non_comp: 1;
      uint32_t reserved: 27;
    };
    uint32_t flags;
  };
  uint32_t identifier;
  uint8_t  data_length_code;
  uint8_t  data[TWAI_FRAME_MAX_DLC];
} twai_message_t;

typedef struct {
  uint32_t brp;
  uint8_t  tseg_1;
  uint8_t  tseg_2;
  uint8_t  sjw;
  bool     triple_sampling;
} twai_timing_config_t;

typedef struct {
  uint32_t acceptance_code;
  uint32_t acceptance_mask;
  bool     single_filter;
} twai_filter_config_t;

typedef struct {
  twai_mode_t mode;
  gpio_num_t  tx_io;
  gpio_num_t  rx_io;
  gpio_num_t  clkout_io;
  gpio_num_t  bus_off_io;
  uint32_t    tx_queue_len;
  uint32_t    rx_queue_len;
  uint32_t    alerts_enabled;
  uint32_t    clkout_divider;
  int         intr_flags;
} twai_general_config_t;

typedef struct {
  twai_state_t state;
  uint32_t msgs_to_tx;
  uint32_t msgs_to_rx;
  uint32_t tx_error_counter;
  uint32_t rx_error_counter;
  uint32_t tx_failed_count;
  uint32_t rx_missed_count;
  uint32_t rx_overrun_count;
  uint32_t arb_lost_count;
  uint32_t bus_error_count;
} twai_status_info_t;

// Bit-for-bit the values in the real header, so a timing constant that is
// wrong here is wrong on the board too.
#define TWAI_TIMING_CONFIG_125KBITS() {.brp = 32, .tseg_1 = 15, .tseg_2 = 4, .sjw = 3, .triple_sampling = false}
#define TWAI_TIMING_CONFIG_250KBITS() {.brp = 16, .tseg_1 = 15, .tseg_2 = 4, .sjw = 3, .triple_sampling = false}
#define TWAI_TIMING_CONFIG_500KBITS() {.brp = 8,  .tseg_1 = 15, .tseg_2 = 4, .sjw = 3, .triple_sampling = false}
#define TWAI_FILTER_CONFIG_ACCEPT_ALL() {.acceptance_code = 0, .acceptance_mask = 0xFFFFFFFF, .single_filter = true}
#define TWAI_GENERAL_CONFIG_DEFAULT(tx_io_num, rx_io_num, op_mode)                 \
  {.mode = op_mode, .tx_io = tx_io_num, .rx_io = rx_io_num,                        \
   .clkout_io = TWAI_IO_UNUSED, .bus_off_io = TWAI_IO_UNUSED,                      \
   .tx_queue_len = 5, .rx_queue_len = 5,                                           \
   .alerts_enabled = TWAI_ALERT_NONE, .clkout_divider = 0,                         \
   .intr_flags = ESP_INTR_FLAG_LEVEL1}

// ------------------------------------------------------------ mock state
/*
   Exposed so a test can inspect what the firmware asked for and inject the
   conditions no simulated bus produces on its own -- bus-off in particular,
   which on real hardware needs a second node to stop acknowledging.
*/
struct TwaiMock {
  bool         installed = false;
  twai_state_t state     = TWAI_STATE_STOPPED;

  twai_general_config_t g{};
  twai_timing_config_t  t{};
  twai_filter_config_t  f{};

  Bus     *bus    = nullptr;
  size_t   cursor = 0;
  uint32_t alerts = 0;          // latched, cleared by twai_read_alerts()

  uint32_t installs = 0;        // how many times the driver was (re)installed
  uint32_t txCount  = 0;
  bool     installFails = false;

  twai_status_info_t status{};

  /*
     Single-filter acceptance, standard frame, exactly as the SJA1000-derived
     core lays it out:

         bits 31..21   the 11-bit identifier
         bit  20       RTR
         bits 19..16   unused
         bits 15..8    first data byte
         bits  7..0    second data byte

     A mask bit of 1 means DON'T CARE -- the opposite of the MCP2515.
  */
  bool accepts(uint32_t id, const uint8_t *d, uint8_t dlc, bool rtr = false) const {
    uint32_t v = ((id & 0x7FFu) << 21) | ((uint32_t)(rtr ? 1u : 0u) << 20);
    if (dlc > 0 && d) v |= (uint32_t)d[0] << 8;
    if (dlc > 1 && d) v |= (uint32_t)d[1];
    return ((v ^ f.acceptance_code) & ~f.acceptance_mask) == 0;
  }
};

extern TwaiMock g_twai;

// ------------------------------------------------------------ public API
inline esp_err_t twai_driver_install(const twai_general_config_t *g_config,
                                     const twai_timing_config_t  *t_config,
                                     const twai_filter_config_t  *f_config) {
  if (!g_config || !t_config || !f_config) return ESP_ERR_INVALID_ARG;
  // "To reinstall the TWAI driver, call twai_driver_uninstall() first."
  if (g_twai.installed) return ESP_ERR_INVALID_STATE;
  if (g_twai.installFails) return ESP_FAIL;

  g_twai.g = *g_config;
  g_twai.t = *t_config;
  g_twai.f = *f_config;
  g_twai.installed = true;
  g_twai.state     = TWAI_STATE_STOPPED;
  g_twai.alerts    = 0;
  g_twai.installs++;
  if (!g_twai.bus) g_twai.bus = &g_defaultBus;
  // A fresh install does not re-hear the traffic that predated it.
  g_twai.cursor = g_twai.bus->frames.size();
  return ESP_OK;
}

inline esp_err_t twai_driver_uninstall(void) {
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  // Only legal from stopped or bus-off.
  if (g_twai.state == TWAI_STATE_RUNNING || g_twai.state == TWAI_STATE_RECOVERING)
    return ESP_ERR_INVALID_STATE;
  g_twai.installed = false;
  return ESP_OK;
}

inline esp_err_t twai_start(void) {
  if (!g_twai.installed || g_twai.state != TWAI_STATE_STOPPED) return ESP_ERR_INVALID_STATE;
  g_twai.state = TWAI_STATE_RUNNING;
  // "The receive queue is automatically cleared when twai_start() is called."
  g_twai.cursor = g_twai.bus ? g_twai.bus->frames.size() : 0;
  return ESP_OK;
}

inline esp_err_t twai_stop(void) {
  if (!g_twai.installed || g_twai.state != TWAI_STATE_RUNNING) return ESP_ERR_INVALID_STATE;
  g_twai.state = TWAI_STATE_STOPPED;
  return ESP_OK;
}

inline esp_err_t twai_transmit(const twai_message_t *message, TickType_t ticks_to_wait) {
  (void)ticks_to_wait;
  if (!message) return ESP_ERR_INVALID_ARG;
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  // The refusal that makes listen-only real, and the reason BusMode can say
  // the controller is the enforcement.
  if (g_twai.g.mode == TWAI_MODE_LISTEN_ONLY) return ESP_ERR_NOT_SUPPORTED;
  if (g_twai.state != TWAI_STATE_RUNNING) return ESP_ERR_INVALID_STATE;

  Frame fr;
  fr.id   = message->identifier;
  fr.len  = message->data_length_code;
  fr.from = &g_twai;
  memset(fr.d, 0, sizeof fr.d);
  memcpy(fr.d, message->data, message->data_length_code > 8 ? 8 : message->data_length_code);
  g_twai.bus->frames.push_back(fr);
  g_twai.txCount++;
  g_twai.alerts |= TWAI_ALERT_TX_SUCCESS | TWAI_ALERT_TX_IDLE;
  return ESP_OK;
}

inline esp_err_t twai_receive(twai_message_t *message, TickType_t ticks_to_wait) {
  if (!message) return ESP_ERR_INVALID_ARG;
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  if (g_twai.state != TWAI_STATE_RUNNING) return ESP_ERR_INVALID_STATE;

  while (g_twai.cursor < g_twai.bus->frames.size()) {
    const Frame &f = g_twai.bus->frames[g_twai.cursor++];
    if (f.from == &g_twai) continue;                       // never hear yourself
    if (!g_twai.accepts(f.id, f.d, f.len)) continue;       // acceptance filter
    memset(message, 0, sizeof *message);
    message->identifier       = f.id;
    message->data_length_code = f.len;
    memcpy(message->data, f.d, 8);
    return ESP_OK;
  }
  // ticks_to_wait is honoured only in the sense that matters here: the real
  // call would block, and a caller that passes anything but 0 has a bug this
  // mock cannot reproduce.  See the header comment.
  (void)ticks_to_wait;
  return ESP_ERR_TIMEOUT;
}

inline esp_err_t twai_read_alerts(uint32_t *alerts, TickType_t ticks_to_wait) {
  (void)ticks_to_wait;
  if (!alerts) return ESP_ERR_INVALID_ARG;
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  // A frame waiting to be read is an RX_DATA alert, same as the driver.
  if (g_twai.bus && g_twai.cursor < g_twai.bus->frames.size())
    g_twai.alerts |= TWAI_ALERT_RX_DATA;
  if (g_twai.alerts == 0) return ESP_ERR_TIMEOUT;
  *alerts = g_twai.alerts;
  g_twai.alerts = 0;
  return ESP_OK;
}

inline esp_err_t twai_reconfigure_alerts(uint32_t alerts_enabled, uint32_t *current_alerts) {
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  if (current_alerts) *current_alerts = g_twai.alerts;
  g_twai.g.alerts_enabled = alerts_enabled;
  return ESP_OK;
}

inline esp_err_t twai_initiate_recovery(void) {
  if (!g_twai.installed || g_twai.state != TWAI_STATE_BUS_OFF) return ESP_ERR_INVALID_STATE;
  g_twai.state   = TWAI_STATE_RECOVERING;
  g_twai.alerts |= TWAI_ALERT_RECOVERY_IN_PROGRESS;
  return ESP_OK;
}

inline esp_err_t twai_get_status_info(twai_status_info_t *status_info) {
  if (!status_info) return ESP_ERR_INVALID_ARG;
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  g_twai.status.state      = g_twai.state;
  g_twai.status.msgs_to_rx =
      (uint32_t)(g_twai.bus && g_twai.cursor < g_twai.bus->frames.size()
                     ? g_twai.bus->frames.size() - g_twai.cursor : 0);
  *status_info = g_twai.status;
  return ESP_OK;
}

inline esp_err_t twai_clear_receive_queue(void) {
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  g_twai.cursor = g_twai.bus ? g_twai.bus->frames.size() : 0;
  return ESP_OK;
}

inline esp_err_t twai_clear_transmit_queue(void) {
  if (!g_twai.installed) return ESP_ERR_INVALID_STATE;
  return ESP_OK;
}

#endif
