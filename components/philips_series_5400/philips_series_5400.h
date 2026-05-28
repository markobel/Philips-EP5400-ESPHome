#pragma once

#include <vector>
#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "esphome/core/hal.h"
#include "esphome/components/uart/uart.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"

namespace esphome {
namespace philips_series_5400 {

static const char *const TAG = "philips5400";

// Buffer increased to 128 bytes for long packets
static const uint8_t MAX_PACKET_SIZE = 128;

// Known machine states
static const uint8_t STATE_OFF      = 0x05;
static const uint8_t STATE_STARTING = 0x02;
static const uint8_t STATE_HEATING  = 0x08;
static const uint8_t STATE_ON       = 0x06;
static const uint8_t STATE_WORKING  = 0x07;

class PhilipsSeries5400 : public Component {
 public:
  PhilipsSeries5400() = default;

  uart::UARTComponent *display_uart_{nullptr};
  uart::UARTComponent *mainboard_uart_{nullptr};
  sensor::Sensor *work_sensor_{nullptr};
  text_sensor::TextSensor *last_recipe_sensor_{nullptr};
  GPIOPin *power_button_pin_{nullptr};

  void set_display_uart(uart::UARTComponent *uart) { display_uart_ = uart; }
  void set_mainboard_uart(uart::UARTComponent *uart) { mainboard_uart_ = uart; }
  void set_work_sensor(sensor::Sensor *sens) { work_sensor_ = sens; }
  void set_power_button_pin(GPIOPin *pin) { power_button_pin_ = pin; }

  void set_debug(bool val) { debug_ = val; }

  // ─── COFFEE SNIFF MODE ──────────────────────────────────────────────────
  // When active, suppresses the log of "background noise" packets
  // (FF handshake; periodic B0/B5/BA; FE) showing ONLY real Display commands
  // (90/91/93/81/83) and state changes. Useful to capture button sequences
  // without being flooded by thousands of lines.
  void set_sniff_mode(bool val) {
    sniff_mode_ = val;
    ESP_LOGW(TAG, "=== COFFEE SNIFF MODE %s ===", val ? "ENABLED" : "DISABLED");
    if (val) {
      ESP_LOGW(TAG, "    Filter active: you will only see 90/91/93/81/83 commands and state changes");
    }
  }
  bool get_sniff_mode() const { return sniff_mode_; }

  // ─── BB LOG MODE ────────────────────────────────────────────────────────
  // When active, logs every complete BB packet with highlighted indices.
  // Useful to decode the 125-byte diagnostic payload (temperatures, counters, levels, etc).
  void set_bb_log_mode(bool val) {
    bb_log_mode_ = val;
    ESP_LOGW(TAG, "=== BB LOG MODE %s ===", val ? "ENABLED" : "DISABLED");
  }
  bool get_bb_log_mode() const { return bb_log_mode_; }

  // ─── VERBOSE LOG MODE ───────────────────────────────────────────────────
  // When false (default in production), suppresses periodic info logs
  // (D->M; M->D; FF; continuous B0/B5/BA) to reduce traffic towards HA/syslog.
  // Warnings, errors, state changes, injections, mode toggles, and
  // real commands always remain active.
  void set_verbose_log(bool val) {
    verbose_log_ = val;
    ESP_LOGW(TAG, "=== VERBOSE LOG %s ===", val ? "ENABLED" : "DISABLED");
  }
  bool get_verbose_log() const { return verbose_log_; }

  // ─── WARNING ACCESSORS ──────────────────────────────────────────────────
  // Returns true if the specified bit of the warning register (byte 4 of B0)
  // is active. Confirmed bits are: 0x40 = add water;
  // 0x80 = drip tray / waste bin open.
  bool get_warning_bit(uint8_t mask) const { return (last_warning_flags_ & mask) != 0; }
  uint8_t get_warning_flags() const { return last_warning_flags_ == 0xFF ? 0 : last_warning_flags_; }
  bool has_any_warning() const {
    // 0xFF is the init value (no B0 received yet) - not a warning
    return last_warning_flags_ != 0 && last_warning_flags_ != 0xFF;
  }

