# AiXun H312 — custom wireless-chip firmware

Open replacement firmware for the ESP32-C3 wireless module inside the AiXun H312 / H310D
hot-air rework station, plus the tools to install it. It replaces AiXun's stock module app
with our own, so the station:

- connects to Wi-Fi and gets the time over NTP (configurable), applying the local timezone
  with automatic daylight saving, shown on the station's clock;
- keeps the Bluetooth accessory link working (status + control, as used by companion devices);
- never contacts AiXun's cloud servers;
- takes signed firmware updates over USB or Wi-Fi.

## Layout

- `firmware/` — the ESP-IDF v4.4 app (RISC-V, ESP32-C3). Build with `idf.py build`.
  `update_public.pem` is the public half of the update-signing key; the private key is **not**
  in this repo.
- `tools/` — host-side Python helpers for talking to the module through the station's USB port
  (bridge, flashing, signed updates, queries). Hostnames, IPs, serial ports and SSID are
  placeholders (`MAC_IP`, `SERIAL_PORT`, `YOUR_SSID`, …) — set them for your own setup.
- `restore/esp32c3_stock_restore.bin` — a full-chip image to put the station back to stock
  AiXun firmware, flashed at offset 0 with esptool. **The NVS region is wiped**, so it carries
  no Wi-Fi credentials; the station recreates it on first boot.
- `docs/` — design notes.

## Installing

The module's ROM download mode is entered by holding its **GPIO9 low during reset**. With that,
`esptool write_flash` writes the firmware directly over the station's USB port — no certificate,
no cloud. See `tools/` and `docs/design.md`.

## Recovery

If custom firmware misbehaves, re-enter download mode (GPIO9 low) and flash
`restore/esp32c3_stock_restore.bin` with esptool to return to stock.

## Note

This firmware is derived from, and interoperates with, AiXun's H312 product. It is published for
owners of that hardware to modify their own devices. No warranty; you flash at your own risk.
