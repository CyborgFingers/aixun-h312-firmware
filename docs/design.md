# H312 gun: our own wireless-chip firmware, Wi-Fi back, NZ time, our own updates

Status: DRAFT for approval, 2026-11-26.

## Goal

- Wi-Fi back on the gun, set up from the gun's own Settings menu.
- The top-centre clock shows NZ time, daylight saving included, from internet time.
- Our own update service: the gun checks a public CyborgFingers GitHub repo and installs signed updates, for both the
  gun firmware and the wireless-chip firmware.
- No AiXun traffic at all.
- Keep what works today: BentoStation's Bluetooth link (BS08 pairing, status, commands) and the gun's Bluetooth page.

## Decisions (agreed 2026-11-26)

- Replace AiXun's wireless-chip program with our own. AiXun's program never runs, so it cannot call home.
- Publish in a public CyborgFingers repo. The gun image is built from AiXun's 1.16, so the repo redistributes it
  (accepted).
- Updates cover both the gun and the wireless chip, each signed with our key.

## Hardware and starting point

- Wireless chip: ESP32-C3, revision 0.4, 4 MB built-in flash. Secure boot and flash encryption are off.
  - Full backup: `research/esp32c3_flash_backup.bin`.
  - Partitions: nvs, otadata, phy_init, ota_0 (AiXun 1.21), ota_1 (empty, 0x12c000), mcu_fw (0x12c000), two logs.
- Link to the gun: USART2, 115200 baud. Frames are `[type][00/AA/BB][len LE16][0 0 0][payload][crc8]`. The full map is
  in `h312/h312-notes.md` and `h312/h312-menu-notes.md`.
- Programming over USB: gun bridge (bt23) + GPIO9 strap, then esptool from the Mac (`tools/esp_bridge.py`).

## Pieces, in build order

Each phase is its own build → review → flash → test, and is useful on its own.

### Phase 1: our chip firmware, matching what AiXun's does now

ESP-IDF 5.x app in ota_1. Rollback means pointing otadata back to ota_0 over the bridge.

It handles:

**Gun link**
- Answers the gun's queries:
  - 'P' version
  - 'S'/'T' Wi-Fi state, SSID
  - 'U' signal
  - 'Y'
- Sends the type 0x20 status frame: time, Wi-Fi state, signal, BLE link.
- Takes the gun's radio commands (type 4: Wi-Fi on/off, AP on/off).
- Ignores the gun's JSON/log uploads. Those were AiXun cloud traffic.

**Bluetooth**
- Same service as AiXun's: 0x00EE with EE01 (state records) and EE02 (records to the gun). Advertises as `H312_…`.
- Passes EE02 records to the gun as type 4 frames.
- Fills EE01 from the gun's record 0x39 and the pairing replies.
- BentoStation and `tools/bs08_test.py` must work unchanged. That is the acceptance test.

**Wi-Fi**
- Saved networks in our own NVS namespace. AiXun's saved credentials are not carried over.
- Setup: the gun's "AP" switch (already in its Wi-Fi page) starts a setup hotspot `H312-setup` with a password.
  - The hotspot shows a small web page: scan, pick a network, enter the password. No internet needed.
  - Bluetooth setup from BentoStation or the Mac is a later option.

**Time**
- SNTP from pool.ntp.org, time zone `NZST-12NZDT,M9.5.0,M4.1.0/3` (Pacific/Auckland).
- Sends NZ local time as the frame's epoch. The gun turns it into hours, minutes and seconds with no zone of its own,
  so its top-centre clock shows NZ time while Wi-Fi is connected.
  - The stock gun already shows the real clock only when the Wi-Fi state is 3 (connected).

**Network allow-list**
- The only destinations are pool.ntp.org, api.github.com and github.com / objects.githubusercontent.com (phase 3).
- No AiXun hosts are in the code.

### Phase 2: gun firmware (bt24)

- Put the "WiFi Settings" row back. Bluetooth keeps its own row, in the slot the Language row left.
- Stop forcing Wi-Fi off at boot (undo that part of the Bluetooth build).
- Clock with no internet:
  - Option: show `--:--` instead of the stock fallback counter until the chip has NZ time.
  - Default: leave it stock.
- "Check Update" row: asks our chip to check now, and shows the answer:
  - up to date, or
  - "vX.Y.Z available — press to install".

### Phase 3: our update service

**Repo and releases**
- Repo: `CyborgFingers/<name TBD>` (public). Each release carries:
  - `manifest.txt`: version, size and sha256 for the chip image and for the gun image
  - `manifest.sig`
  - `esp.bin`
  - `gun.bin`

**Signing**
- Same scheme as BentoStation's `updater.cpp`: ECDSA P-256 over SHA-256 of the manifest, public key built into the chip
  firmware.
- A new key pair just for the gun. The private key stays on the Mac, never in the repo.

**Chip update**
- esp_https_ota into the other slot.
- The new image must confirm itself after boot, otherwise the bootloader rolls back.

**Gun update**
- The chip downloads `gun.bin` into the mcu_fw partition and checks it against the signed manifest.
- It then takes the gun through its own update mode: "start update", then the bootloader receives 2048-byte blocks.
- Needs: the gun's wireless "start update" refusal (edit C) relaxed so it is accepted from our chip.
  - Our chip only starts an update after the signature passed.
- **Unknown, spike first:** the gun bootloader's UART protocol.
  - We have no dump of the bootloader. The USB path is known (JC_boot, 219 × 2048 blocks), and the UART path is
    probably the same.
  - Plan: drive one update through the bridge by hand before automating it.
  - If it fails, the gun falls back to its bootloader over USB, where the updater exe already works.

**When it checks**
- At boot and every 24 h, only when Wi-Fi is connected.
- It never installs on its own. The gun shows "update available" and you press to install.

## Testing

- **Chip firmware:**
  - host unit tests for the frame codec, record codec and manifest parsing
  - on-device: bs08_test.py (pair, status, cmd), Wi-Fi setup page, clock on the gun, rollback to ota_0
- **Gun patch:** emulator tests like the existing `test/emu_*.py`, then an independent review before flashing.
- **Updates:**
  - a test release in the repo
  - a tampered manifest and a tampered image must both be refused
  - an interrupted download must leave the old firmware running

## Risks

- **Matching AiXun's chip behaviour exactly.**
  - Unknowns: record 0x52 '3', record 0x5D, type 3 frames.
  - Mitigation: sniff the stock module in bridge mode, and keep AiXun's program in ota_0 for rollback.
- **Gun bootloader over UART is unknown.** Phase 3's gun update is gated on the spike.
- **Toolchain:** ESP-IDF 5.x install on the Mac, about 2 GB download.
- **Public repo:** redistributes AiXun-derived gun firmware (accepted).
