#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <math.h>
#include <sys/time.h>
#include <time.h>

#include "USB.h"
#include "USBHIDKeyboard.h"
#include "accounts.h"
#include "secrets.h"
#include "totp.h"
#include "yboard.h"

USBHIDKeyboard Keyboard;

// Tuning constants
constexpr uint8_t LED_RING_BRIGHTNESS = 25;
constexpr unsigned long DEBOUNCE_MS = 50;
constexpr uint32_t TOTP_PERIOD_SEC = 30;
constexpr int64_t KNOB_TICKS_PER_DETENT = 2;  // Y-Board uses attachHalfQuad
constexpr unsigned long LED_REFRESH_MS = 50;  // 20 FPS for smooth LED ring
constexpr unsigned long TYPE_FLASH_MS = 250;
constexpr unsigned long TYPE_TOAST_MS = 600;
constexpr unsigned long FEEDBACK_FLASH_MS = 350;
constexpr time_t MIN_VALID_EPOCH = 1700000000L;

// Security / Lock Screen settings (Konami Code!)
constexpr uint8_t PIN_CODE[] = {
    YBoardV4::button_up,
    YBoardV4::button_up,
    YBoardV4::button_down,
    YBoardV4::button_down,
    YBoardV4::button_left,
    YBoardV4::button_right,
    YBoardV4::button_left,
    YBoardV4::button_right,
};
constexpr size_t PIN_LENGTH = sizeof(PIN_CODE) / sizeof(PIN_CODE[0]);
constexpr uint8_t MAX_FAILED_ATTEMPTS = 3;
constexpr unsigned long LOCKOUT_DURATION_MS = 15000;  // 15s demo-friendly lockout
constexpr unsigned long AUTO_LOCK_MS = 60000;         // 60s inactivity auto-lock

enum class AppState {
  LOCKED,
  UNLOCKED,
  LOCKOUT,
};

AppState app_state = AppState::LOCKED;
volatile bool time_synced = false;
volatile bool ntp_just_synced = false;
volatile bool wifi_sync_active = false;
size_t current_account = 0;

// PIN & lockout state
uint8_t pin_input[PIN_LENGTH];
size_t pin_idx = 0;
uint8_t failed_attempts = 0;
unsigned long lockout_start_ms = 0;
unsigned long last_activity_ms = 0;

// Visual feedback timers
unsigned long last_typed_ms = 0;
unsigned long feedback_flash_until_ms = 0;
CRGB feedback_flash_color = CRGB::Black;
bool oled_dirty = true;

// Background FreeRTOS task on Core 0: connects to known Wi-Fi networks,
// fetches UTC time via NTP, then shuts Wi-Fi off cleanly.
void wifi_ntp_sync_task(void * /*param*/) {
  wifi_sync_active = true;

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);

  WiFiMulti wifi_multi;
  for (size_t i = 0; i < NUM_WIFI_NETWORKS; ++i) {
    wifi_multi.addAP(WIFI_NETWORKS[i].ssid, WIFI_NETWORKS[i].password);
  }

  // Try connecting for up to ~45s unless Serial syncs first
  unsigned long start_ms = millis();
  bool connected = false;
  while (!time_synced && (millis() - start_ms) < 45000UL) {
    if (wifi_multi.run(5000) == WL_CONNECTED) {
      connected = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }

  if (connected && !time_synced) {
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com", "time.google.com");

    // Wait up to 15s for NTP response
    unsigned long ntp_start = millis();
    while (!time_synced && (millis() - ntp_start) < 15000UL) {
      if (time(nullptr) > MIN_VALID_EPOCH) {
        time_synced = true;
        ntp_just_synced = true;
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(200));
    }
  }

  // Shut Wi-Fi completely off once synced (or timed out) to save power & air-gap
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);
  wifi_sync_active = false;
  vTaskDelete(nullptr);
}

// Floor division so negative rotary encoder counts wrap cleanly per detent
int64_t floor_div(int64_t a, int64_t b) {
  int64_t q = a / b;
  int64_t r = a % b;
  if (r != 0 && ((r < 0) != (b < 0))) {
    q -= 1;
  }
  return q;
}

void trigger_led_flash(CRGB color, unsigned long now_ms,
                       unsigned long duration_ms = FEEDBACK_FLASH_MS) {
  feedback_flash_color = color;
  feedback_flash_until_ms = now_ms + duration_ms;
}