  // "Waste bin full": specific warning that DOES NOT use the B0 byte4 register
  // (unlike "water" and "tray"). We recognize it by exclusion:
  // state = 0x0E WARNING but no bits in byte4. Experimentally verified.
  bool is_grounds_container_full() const {
    // Warning "waste bin full": state 0x0E + BB byte 30 = 0x03
    return machine_state_ == 0x0E && last_warning_code_ == 0x03;
  }
  // Warning "out of beans": state 0x0E + BB byte 30 = 0x14
  bool is_out_of_beans() const {
    return machine_state_ == 0x0E && last_warning_code_ == 0x14;
  }
  // Raw warning code (to discover new app-level warnings)
  uint8_t get_warning_code() const { return last_warning_code_; }
  uint8_t get_machine_state() const { return machine_state_; }

  void setup() override;
  void loop() override;

  // ─── COMMAND INJECTION ──────────────────────────────────────────────────
  // Builds and sends a packet as if it came from the Display.
  // cmd: command byte (e.g. 0x91 START; 0x93 SELECTION)
  // payload: payload byte vector (usually {0x01, 0xXX})
  // Returns true if sent; false if unsafe condition (e.g. injection already running)
  bool inject_command(uint8_t cmd, const std::vector<uint8_t> &payload);

  // High level helper to turn on machine
  // Sends: 91 [next_cnt] 01 0F (verified on real protocol)
  bool power_on();

  // High level helper to turn off machine
  // Sends in sequence: 93 [next_cnt] 01 01  then  91 [next_cnt+1] 01 10
  bool power_off();

  // ─── PHYSICAL POWER BUTTON RELAY CONTROL ────────────────────────────────
  // Simulates the physical power button press via a relay on power_button_pin_.
  // Useful when the mainboard is in deep-sleep and does not respond
  // to UART injection (requires full Display handshake).
  // duration_ms: contact closure time (default 200ms).
  void press_power_button(uint32_t duration_ms = 200);

  // "Smart" turn on: tries UART injection first; if the mainboard
  // is in deep-sleep (no recent packets), uses the relay directly.
  // "Deep-sleep" threshold: no Mainboard packets for over 3 seconds.
  bool power_on_smart();

  // ─── COFFEE RECIPES ─────────────────────────────────────────────────────
  // Injects the sequence to make an Espresso (sniffed parameters:
  // intensity 2; volume 30ml). Sequence:
  //   93 01 01            (selection)
  //   90 0C 00 02 00 03 03 00 1E 00 00 00 00 00   (espresso recipe)
  //   91 01 03            (start dispensing)
  // Pre-condition: machine in READY state 06.
  // Returns false if state is not compatible.
  bool make_espresso();

  // "Custom" Espresso: allows specifying volume, intensity, extra shot.
  // Mapping confirmed by comparative sniffing.
  // - volume_ml: 15-230 (ml of dispensed water)
  // - bean_amount: 0=min, 1=low, 2=med/max, 3=pre-ground
  // - extra_shot: false=normal, true=double (extra shot)
  // Out of range values are clamped to the valid limit.
  bool make_espresso_custom(uint8_t volume_ml, uint8_t bean_amount, bool extra_shot);

  // Cappuccino with custom parameters.
  // - coffee_ml: coffee volume (15-100ml; sniffed default 40)
  // - milk_ml: milk volume (60-300ml; sniffed default 120)
  // - bean_amount: 0=min, 1=low, 2=med/max, 3=pre-ground
  // - extra_shot: double coffee
  bool make_cappuccino(uint8_t coffee_ml = 40, uint16_t milk_ml = 120,
                       uint8_t bean_amount = 1, bool extra_shot = false);

  // Classic cappuccino (40ml coffee; 120ml milk; low beans; no extra).
  bool make_cappuccino_default() { return make_cappuccino(); }

