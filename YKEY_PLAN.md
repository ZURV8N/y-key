# Y-Key — Hardware TOTP Authenticator & USB-HID Auto-Typer

**Course:** ECEn 192 (Section 002) Final Project — Fall 2026  
**Hardware:** Y-Board v4 (ESP32-S3, PlatformIO + Arduino framework)  
**Presentation:** ~40-second live demo + 1 slide (description, photo, challenges overcome, future improvements)

---

## Concept
A pocket hardware 2FA authenticator ("DIY YubiKey") built on the Y-Board v4:
- Unlock the board with a directional D-pad PIN (with lockout after 3 failed attempts).
- Scroll through stored accounts using the rotary encoder.
- View the live 6-digit RFC 6238 TOTP code on the OLED with the 35-LED ring acting as a 30-second countdown timer.
- Press the knob button to auto-type the 6-digit code directly into a computer over USB-C (`USBHIDKeyboard`), gated by a physical hardware safety switch.

---

## Hardware & UX Mapping (`y-board-v4`)

| Control / Peripheral | `Yboard` API | Role in Y-Key |
| :--- | :--- | :--- |
| **D-Pad (5 buttons)** | `get_button(1..5)` (`button_left`, `button_right`, `button_up`, `button_down`, `button_center`) | Directional PIN entry when locked |
| **Rotary Encoder** | `get_knob()`, `reset_knob()` | Cycle through stored TOTP accounts |
| **Knob Button** | `get_knob_button()` | Type current 6-digit TOTP code via USB-HID |
| **Switch 1** | `get_switch(1)` | Hardware **HID Enable** safety switch (OFF = display-only, ON = USB typing allowed) |
| **Switch 2** | `get_switch(2)` | Optional **Auto-Enter** toggle (append `RETURN` after typing code) |
| **OLED (128×64)** | `Yboard.display` (SSD1306) | Lock screen / PIN dots, or Account Name + big 6-digit code + seconds left |
| **35-LED Ring** | `set_led_color(1..35, r, g, b)` | 30-second countdown bar (green → yellow → pulsing red in last 5s); red flash on lockout |
| **Status LED** | `set_status_led_color(r, g, b)` | Blue = waiting for time sync, Green = RTC synced |
| **Speaker** | `play_notes(...)` | Subtle audio cues (unlock chime, error buzz, HID type click) |

---

## Key Technical Notes & Gotchas

1. **ESP32-S3 Native USB-HID (`platformio.ini`):**
   - The starter `platformio.ini` sets `-DARDUINO_USB_MODE=1` (Hardware CDC/JTAG), which **does not support USB-HID**.
   - Switch to `-DARDUINO_USB_MODE=0` (TinyUSB OTG) while keeping `-DARDUINO_USB_CDC_ON_BOOT=1` so both `USBHIDKeyboard` and `Serial` work over the same USB-C cable.
   - **Recovery tip:** If firmware ever hangs before `USB.begin()` and PlatformIO can't auto-reset, hold **BOOT**, tap **RESET**, release **BOOT**, and re-upload.
2. **Time Sync (Demo-Safe):**
   - ESP32-S3 has no battery-backed RTC.
   - **Primary path:** Sync Unix epoch time over USB Serial (`T<unix_timestamp>\n` → `settimeofday()`), using a tiny helper script on the laptop. Works 100% offline in the classroom without campus Wi-Fi.
   - **Optional bonus:** Add Wi-Fi NTP (`configTime(0, 0, "pool.ntp.org")`) as a secondary sync method.
3. **Zero-Dependency RFC 6238 TOTP (`mbedtls/md.h`):**
   - ESP32-S3 Arduino already includes `mbedtls/md.h`.
   - Steps: `step = unix_time / 30` → 8-byte big-endian → `HMAC-SHA1(secret, step)` → dynamic truncation (`offset = hash[19] & 0x0F`, 31-bit big-endian integer `% 1000000`).
4. **Non-Blocking Loop:**
   - Avoid `delay()` in `loop()`; use `millis()` timers and button edge detection so the OLED, knob, and LED countdown stay responsive.

---

## Build Milestones

- [x] **Milestone 1 — USB-HID Smoke Test:** Update `platformio.ini` (`ARDUINO_USB_MODE=0`), verify `USB.begin()` + `USBHIDKeyboard` types a test string into Notepad when the knob button is pressed (gated by Switch 1), while `Serial` still works.
- [x] **Milestone 2 — Time Sync + Real TOTP:** Implement Serial time sync (`settimeofday`) and RFC 6238 TOTP via `mbedtls/md.h`. Verify the generated 6-digit code matches an authenticator app (e.g., Vaultwarden / Google Authenticator) for a test secret.
- [x] **Milestone 3 — OLED UI, Account Switcher & LED Countdown:** Display account name + large 6-digit code (`123 456`), cycle accounts with the rotary encoder, and animate the 30-second countdown on the 35-LED ring.
- [x] **Milestone 4 — Lock Screen, Lockout & Polish:** Add `LOCKED` / `UNLOCKED` / `LOCKOUT` state machine with D-pad PIN entry, 3-attempt lockout, inactivity auto-lock, and `play_notes()` audio feedback.

---

## Implementation Preference
Guided, first-principles walkthrough—let the user implement the code step-by-step with clear low-level explanations rather than dumping a complete solution all at once.