void lock_device(unsigned long /*now_ms*/, bool play_sound) {
  app_state = AppState::LOCKED;
  pin_idx = 0;
  oled_dirty = true;
  if (play_sound) {
    Yboard.play_notes_background("T240 V3 O5 G16 E16 C16");
  }
  Serial.println("Device LOCKED");
}

// Non-blocking Serial parser for "T<unix_timestamp>\n" (fallback in any state)
void poll_serial_time_sync() {
  static char line_buf[32];
  static size_t line_idx = 0;

  while (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());
    if (c == '\r') {
      continue;
    }

    if (c == '\n') {
      line_buf[line_idx] = '\0';
      if (line_idx > 1 && (line_buf[0] == 'T' || line_buf[0] == 't')) {
        long long ts = strtoll(line_buf + 1, nullptr, 10);
        if (ts > static_cast<long long>(MIN_VALID_EPOCH)) {
          struct timeval tv;
          tv.tv_sec = static_cast<time_t>(ts);
          tv.tv_usec = 0;
          settimeofday(&tv, nullptr);

          time_synced = true;
          oled_dirty = true;
          Yboard.set_status_led_color(0, 255, 0);  // Green = RTC synced
          Serial.printf("TIME_OK %lld\n", ts);
        } else {
          Serial.printf("TIME_ERR invalid timestamp: %s\n", line_buf);
        }
      }
      line_idx = 0;
    } else if (line_idx < sizeof(line_buf) - 1) {
      line_buf[line_idx++] = c;
    } else {
      line_idx = 0;
    }
  }
}

// Returns button index (1..5) on a debounced rising edge, or 0 if none pressed
uint8_t poll_dpad_press(unsigned long now_ms) {
  static bool last_state[5] = {false, false, false, false, false};
  static unsigned long last_press_ms[5] = {0, 0, 0, 0, 0};

  uint8_t pressed_btn = 0;
  for (uint8_t b = 1; b <= 5; ++b) {
    bool cur = Yboard.get_button(b);
    if (cur && !last_state[b - 1] && (now_ms - last_press_ms[b - 1] >= DEBOUNCE_MS)) {
      last_press_ms[b - 1] = now_ms;
      if (pressed_btn == 0) {
        pressed_btn = b;
      }
    }
    last_state[b - 1] = cur;
  }
  return pressed_btn;
}

void handle_locked_input(uint8_t btn, unsigned long now_ms) {
  if (btn == 0) {
    return;
  }

  // Center button clears the current partial PIN entry
  if (btn == YBoardV4::button_center) {
    if (pin_idx > 0) {
      pin_idx = 0;
      oled_dirty = true;
      Yboard.play_notes_background("T240 V3 O4 G16 C16");
    }
    return;
  }

  // Record directional input
  pin_input[pin_idx++] = btn;
  oled_dirty = true;

  if (pin_idx < PIN_LENGTH) {
    Yboard.play_notes_background("T400 V3 O6 C32");
    return;
  }

  // Verify PIN
  bool match = true;
  for (size_t i = 0; i < PIN_LENGTH; ++i) {
    if (pin_input[i] != PIN_CODE[i]) {
      match = false;
      break;
    }
  }
  pin_idx = 0;

  if (match) {
    failed_attempts = 0;
    app_state = AppState::UNLOCKED;
    last_activity_ms = now_ms;
    Yboard.reset_knob();
    trigger_led_flash(CRGB(0, 255, 80), now_ms, 300);
    Yboard.play_notes_background("T240 V3 O5 C16 E16 G16 O6 C8");
    Serial.println("Device UNLOCKED");
  } else {
    failed_attempts++;
    trigger_led_flash(CRGB(255, 0, 0), now_ms, 400);
    if (failed_attempts >= MAX_FAILED_ATTEMPTS) {
      app_state = AppState::LOCKOUT;
      lockout_start_ms = now_ms;
      Yboard.play_notes_background("T160 V3 O3 E8 C8 B-4");
      Serial.println("LOCKOUT triggered (3 failed PIN attempts)");
    } else {
      Yboard.play_notes_background("T200 V3 O3 D16 B-8");
      Serial.printf("Wrong PIN (%u/%u)\n", failed_attempts, MAX_FAILED_ATTEMPTS);
    }
  }
  oled_dirty = true;
}