  // Pure milk foam (no coffee).
  // - milk_ml: 40-400 (milk foam volume in ml)
  bool make_milk_foam(uint16_t milk_ml = 120);

  // Injects an arbitrary recipe. The payload is the 13 bytes following CMD 90.
  // To discover the payload of a new recipe:
  //   1) Wait for READY state (0x06)
  //   2) Select the drink on the physical display and press Start
  //   3) Look at the "Last recipe 90" sensor in HA - those bytes are the recipe
  //   4) Create an HA button calling make_recipe(...)
  bool make_recipe(const std::vector<uint8_t> &payload_90);

  // Setter for the text_sensor displaying the last captured 90 recipe.
  void set_sens_90(text_sensor::TextSensor *sens) { last_recipe_sensor_ = sens; }

 protected:
  bool debug_{false};
  bool sniff_mode_{false};
  bool bb_log_mode_{false};
  bool verbose_log_{false};  // default OFF to reduce traffic

  // Display->Mainboard Buffer and state
  uint8_t buf_disp_[MAX_PACKET_SIZE];
  uint8_t len_disp_{0};
  bool in_packet_disp_{false};
  uint8_t aa_count_disp_{0};

  // Mainboard->Display Buffer and state
  uint8_t buf_main_[MAX_PACKET_SIZE];
  uint8_t len_main_{0};
  bool in_packet_main_{false};
  uint8_t aa_count_main_{0};

  // Separate counters per direction
  uint8_t last_main_counter_{0};
  uint8_t last_disp_counter_{0};

  // SEPARATE counter for "real" Display commands (91, 93, 81, 83, 90).
  // The Display uses two counter sequences:
  // - a "fast" one for FF packets (handshake/keepalive)
  // - a "slow" one that only increments for real commands
  // To inject accepted commands we must use the slow sequence.
  uint8_t last_disp_cmd_counter_{0};
  bool disp_cmd_counter_seen_{false};

  // Anti-ghosting: the parser may erroneously interpret AA AA AA sequences
  // inside long packet payloads (e.g. 125-byte BB diagnostic) as a new header.
  // To filter false positives, we save the signature (cmd+counter+first payload byte)
  // of the last Display packet and ignore replicas within 100ms.
  uint8_t last_disp_cmd_{0};
  uint8_t last_disp_signature_{0};
  uint32_t last_real_cmd_ms_{0};

  // Hash of the last BB packet for log deduplication.
  uint32_t last_bb_hash_{0};

  // Last warning flags value (byte 4 of B0). If it changes, we log.
  uint8_t last_warning_flags_{0xFF};  // "impossible" value at boot to force first log

  // App warning code from BB byte 30:
  // 0x00=none; 0x03=waste bin; 0x05=water; 0x14=out of beans.
  // There might be others to discover.
  uint8_t last_warning_code_{0};

  // Auto fallback timer: if after UART power-off injection the machine
  // does not enter state 0x04/0x05 within 2 seconds, we call the physical relay.
  uint32_t pending_uart_off_check_ms_{0};

  // Packet statistics
  uint32_t packets_disp_ok_{0};
  uint32_t packets_disp_crc_fail_{0};
  uint32_t packets_main_ok_{0};
  uint32_t packets_main_crc_fail_{0};

  // Machine state
  uint8_t machine_state_{0};

  // Timing
  uint32_t last_packet_disp_ms_{0};
  uint32_t last_packet_main_ms_{0};

  // Injection: last injection timestamp (for debug/log)
  uint32_t last_injection_ms_{0};

  // Helpers
  void process_display_byte_(uint8_t byte);
  void process_mainboard_byte_(uint8_t byte);
  void on_display_packet_(uint8_t *data, uint8_t len);
  void on_mainboard_packet_(uint8_t *data, uint8_t len);
  std::string bytes_to_hex_(const uint8_t *data, uint8_t len);

  // CRC32 validation
  uint32_t crc32_compute_(const uint8_t *data, uint8_t len);
  bool validate_crc_(const uint8_t *packet, uint8_t total_len);
};

} // namespace philips_series_5400
} // namespace esphome