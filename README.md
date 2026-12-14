# nano-t-logger

**Arduino temperature logger with Bluetooth download**

The **Arduino Nano RP2040 Connect** reads one to ten DS18B20 probes on one wire and
stores a reading every 5 minutes (adjustable) in its flash. A Raspberry Pi fetches the
data every night over Bluetooth LE; a web app shows and saves it on phone or PC.

![DS18B20 probes wired to a Nano RP2040 Connect](docs/sensors.svg)

> **Status:** early version. The sketch is syntax-checked; the download script and the
> web app were tested against a simulated board. Nothing has run on real hardware
> yet. Reports and fixes are welcome.

## Features

- 1–10 DS18B20 probes on pin D2 (set `NUM_PROBES`); each keeps its column (T1…Tn) across restarts
- 104–208 days of readings with 5 probes at 5 min in onboard flash (LittleFS), oldest dropped first
- Plain text commands over Bluetooth LE (Nordic UART Service) or USB:
  `NOW`, `STATUS`, `GET`, `INT`, `TIME`, …
- Unattended Raspberry Pi download: overlapping 3-day windows, retries, and one clean
  TSV export without duplicates
- Web app (one HTML file, no libraries): live values, TSV download and a chart in
  Chrome on Android or Windows – host it free on GitHub Pages

<p align="center"><img src="docs/webapp.png" width="300" alt="Web app on a phone (simulated data)"><br><sub>Web app on a phone (simulated data)</sub></p>

## Hardware

| Part | Qty |
| --- | --- |
| Arduino Nano RP2040 Connect | 1 |
| DS18B20 waterproof probe (red VCC, yellow DATA, black GND) | 1–10 |
| Resistor 4.7 kΩ (2.2 kΩ for long cable runs) | 1 |
| Raspberry Pi with Bluetooth (3, 4, 5, Zero 2 W) | optional |

## Quick start

1. **Wire:** red → 3.3V, black → GND, yellow → D2, 4.7 kΩ between D2 and 3.3V.
2. **Arduino IDE:** install the board package *Arduino Mbed OS Nano Boards* and the
   libraries ArduinoBLE, OneWire, DallasTemperature and LittleFS_Mbed_RP2040.
3. **Upload** `firmware/firmware.ino`. The Serial Monitor (115200 baud) should show
   `Storage: flash (LittleFS)`.
4. **Raspberry Pi:** install ble-serial, set the board's address in
   `nano-t-logger.sh` and add it to cron. Measurements end up in
   `data/nano-t-logger.tsv`.
5. **Phone:** enable GitHub Pages and open
   `https://fgreil.github.io/nano-t-logger/nano-t-logger.html` in Chrome.

All details are in **[GUIDE.md](GUIDE.md)**: wiring, commands, the Pi setup, the file
formats and troubleshooting.

## Repository layout

```
├── README.md
├── GUIDE.md                  full guide
├── LICENSE                   GPL-3.0
├── .gitignore                keeps data/ out of Git
├── docs/                     wiring illustration, web app screenshot
├── firmware/firmware.ino     sketch for the Nano (Arduino IDE)
├── nano-t-logger.sh          nightly download on the Raspberry Pi
├── nano-t-logger.html        web app for phone and PC (Web Bluetooth)
├── f418-nano-t-logger.html   project page for f418.eu/nano-t-logger, with copies of the
│                             sketch, Pi script and app to download (GUIDE.md, section 10)
├── .github/workflows/        compiles the firmware on every push
└── data/                     created by the script, not in Git
```

## Dependencies

| Component | Author | Licence |
| --- | --- | --- |
| [ArduinoBLE](https://github.com/arduino-libraries/ArduinoBLE) | Arduino | LGPL-2.1 |
| [OneWire](https://github.com/PaulStoffregen/OneWire) | Paul Stoffregen | MIT-style |
| [DallasTemperature](https://github.com/milesburton/Arduino-Temperature-Control-Library) | Miles Burton | MIT |
| [LittleFS_Mbed_RP2040](https://github.com/khoih-prog/LittleFS_Mbed_RP2040) | Khoi Hoang | GPL-3.0 (archived) |
| [ble-serial](https://github.com/Jakeler/ble-serial) | Jakeler | MIT |

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). The firmware links the GPL-3.0 library
LittleFS_Mbed_RP2040, so the project uses the same licence.

## Credits

Firmware, download script, web app, guide and wiring illustration were written with
**Claude Opus 5.5** (model ID `claude-opus-5-5`) by [Anthropic](https://www.anthropic.com),
in a conversation in the Claude app in December 2026. Project idea, hardware choices
and review: f418.eu.

## Contact

f418.eu · [info@f418.eu](mailto:info@f418.eu)