void update_account_from_knob(unsigned long now_ms) {
  static int64_t last_detent = 0;
  int64_t detent = floor_div(Yboard.get_knob(), KNOB_TICKS_PER_DETENT);
  if (app_state != AppState::UNLOCKED) {
    last_detent = detent;
    return;
  }

  if (detent != last_detent) {
    int64_t delta = detent - last_detent;
    last_detent = detent;

    int64_t next = (static_cast<int64_t>(current_account) + delta) %
                   static_cast<int64_t>(NUM_ACCOUNTS);
    if (next < 0) {
      next += static_cast<int64_t>(NUM_ACCOUNTS);
    }
    current_account = static_cast<size_t>(next);
    last_activity_ms = now_ms;
    oled_dirty = true;
  }
}

void update_led_ring(unsigned long now_ms) {
  static unsigned long last_led_ms = 0;
  if (now_ms - last_led_ms < LED_REFRESH_MS) {
    return;
  }
  last_led_ms = now_ms;

  // Priority 1: momentary feedback flash (unlock green, wrong PIN red, HID cyan)
  if (now_ms < feedback_flash_until_ms) {
    fill_solid(Yboard.leds, Yboard.num_leds, feedback_flash_color);
    FastLED.show();
    return;
  }

  // Priority 2: LOCKOUT flashing red alarm
  if (app_state == AppState::LOCKOUT) {
    float pulse = 0.25f + 0.75f * (0.5f + 0.5f * sinf((now_ms % 450UL) / 450.0f * 2.0f * PI));
    fill_solid(Yboard.leds, Yboard.num_leds, CRGB(static_cast<uint8_t>(255.0f * pulse), 0, 0));
    FastLED.show();
    return;
  }

  // Priority 3: LOCKED subtle breathing indigo/blue glow
  if (app_state == AppState::LOCKED) {
    float phase = (now_ms % 2600UL) / 2600.0f * 2.0f * PI;
    uint8_t b = static_cast<uint8_t>(30.0f + 70.0f * (0.5f + 0.5f * sinf(phase)));
    uint8_t r = b / 3;
    fill_solid(Yboard.leds, Yboard.num_leds, CRGB(r, 0, b));
    FastLED.show();
    return;
  }

  // Priority 4: UNLOCKED but waiting for time sync
  if (!time_synced) {
    float phase = (now_ms % 2000UL) / 2000.0f * 2.0f * PI;
    uint8_t val = static_cast<uint8_t>(25.0f + 55.0f * (0.5f + 0.5f * sinf(phase)));
    fill_solid(Yboard.leds, Yboard.num_leds, CRGB(0, 0, val));
    FastLED.show();
    return;
  }

  // Priority 5: UNLOCKED + synced -> smooth 35-LED 30-second countdown ring
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  double sec_in_period =
      static_cast<double>(static_cast<uint64_t>(tv.tv_sec) % TOTP_PERIOD_SEC) +
      (static_cast<double>(tv.tv_usec) / 1000000.0);
  double remaining = static_cast<double>(TOTP_PERIOD_SEC) - sec_in_period;
  if (remaining < 0.0) {
    remaining = 0.0;
  }

  int lit = static_cast<int>(
      ceil((remaining / static_cast<double>(TOTP_PERIOD_SEC)) * Yboard.num_leds));
  if (lit < 0) lit = 0;
  if (lit > Yboard.num_leds) lit = Yboard.num_leds;

  CRGB color;
  if (remaining > 15.0) {
    color = CRGB(0, 220, 40);  // Green
  } else if (remaining > 5.0) {
    color = CRGB(255, 160, 0);  // Yellow / Amber
  } else {
    float pulse = 0.35f + 0.65f * (0.5f + 0.5f * sinf((now_ms % 500UL) / 500.0f * 2.0f * PI));
    color = CRGB(static_cast<uint8_t>(255.0f * pulse), 0, 0);
  }

  for (int i = 0; i < Yboard.num_leds; ++i) {
    Yboard.leds[i] = (i < lit) ? color : CRGB::Black;
  }
  FastLED.show();
}

void draw_padlock_icon(int16_t x, int16_t y) {
  Yboard.display.drawCircle(x + 5, y + 4, 3, SSD1306_WHITE);
  Yboard.display.fillRect(x + 1, y + 5, 9, 4, SSD1306_BLACK);
  Yboard.display.fillRect(x, y + 5, 11, 8, SSD1306_WHITE);
  Yboard.display.fillRect(x + 5, y + 8, 1, 3, SSD1306_BLACK);
}

