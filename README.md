# Y-Key — Hardware TOTP Authenticator & USB-HID Auto-Typer

![Y-Key on Y-Board v4](ykey_cutout.png)

A pocket hardware 2FA authenticator ("DIY YubiKey") built on the **BYU Y-Board v4** (ESP32-S3, PlatformIO + Arduino framework) for **ECEn 192 (Fall 2026)**.

## Features

- **Konami Code Lock Screen:** Unlock with `↑ ↑ ↓ ↓ ← → ← →` on the D-pad (center button clears mid-entry). Includes a 3-attempt 15-second alarm lockout, 60-second inactivity auto-lock, and center-button quick-lock.
- **Zero-Dependency RFC 6238 TOTP:** Implements Base32 decoding, 8-byte big-endian time-step packing, HMAC-SHA1 via ESP-IDF's built-in `mbedtls/md.h`, and dynamic truncation—verified against Google Authenticator.
- **Native USB-HID Auto-Typer:** Runs ESP32-S3 in TinyUSB OTG composite mode (`ARDUINO_USB_MODE=0`, `ARDUINO_USB_CDC_ON_BOOT=1`) so `USBHIDKeyboard` and `Serial` operate over the same USB-C cable.
- **Hardware Safety Switches:**
  - **Switch 1:** Physical HID Enable gate (`OFF` = display-only, `ON` = USB typing allowed).
  - **Switch 2:** Auto-Enter toggle (appends `RETURN` after typing the 6-digit code).
- **Non-Blocking Wi-Fi NTP + Offline Serial Time Sync:**
  - On boot, a background FreeRTOS task on **Core 0** connects via `WiFiMulti`, syncs UTC time over NTP, turns the status LED from Blue → Green, and **shuts Wi-Fi completely off**.
  - Offline fallback: run `.\scripts\sync_time.ps1` to push UTC Unix epoch time (`T<epoch>\n`) over USB Serial.
- **OLED UI & 35-LED Countdown Ring:** Rotary encoder cycles through accounts; the 128×64 SSD1306 OLED displays the account, live 6-digit code, and HID state; the 35-LED perimeter ring smoothly counts down the 30-second window (Green → Yellow → Pulsing Red in the last 5s).

## Quick Setup

1. Copy `src/secrets.h.example` to `src/secrets.h` and fill in your 2.4 GHz Wi-Fi network(s) (gitignored).
2. Customize your Base32 demo/account secrets in `src/accounts.h`.
3. Build and upload with PlatformIO:
   ```powershell
   pio run --target upload
   ```
   *(If the board is running TinyUSB OTG and `esptool` can't auto-reset, hold **BOOT**, tap **RESET**, release **BOOT**, and upload.)*
4. Optional offline time sync (if not near a configured Wi-Fi network):
   ```powershell
   .\scripts\sync_time.ps1
   ```

## Project Structure

- `platformio.ini` — ESP32-S3 TinyUSB OTG composite USB configuration
- `src/totp.h`, `src/totp.cpp` — Base32 decoder & RFC 6238 TOTP (`mbedtls/md.h`)
- `src/accounts.h` — Account names & Base32 secrets
- `src/secrets.h.example` — Wi-Fi credential template (copy to gitignored `src/secrets.h`)
- `src/main.cpp` — State machine, OLED UI, 35-LED ring, USB-HID, audio feedback, and Core 0 Wi-Fi NTP task
- `scripts/sync_time.ps1` — Offline Windows PowerShell USB Serial time-sync helper
