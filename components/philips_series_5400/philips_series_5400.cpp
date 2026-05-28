#include "philips_series_5400.h"
#include "esphome/core/hal.h"

namespace esphome {
namespace philips_series_5400 {

// Standard CRC32 polynomial (IEEE 802.3) - reversed 0xEDB88320
// Lookup table generated on the fly (alternative: static table)
static uint32_t crc32_table[256];
static bool crc32_table_initialized = false;

static void init_crc32_table() {
    if (crc32_table_initialized) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? (0xEDB88320 ^ (c >> 1)) : (c >> 1);
        }
        crc32_table[i] = c;
    }
    crc32_table_initialized = true;
}

uint32_t PhilipsSeries5400::crc32_compute_(const uint8_t *data, uint8_t len) {
    init_crc32_table();
    uint32_t crc = 0xFFFFFFFF;
    for (uint8_t i = 0; i < len; i++) {
        crc = crc32_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFF;
}

bool PhilipsSeries5400::validate_crc_(const uint8_t *packet, uint8_t total_len) {
    // Packet: AA AA AA [CMD] [CNT] [payload...] [CRC32 4 bytes] 55
    // CRC calculated on: everything except header (3) + CRC itself (4) + terminator (1)
    if (total_len < 9) return false; 

    uint8_t crc_data_len = total_len - 3 - 4 - 1; 
    const uint8_t *crc_data_start = packet + 3;   
    uint32_t computed = crc32_compute_(crc_data_start, crc_data_len);

    // Read received CRC 
    uint32_t received_le = (uint32_t)packet[total_len - 5]
                         | ((uint32_t)packet[total_len - 4] << 8)
                         | ((uint32_t)packet[total_len - 3] << 16)
                         | ((uint32_t)packet[total_len - 2] << 24);
    uint32_t received_be = ((uint32_t)packet[total_len - 5] << 24)
                         | ((uint32_t)packet[total_len - 4] << 16)
                         | ((uint32_t)packet[total_len - 3] << 8)
                         |  (uint32_t)packet[total_len - 2];

    return (computed == received_le) || (computed == received_be);
}

// ─── SETUP ───────────────────────────────────────────────────────────────────
void PhilipsSeries5400::setup() {
    init_crc32_table();
    if (power_button_pin_ != nullptr) {
        power_button_pin_->setup();
        power_button_pin_->digital_write(false);  // relay open = button not pressed
        ESP_LOGI(TAG, "Power button relay pin configured (initial state: open)");
    }
    ESP_LOGI(TAG, "Philips 5400 bridge started (SNIFF v2 mode - CRC validation active)");
}

// ─── LOOP ────────────────────────────────────────────────────────────────────
void PhilipsSeries5400::loop() {
    uint8_t byte;

    // Display -> Mainboard: bridge + sniff
    while (display_uart_->available()) {
        if (display_uart_->read_byte(&byte)) {
            mainboard_uart_->write_byte(byte);
            process_display_byte_(byte);
        }
    }

    // Mainboard -> Display: bridge + sniff
    while (mainboard_uart_->available()) {
        if (mainboard_uart_->read_byte(&byte)) {
            display_uart_->write_byte(byte);
            process_mainboard_byte_(byte);
        }
    }

    // ─── UART POWER OFF FALLBACK CHECK ───────────────────────────────────────
    // If there is a pending check and the time has come; verify if the
    // machine actually entered the power-off state. If not,
    // force it using the physical relay.
    if (pending_uart_off_check_ms_ != 0 && millis() >= pending_uart_off_check_ms_) {
        pending_uart_off_check_ms_ = 0;  // disarm timer
        if (machine_state_ == STATE_OFF || machine_state_ == 0x04) {
            ESP_LOGI(TAG, ">>> UART POWER OFF OK (state 0x%02X) - no fallback needed", machine_state_);
        } else {
            ESP_LOGW(TAG, ">>> UART POWER OFF FAILED (state still 0x%02X) - RELAY FALLBACK",
                     machine_state_);
            press_power_button(200);
        }
    }
}

// ─── DISPLAY -> MAINBOARD PARSER ─────────────────────────────────────────────
void PhilipsSeries5400::process_display_byte_(uint8_t byte) {

    // Count AA AA AA header ONLY if we are not already inside a valid packet
    if (byte == 0xAA) {
        aa_count_disp_++;
        if (aa_count_disp_ >= 3 && !in_packet_disp_) {
            len_disp_ = 3;
            buf_disp_[0] = 0xAA;
            buf_disp_[1] = 0xAA;
            buf_disp_[2] = 0xAA;
            in_packet_disp_ = true;
            return;
        }
    } else {
        aa_count_disp_ = 0;
    }

    if (!in_packet_disp_) return;

    if (len_disp_ < MAX_PACKET_SIZE) {
        buf_disp_[len_disp_++] = byte;
    } else {
        ESP_LOGW(TAG, "DISP->MB: buffer overflow at %d bytes, reset", len_disp_);
        in_packet_disp_ = false;
        len_disp_ = 0;
        aa_count_disp_ = 0;
        return;
    }

    if (byte == 0x55 && len_disp_ >= 9) {
        if (validate_crc_(buf_disp_, len_disp_)) {
            packets_disp_ok_++;
            on_display_packet_(buf_disp_, len_disp_);
            in_packet_disp_ = false;
            len_disp_ = 0;
            aa_count_disp_ = 0;
        }
    }
}

// ─── MAINBOARD -> DISPLAY PARSER ─────────────────────────────────────────────
void PhilipsSeries5400::process_mainboard_byte_(uint8_t byte) {

    if (byte == 0xAA) {
        aa_count_main_++;
        if (aa_count_main_ >= 3 && !in_packet_main_) {
            len_main_ = 3;
            buf_main_[0] = 0xAA;
            buf_main_[1] = 0xAA;
            buf_main_[2] = 0xAA;
            in_packet_main_ = true;
            return;
        }
    } else {
        aa_count_main_ = 0;
    }

    if (!in_packet_main_) return;

    if (len_main_ < MAX_PACKET_SIZE) {
        buf_main_[len_main_++] = byte;
    } else {
        ESP_LOGW(TAG, "MB->DISP: buffer overflow at %d bytes, reset", len_main_);
        in_packet_main_ = false;
        len_main_ = 0;
        aa_count_main_ = 0;
        return;
    }

    if (byte == 0x55 && len_main_ >= 9) {
        if (validate_crc_(buf_main_, len_main_)) {
            packets_main_ok_++;
            on_mainboard_packet_(buf_main_, len_main_);
            in_packet_main_ = false;
            len_main_ = 0;
            aa_count_main_ = 0;
        }
    }
}

// ─── ANALYZE DISPLAY -> MAINBOARD PACKET ─────────────────────────────────────
void PhilipsSeries5400::on_display_packet_(uint8_t *data, uint8_t len) {
    uint8_t cmd     = data[3];
    uint8_t counter = data[4];

    last_disp_counter_ = counter;

    // ─── ANTI-GHOSTING FILTER ────────────────────────────────────────────────
    bool is_real_cmd_for_filter = (cmd == 0x90 || cmd == 0x91 || cmd == 0x93 ||
                                    cmd == 0x81 || cmd == 0x83);
    uint32_t now_filter = millis();
    if (is_real_cmd_for_filter) {
        uint8_t signature = (len > 5) ? data[5] : 0;
        bool is_duplicate = (cmd == last_disp_cmd_ &&
                             counter == last_disp_cmd_counter_ &&
                             signature == last_disp_signature_ &&
                             (now_filter - last_real_cmd_ms_) < 100);
        if (is_duplicate) {
            // Ghost packet: do not log or update states
            return;
        }
        last_disp_cmd_ = cmd;
        last_disp_signature_ = signature;
        last_real_cmd_ms_ = now_filter;
    }

    // Track real command counter separately (NOT FF)
    if (cmd != 0xFF && cmd != 0xFE) {
        last_disp_cmd_counter_ = counter;
        disp_cmd_counter_seen_ = true;
    }

    uint32_t now = millis();
    uint32_t delta = (last_packet_disp_ms_ > 0) ? (now - last_packet_disp_ms_) : 0;
    last_packet_disp_ms_ = now;

    const uint8_t *payload = data + 5;
    uint8_t payload_len = (len > 10) ? (len - 10) : 0;

    const char *cmd_name = "UNKNOWN";
    switch (cmd) {
        case 0x90: cmd_name = "RECIPE"; break;
        case 0x91: cmd_name = "START"; break;
        case 0x93: cmd_name = "SELECTION"; break;
        case 0x81: cmd_name = "CMD_81"; break;
        case 0x83: cmd_name = "CMD_83"; break;
    }

    bool is_real_cmd = (cmd == 0x90 || cmd == 0x91 || cmd == 0x93 ||
                        cmd == 0x81 || cmd == 0x83);
    if (sniff_mode_) {
        if (is_real_cmd) {
            ESP_LOGW(TAG, ">>> SNIFF D->M [%02X %s] CNT=%02X payload=%s",
                cmd, cmd_name, counter,
                bytes_to_hex_(payload, payload_len).c_str());
        }
    } else if (verbose_log_ || is_real_cmd) {
        ESP_LOGI(TAG, "D->M [%02X %s] CNT=%02X len=%d dt=%ums payload=%s",
            cmd, cmd_name, counter, len, delta,
            bytes_to_hex_(payload, payload_len).c_str());
    }

    // ─── CATCH RECIPE 90 ─────────────────────────────────────────────────────
    if (cmd == 0x90 && last_recipe_sensor_ != nullptr) {
        std::string hex_str = bytes_to_hex_(payload, payload_len);
        if (last_recipe_sensor_->state != hex_str) {
            last_recipe_sensor_->publish_state(hex_str);
            ESP_LOGI(TAG, ">>> RECIPE CAPTURED: %s", hex_str.c_str());
        }
    }

    // ─── VERIFY CRC FOR REAL COMMANDS ────────────────────────────────────────
    if (!sniff_mode_ && (cmd == 0x91 || cmd == 0x93 || cmd == 0x81 || cmd == 0x83 || cmd == 0x90)) {
        if (len >= 5) {
            uint32_t crc_real = (uint32_t)data[len-5]
                              | ((uint32_t)data[len-4] << 8)
                              | ((uint32_t)data[len-3] << 16)
                              | ((uint32_t)data[len-2] << 24);
            uint32_t crc_calc = crc32_compute_(data + 3, len - 5 - 3);
            if (crc_real != crc_calc) {
                ESP_LOGW(TAG, "    >> CRC MISMATCH! real=%08X calc=%08X raw=%s",
                         crc_real, crc_calc, bytes_to_hex_(data, len).c_str());
            }
        }
    }
}

// ─── ANALYZE MAINBOARD -> DISPLAY PACKET ─────────────────────────────────────
void PhilipsSeries5400::on_mainboard_packet_(uint8_t *data, uint8_t len) {
    uint8_t cmd     = data[3];
    uint8_t counter = data[4];

    last_main_counter_ = counter;

    uint32_t now = millis();
    uint32_t delta = (last_packet_main_ms_ > 0) ? (now - last_packet_main_ms_) : 0;
    last_packet_main_ms_ = now;

    const uint8_t *payload = data + 5;
    uint8_t payload_len = (len > 10) ? (len - 10) : 0;

    const char *cmd_name = "UNKNOWN";
    switch (cmd) {
        case 0xB0: cmd_name = "STATE"; break;
        case 0xB5: cmd_name = "B5"; break;
        case 0xBA: cmd_name = "BA"; break;
        case 0xFF: cmd_name = "ACK"; break;
        case 0xFE: cmd_name = "FE"; break;
    }

    // State packet B0 with state change
    if (cmd == 0xB0 && payload_len > 4) {
        uint8_t state = payload[1];
        uint8_t warning_flags = payload[4];

        if (state != machine_state_) {
            machine_state_ = state;
            const char *state_str = "?";
            if (state == STATE_OFF)      state_str = "OFF";
            if (state == STATE_STARTING) state_str = "STARTING";
            if (state == STATE_HEATING)  state_str = "HEATING";
            if (state == STATE_ON)       state_str = "READY";
            if (state == STATE_WORKING)  state_str = "WORKING";
            if (state == 0x01)           state_str = "INIT";
            if (state == 0x04)           state_str = "TURNING OFF";
            if (state == 0x0C)           state_str = "DISPENSING DONE";
            if (state == 0x0E)           state_str = "WARNING";
            ESP_LOGI(TAG, "*** MACHINE STATE: %s (0x%02X) ***", state_str, state);
            if (work_sensor_ != nullptr) {
                work_sensor_->publish_state(state);
            }
        }

        // Decode warning flags from B0 byte 4
        if (warning_flags != last_warning_flags_) {
            last_warning_flags_ = warning_flags;
            if (warning_flags == 0) {
                ESP_LOGW(TAG, "### WARNING CLEARED (byte4 B0 = 0x00) ###");
            } else {
                ESP_LOGW(TAG, "### WARNING ACTIVE byte4=0x%02X (bin=%c%c%c%c%c%c%c%c) ###",
                         warning_flags,
                         (warning_flags & 0x80) ? '1' : '0',
                         (warning_flags & 0x40) ? '1' : '0',
                         (warning_flags & 0x20) ? '1' : '0',
                         (warning_flags & 0x10) ? '1' : '0',
                         (warning_flags & 0x08) ? '1' : '0',
                         (warning_flags & 0x04) ? '1' : '0',
                         (warning_flags & 0x02) ? '1' : '0',
                         (warning_flags & 0x01) ? '1' : '0');
                if (warning_flags & 0x40) ESP_LOGW(TAG, "    bit6 (0x40): WATER PROBLEM (low level or missing tank)");
                if (warning_flags & 0x80) ESP_LOGW(TAG, "    bit7 (0x80): DRIP TRAY / WASTE BIN OPEN");
                if (warning_flags & 0x20) ESP_LOGW(TAG, "    bit5 (0x20): unknown warning");
                if (warning_flags & 0x10) ESP_LOGW(TAG, "    bit4 (0x10): unknown warning");
                if (warning_flags & 0x08) ESP_LOGW(TAG, "    bit3 (0x08): unknown warning");
                if (warning_flags & 0x04) ESP_LOGW(TAG, "    bit2 (0x04): unknown warning");
                if (warning_flags & 0x02) ESP_LOGW(TAG, "    bit1 (0x02): unknown warning");
                if (warning_flags & 0x01) ESP_LOGW(TAG, "    bit0 (0x01): unknown warning");
            }
        }
    }

    // ─── SPECIFIC LOG FOR BB (DIAGNOSTICS) ───────────────────────────────────
    if (cmd == 0xBB && payload_len > 30) {
        uint8_t warning_code = payload[30];
        if (warning_code != last_warning_code_) {
            last_warning_code_ = warning_code;
            const char *desc = "unknown";
            switch (warning_code) {
                case 0x00: desc = "none"; break;
                case 0x03: desc = "WASTE BIN FULL"; break;
                case 0x05: desc = "WATER (low or missing)"; break;
                case 0x14: desc = "OUT OF BEANS"; break;
            }
            ESP_LOGW(TAG, "### WARNING CODE BB[30] = 0x%02X (%s) ###",
                     warning_code, desc);
        }
    }

    if (bb_log_mode_ && cmd == 0xBB && payload_len >= 100) {
        uint32_t hash = 0;
        for (uint8_t i = 0; i < payload_len; i++) {
            hash = hash * 31 + payload[i];
        }
        if (hash != last_bb_hash_) {
            last_bb_hash_ = hash;
            ESP_LOGW(TAG, "=== BB UPDATE (state=0x%02X) ===", machine_state_);
            char line[256];
            for (uint8_t row = 0; row < payload_len; row += 16) {
                int pos = sprintf(line, "  [%3d..%3d]:", row, row + 15);
                for (uint8_t i = 0; i < 16 && (row + i) < payload_len; i++) {
                    pos += sprintf(line + pos, " %02X", payload[row + i]);
                }
                ESP_LOGW(TAG, "%s", line);
            }
        }
    }

    if (sniff_mode_) {
        if (cmd == 0xFE) {
            ESP_LOGW(TAG, ">>> SNIFF M->D [%02X FE] CNT=%02X payload=%s",
                cmd, counter, bytes_to_hex_(payload, payload_len).c_str());
        }
    } else if (verbose_log_) {
        ESP_LOGI(TAG, "M->D [%02X %s] CNT=%02X len=%d dt=%ums payload=%s",
            cmd, cmd_name, counter, len, delta,
            bytes_to_hex_(payload, payload_len).c_str());
    }
}

// ─── UTILITY: bytes -> hex string ────────────────────────────────────────────
std::string PhilipsSeries5400::bytes_to_hex_(const uint8_t *data, uint8_t len) {
    std::string result;
    result.reserve(len * 3);
    char buf[4];
    for (uint8_t i = 0; i < len; i++) {
        snprintf(buf, sizeof(buf), "%02X ", data[i]);
        result += buf;
    }
    if (!result.empty()) result.pop_back();
    return result;
}

// ─── COMMAND INJECTION ───────────────────────────────────────────────────────
bool PhilipsSeries5400::inject_command(uint8_t cmd, const std::vector<uint8_t> &payload) {
    if (mainboard_uart_ == nullptr) {
        ESP_LOGE(TAG, "INJECTION FAILED: mainboard_uart not configured");
        return false;
    }

    if (!disp_cmd_counter_seen_) {
        ESP_LOGW(TAG, "INJECTION FAILED: no real Display command seen yet, "
                      "unknown starting counter. Press a button on the machine "
                      "(e.g., turn on/off) so I can learn it.");
        return false;
    }

    uint8_t next_cnt = (last_disp_cmd_counter_ + 1) & 0xFF;

    std::vector<uint8_t> pkt;
    pkt.reserve(3 + 2 + payload.size() + 4 + 1);

    pkt.push_back(0xAA);
    pkt.push_back(0xAA);
    pkt.push_back(0xAA);
    pkt.push_back(cmd);
    pkt.push_back(next_cnt);
    for (uint8_t b : payload) pkt.push_back(b);

    uint32_t crc = crc32_compute_(pkt.data() + 3, pkt.size() - 3);
    pkt.push_back(crc & 0xFF);
    pkt.push_back((crc >> 8) & 0xFF);
    pkt.push_back((crc >> 16) & 0xFF);
    pkt.push_back((crc >> 24) & 0xFF);

    pkt.push_back(0x55);

    mainboard_uart_->write_array(pkt.data(), pkt.size());
    mainboard_uart_->flush(); 

    last_injection_ms_ = millis();
    last_disp_cmd_counter_ = next_cnt;

    ESP_LOGI(TAG, ">>> INJECTED [%02X] CNT=%02X len=%d payload=%s pkt=%s",
        cmd, next_cnt, (int)pkt.size(),
        bytes_to_hex_(payload.data(), payload.size()).c_str(),
        bytes_to_hex_(pkt.data(), pkt.size()).c_str());

    return true;
}

bool PhilipsSeries5400::power_on() {
    if (machine_state_ == 0x01 || machine_state_ == 0x02 ||
        machine_state_ == STATE_ON || machine_state_ == STATE_WORKING ||
        machine_state_ == STATE_HEATING) {
        ESP_LOGW(TAG, "POWER ON IGNORED: machine already on (state 0x%02X)",
                 machine_state_);
        return false;
    }
    ESP_LOGI(TAG, ">>> POWER ON COMMAND: injecting 91 01 0F (current state 0x%02X)",
             machine_state_);
    return inject_command(0x91, {0x01, 0x0F});
}

bool PhilipsSeries5400::power_off() {
    if (machine_state_ == STATE_OFF || machine_state_ == 0x04) {
        ESP_LOGW(TAG, "POWER OFF IGNORED: machine already off (state 0x%02X)",
                 machine_state_);
        return false;
    }
    ESP_LOGI(TAG, ">>> POWER OFF COMMAND: injecting 93 01 01 + 91 01 10 (state 0x%02X)",
             machine_state_);
    if (!inject_command(0x93, {0x01, 0x01})) return false;
    delay(2);
    if (!inject_command(0x91, {0x01, 0x10})) return false;

    pending_uart_off_check_ms_ = millis() + 2000;
    return true;
}

// ─── PHYSICAL POWER BUTTON RELAY CONTROL ─────────────────────────────────────
void PhilipsSeries5400::press_power_button(uint32_t duration_ms) {
    if (power_button_pin_ == nullptr) {
        ESP_LOGE(TAG, "BUTTON PRESS FAILED: power_button_pin not configured");
        return;
    }
    ESP_LOGI(TAG, ">>> PHYSICAL POWER BUTTON PRESS (relay closed for %ums)",
             duration_ms);
    power_button_pin_->digital_write(true);   // close contact
    delay(duration_ms);
    power_button_pin_->digital_write(false);  // open contact
    ESP_LOGI(TAG, "    relay open");
}

bool PhilipsSeries5400::power_on_smart() {
    uint32_t now = millis();
    uint32_t silence_ms = (last_packet_main_ms_ > 0) ? (now - last_packet_main_ms_) : UINT32_MAX;
    const uint32_t DEEP_SLEEP_THRESHOLD_MS = 3000;

    if (silence_ms < DEEP_SLEEP_THRESHOLD_MS) {
        ESP_LOGI(TAG, ">>> SMART POWER ON: mainboard awake (silence=%ums) -> using UART injection",
                 silence_ms);
        return power_on();
    } else {
        ESP_LOGI(TAG, ">>> SMART POWER ON: mainboard sleeping (silence=%ums) -> using physical relay",
                 silence_ms);
        if (power_button_pin_ == nullptr) {
            ESP_LOGW(TAG, "    relay not configured; trying UART injection anyway");
            return power_on();
        }
        press_power_button();
        return true;
    }
}

// ─── COFFEE RECIPES ──────────────────────────────────────────────────────────
bool PhilipsSeries5400::make_espresso() {
    return make_espresso_custom(30, 2, false);
}

bool PhilipsSeries5400::make_espresso_custom(uint8_t volume_ml, uint8_t bean_amount, bool extra_shot) {
    if (volume_ml < 15)  volume_ml = 15;
    if (volume_ml > 230) volume_ml = 230;
    if (bean_amount > 3) bean_amount = 3;

    ESP_LOGI(TAG, ">>> CUSTOM ESPRESSO: volume=%uml beans=%u extra_shot=%s",
             volume_ml, bean_amount, extra_shot ? "yes" : "no");

    std::vector<uint8_t> payload = {
        0x0C,                           // [0] Espresso code
        0x00,                           // [1] High byte
        bean_amount,                    // [2] Bean amount
        (uint8_t)(extra_shot ? 0x02 : 0x00),  // [3] Extra shot
        0x01,                           // [4] Constant
        0x03,                           // [5] Constant
        0x00,                           // [6] Constant
        volume_ml,                      // [7] Water volume in ml
        0x00, 0x00, 0x00, 0x00, 0x00,   // [8-12] Reserved
    };
    return make_recipe(payload);
}

// ─── CAPPUCCINO ─────────────────────────────────────────────────────────────
bool PhilipsSeries5400::make_cappuccino(uint8_t coffee_ml, uint16_t milk_ml,
                                         uint8_t bean_amount, bool extra_shot) {
    if (coffee_ml < 15)  coffee_ml = 15;
    if (coffee_ml > 100) coffee_ml = 100;
    if (milk_ml < 60)    milk_ml = 60;
    if (milk_ml > 300)   milk_ml = 300;
    if (bean_amount > 3) bean_amount = 3;

    ESP_LOGI(TAG, ">>> CAPPUCCINO: coffee=%uml milk=%uml beans=%u extra_shot=%s",
             coffee_ml, milk_ml, bean_amount, extra_shot ? "yes" : "no");

    std::vector<uint8_t> payload = {
        0x0C,                                  // [0] Family
        0x03,                                  // [1] Cappuccino type
        bean_amount,                           // [2] Bean amount
        (uint8_t)(extra_shot ? 0x02 : 0x00),   // [3] Extra shot
        0x03,                                  // [4] Constant
        0x03,                                  // [5] Constant
        0x64,                                  // [6] Foam percentage (100%)
        coffee_ml,                             // [7] Coffee volume (low)
        0x00,                                  // [8] Coffee volume (high)
        (uint8_t)(milk_ml & 0xFF),             // [9] Milk volume low
        (uint8_t)((milk_ml >> 8) & 0xFF),      // [10] Milk volume high
        0x00, 0x00,                            // [11..12] Reserved
    };
    return make_recipe(payload);
}

// ─── MILK FOAM ──────────────────────────────────────────────────────────────
bool PhilipsSeries5400::make_milk_foam(uint16_t milk_ml) {
    if (milk_ml < 40)  milk_ml = 40;
    if (milk_ml > 400) milk_ml = 400;

    ESP_LOGI(TAG, ">>> MILK FOAM: %uml", milk_ml);

    std::vector<uint8_t> payload = {
        0x0C,                                  // [0] Family
        0x04,                                  // [1] Milk Foam type
        0x03,                                  // [2] Constant
        0x00,                                  // [3]
        0x00,                                  // [4]
        0x00,                                  // [5]
        0x64,                                  // [6] Foam 100%
        (uint8_t)(milk_ml & 0xFF),             // [7] Milk volume low
        (uint8_t)((milk_ml >> 8) & 0xFF),      // [8] Milk volume high
        0x00, 0x00, 0x00, 0x00,                // [9..12] Reserved
    };
    return make_recipe(payload);
}

// ─── GENERIC RECIPE ─────────────────────────────────────────────────────────
bool PhilipsSeries5400::make_recipe(const std::vector<uint8_t> &payload_90) {
    if (machine_state_ != STATE_ON) {
        const char *suggestion = "?";
        if (machine_state_ == STATE_OFF)      suggestion = "machine off; turn on first";
        if (machine_state_ == STATE_HEATING)  suggestion = "machine heating; wait for state 06";
        if (machine_state_ == STATE_WORKING)  suggestion = "dispensing already in progress";
        if (machine_state_ == STATE_STARTING) suggestion = "machine starting; wait for state 06";
        ESP_LOGW(TAG, "RECIPE IGNORED: current state 0x%02X (%s); expected 0x06 READY",
                 machine_state_, suggestion);
        return false;
    }
    if (payload_90.size() != 13) {
        ESP_LOGW(TAG, "RECIPE IGNORED: payload must be 13 bytes (was %u)",
                 (unsigned)payload_90.size());
        return false;
    }
    ESP_LOGI(TAG, ">>> RECIPE: 93 + 90(%s) + 91", bytes_to_hex_(payload_90.data(), payload_90.size()).c_str());

    if (!inject_command(0x93, {0x01, 0x01})) return false;
    delay(2);
    if (!inject_command(0x90, payload_90)) return false;
    delay(2);
    return inject_command(0x91, {0x01, 0x03});
}

} // namespace philips_series_5400
} // namespace esphome