void render_oled(unsigned long now_ms, time_t now_sec, const char code[7],
                 bool hid_enabled, bool auto_enter) {
  Yboard.display.clearDisplay();
  Yboard.display.setTextColor(SSD1306_WHITE);

  if (app_state == AppState::LOCKOUT) {
    unsigned long elapsed = now_ms - lockout_start_ms;
    unsigned long rem_ms = (elapsed < LOCKOUT_DURATION_MS) ? (LOCKOUT_DURATION_MS - elapsed) : 0;
    unsigned long rem_s = (rem_ms + 999UL) / 1000UL;

    Yboard.display.setTextSize(2);
    Yboard.display.setCursor(10, 4);
    Yboard.display.print("LOCKED OUT");

    Yboard.display.drawLine(0, 23, 127, 23, SSD1306_WHITE);

    Yboard.display.setTextSize(1);
    Yboard.display.setCursor(10, 30);
    Yboard.display.print("Too many failed PINs");

    int bar_w = static_cast<int>((rem_ms * 124UL) / LOCKOUT_DURATION_MS);
    Yboard.display.drawRect(0, 42, 128, 7, SSD1306_WHITE);
    if (bar_w > 0) {
      Yboard.display.fillRect(2, 44, bar_w, 3, SSD1306_WHITE);
    }

    char wait_buf[20];
    snprintf(wait_buf, sizeof(wait_buf), "Retry in %lus", rem_s);
    int16_t wx = (128 - static_cast<int16_t>(strlen(wait_buf) * 6)) / 2;
    Yboard.display.setCursor(wx, 54);
    Yboard.display.print(wait_buf);
    Yboard.display.display();
    return;
  }

  if (app_state == AppState::LOCKED) {
    draw_padlock_icon(14, 3);
    Yboard.display.setTextSize(2);
    Yboard.display.setCursor(32, 2);
    Yboard.display.print("Y-KEY");

    Yboard.display.drawLine(0, 20, 127, 20, SSD1306_WHITE);

    // 8 PIN progress dots centered cleanly across 128px width
    constexpr int16_t spacing = 14;
    constexpr int16_t radius = 4;
    int16_t start_x = 64 - ((static_cast<int16_t>(PIN_LENGTH) - 1) * spacing) / 2;
    for (size_t i = 0; i < PIN_LENGTH; ++i) {
      int16_t cx = start_x + static_cast<int16_t>(i) * spacing;
      if (i < pin_idx) {
        Yboard.display.fillCircle(cx, 35, radius, SSD1306_WHITE);
      } else {
        Yboard.display.drawCircle(cx, 35, radius, SSD1306_WHITE);
      }
    }

    Yboard.display.setTextSize(1);
    if (failed_attempts > 0) {
      char err_buf[24];
      snprintf(err_buf, sizeof(err_buf), "Wrong PIN (%u left)",
               static_cast<unsigned>(MAX_FAILED_ATTEMPTS - failed_attempts));
      int16_t ex = (128 - static_cast<int16_t>(strlen(err_buf) * 6)) / 2;
      Yboard.display.setCursor(ex, 52);
      Yboard.display.print(err_buf);
    } else {
      const char *hint = time_synced
                             ? "Enter D-Pad PIN"
                             : (wifi_sync_active ? "PIN (WiFi syncing...)" : "PIN (Sync via USB)");
      int16_t hx = (128 - static_cast<int16_t>(strlen(hint) * 6)) / 2;
      Yboard.display.setCursor(hx, 52);
      Yboard.display.print(hint);
    }
    Yboard.display.display();
    return;
  }

  // UNLOCKED state
  if (!time_synced) {
    Yboard.display.setTextSize(2);
    Yboard.display.setCursor(34, 4);
    Yboard.display.print("Y-KEY");

    Yboard.display.drawLine(0, 24, 127, 24, SSD1306_WHITE);

    Yboard.display.setTextSize(1);
    const char *msg = wifi_sync_active ? "Syncing via WiFi NTP" : "Waiting for time sync";
    int16_t mx = (128 - static_cast<int16_t>(strlen(msg) * 6)) / 2;
    Yboard.display.setCursor(mx, 34);
    Yboard.display.print(msg);
    Yboard.display.setCursor(12, 48);
    Yboard.display.print("or run sync_time.ps1");
    Yboard.display.display();
    return;
  }

  // Top row: Account name (left) + index (right)
  Yboard.display.setTextSize(1);
  Yboard.display.setCursor(0, 0);
  Yboard.display.print(ACCOUNTS[current_account].name);

  char idx_buf[12];
  snprintf(idx_buf, sizeof(idx_buf), "%u/%u", static_cast<unsigned>(current_account + 1),
           static_cast<unsigned>(NUM_ACCOUNTS));
  int16_t idx_x = 128 - static_cast<int16_t>(strlen(idx_buf) * 6);
  Yboard.display.setCursor(idx_x, 0);
  Yboard.display.print(idx_buf);

  Yboard.display.drawLine(0, 10, 127, 10, SSD1306_WHITE);

  // Center: Big 6-digit code ("123 456") or brief "TYPED!" confirmation
  bool show_toast = (last_typed_ms != 0 && (now_ms - last_typed_ms) < TYPE_TOAST_MS);
  Yboard.display.setTextSize(2);
  if (show_toast) {
    Yboard.display.setCursor(28, 18);
    Yboard.display.print("TYPED!");
  } else {
    char formatted[8];
    snprintf(formatted, sizeof(formatted), "%.3s %.3s", code, code + 3);
    Yboard.display.setCursor(22, 18);
    Yboard.display.print(formatted);
  }

  // Countdown bar
  uint32_t secs_left =
      TOTP_PERIOD_SEC - (static_cast<uint64_t>(now_sec) % TOTP_PERIOD_SEC);
  int bar_w = static_cast<int>((secs_left * 124UL) / TOTP_PERIOD_SEC);
  Yboard.display.drawRect(0, 40, 128, 7, SSD1306_WHITE);
  if (bar_w > 0) {
    Yboard.display.fillRect(2, 42, bar_w, 3, SSD1306_WHITE);
  }

  // Bottom row: HID switch status (left) + seconds left (right)
  Yboard.display.setTextSize(1);
  Yboard.display.setCursor(0, 54);
  if (hid_enabled) {
    Yboard.display.print(auto_enter ? "HID:ON +ENT" : "HID:ON");
  } else {
    Yboard.display.print("VIEW ONLY");
  }

  char sec_buf[8];
  snprintf(sec_buf, sizeof(sec_buf), "%2lus", static_cast<unsigned long>(secs_left));
  int16_t sec_x = 128 - static_cast<int16_t>(strlen(sec_buf) * 6);
  Yboard.display.setCursor(sec_x, 54);
  Yboard.display.print(sec_buf);

  Yboard.display.display();
}

void setup() {
  Serial.begin(115200);
  Yboard.setup();

  Yboard.set_led_brightness(LED_RING_BRIGHTNESS);
  Yboard.set_status_led_color(0, 0, 255);  // Blue = waiting for time sync
  Yboard.reset_knob();

  // Register HID keyboard descriptor before enumerating USB
  Keyboard.begin();
  USB.begin();

  // Kick off non-blocking Wi-Fi + NTP sync on Core 0
  xTaskCreatePinnedToCore(wifi_ntp_sync_task, "wifi_ntp", 4096, nullptr, 1, nullptr, 0);

  Serial.println("Y-Key ready — Wi-Fi NTP syncing in background (PIN: Konami Code)");
}

void loop() {
  unsigned long now_ms = millis();
  poll_serial_time_sync();

  // Handle NTP sync completion safely on Core 1 (for LED/OLED updates)
  if (ntp_just_synced) {
    ntp_just_synced = false;
    Yboard.set_status_led_color(0, 255, 0);  // Green = RTC synced via NTP
    oled_dirty = true;
    Serial.printf("NTP_OK %lld (Wi-Fi disabled)\n", static_cast<long long>(time(nullptr)));
  }

  // Refresh OLED if Wi-Fi task finishes (e.g., timed out without syncing)
  static bool last_wifi_active = false;
  if (wifi_sync_active != last_wifi_active) {
    last_wifi_active = wifi_sync_active;
    oled_dirty = true;
  }

  // Handle LOCKOUT timer expiry + periodic OLED countdown refresh
  if (app_state == AppState::LOCKOUT) {
    static unsigned long last_lockout_sec = 0;
    unsigned long elapsed = now_ms - lockout_start_ms;
    if (elapsed >= LOCKOUT_DURATION_MS) {
      failed_attempts = 0;
      lock_device(now_ms, false);
      Yboard.play_notes_background("T220 V3 O5 C16 G16");
    } else {
      unsigned long rem_s = ((LOCKOUT_DURATION_MS - elapsed) + 999UL) / 1000UL;
      if (rem_s != last_lockout_sec) {
        last_lockout_sec = rem_s;
        oled_dirty = true;
      }
    }
  }

  // Poll D-pad
  uint8_t dpad_btn = poll_dpad_press(now_ms);
  if (app_state == AppState::LOCKED) {
    handle_locked_input(dpad_btn, now_ms);
  } else if (app_state == AppState::UNLOCKED && dpad_btn == YBoardV4::button_center) {
    lock_device(now_ms, true);
  }

  // Poll rotary encoder
  update_account_from_knob(now_ms);

  // Poll switches
  bool hid_enabled = Yboard.get_switch(1);
  bool auto_enter = Yboard.get_switch(2);
  static bool last_hid_enabled = false;
  static bool last_auto_enter = false;
  if (hid_enabled != last_hid_enabled || auto_enter != last_auto_enter) {
    last_hid_enabled = hid_enabled;
    last_auto_enter = auto_enter;
    if (app_state == AppState::UNLOCKED) {
      last_activity_ms = now_ms;
      oled_dirty = true;
    }
  }

  // Inactivity auto-lock when unlocked
  if (app_state == AppState::UNLOCKED && (now_ms - last_activity_ms >= AUTO_LOCK_MS)) {
    lock_device(now_ms, true);
  }

  // Track "TYPED!" toast expiry
  static bool was_showing_toast = false;
  bool showing_toast = (last_typed_ms != 0 && (now_ms - last_typed_ms) < TYPE_TOAST_MS);
  if (showing_toast != was_showing_toast) {
    was_showing_toast = showing_toast;
    oled_dirty = true;
  }

  // Compute current TOTP when unlocked & synced
  time_t now_sec = time(nullptr);
  static time_t last_sec = 0;
  static char current_code[7] = "000000";

  if (app_state == AppState::UNLOCKED && time_synced && (now_sec != last_sec || oled_dirty)) {
    bool sec_changed = (now_sec != last_sec);
    last_sec = now_sec;
    totp_generate_from_base32(ACCOUNTS[current_account].base32_secret,
                              static_cast<uint64_t>(now_sec), current_code,
                              TOTP_PERIOD_SEC);
    if (sec_changed) {
      oled_dirty = true;
    }
  }

  // Rising-edge detection on knob button (only active when UNLOCKED)
  static bool last_knob_btn = false;
  static unsigned long last_press_ms = 0;
  bool knob_btn = Yboard.get_knob_button();

  if (knob_btn && !last_knob_btn && (now_ms - last_press_ms >= DEBOUNCE_MS)) {
    last_press_ms = now_ms;
    if (app_state == AppState::UNLOCKED) {
      last_activity_ms = now_ms;
      if (!time_synced) {
        Serial.println("HID blocked: time not synced yet");
        Yboard.play_notes_background("T220 V3 O4 C16");
      } else if (!hid_enabled) {
        Serial.println("HID blocked: Switch 1 is OFF");
        Yboard.play_notes_background("T220 V3 O4 C16");
      } else {
        totp_generate_from_base32(ACCOUNTS[current_account].base32_secret,
                                  static_cast<uint64_t>(time(nullptr)), current_code,
                                  TOTP_PERIOD_SEC);
        Keyboard.print(current_code);
        if (auto_enter) {
          Keyboard.write(KEY_RETURN);
          Serial.printf("[%s] HID typed: %s + RETURN\n",
                        ACCOUNTS[current_account].name, current_code);
        } else {
          Serial.printf("[%s] HID typed: %s\n",
                        ACCOUNTS[current_account].name, current_code);
        }
        last_typed_ms = now_ms;
        trigger_led_flash(CRGB(0, 200, 255), now_ms, TYPE_FLASH_MS);
        Yboard.play_notes_background("T260 V3 O6 E16 G16");
        oled_dirty = true;
      }
    }
  }
  last_knob_btn = knob_btn;

  if (oled_dirty) {
    render_oled(now_ms, now_sec, current_code, hid_enabled, auto_enter);
    oled_dirty = false;
  }

  update_led_ring(now_ms);
}
