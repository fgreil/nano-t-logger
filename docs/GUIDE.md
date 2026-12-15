# nano-t-logger guide – Nano RP2040 Connect, 1–10 probes, BLE download

The Nano RP2040 Connect reads 1 to 10 DS18B20 probes on one wire, stores a
timestamped record every 5 minutes (adjustable) in its onboard flash, and sends the log
as CSV over Bluetooth Low Energy when asked. It uses the standard Nordic UART
Service (NUS), so any BLE serial tool can talk to it.

1. [Parts](#1-parts)
2. [Wiring](#2-wiring)
3. [Firmware setup](#3-firmware-setup)
4. [How the firmware works](#4-how-the-firmware-works)
5. [Commands](#5-commands)
6. [Downloading from a Raspberry Pi or Linux PC](#6-downloading-from-a-raspberry-pi-or-linux-pc)
7. [Web app for phone and PC](#7-web-app-for-phone-and-pc)
8. [File formats](#8-file-formats)
9. [Troubleshooting and limits](#9-troubleshooting-and-limits)
10. [Updating the project page](#10-updating-the-project-page)

---

## 1. Parts

| Part | Qty | Notes |
| --- | --- | --- |
| Arduino Nano RP2040 Connect | 1 | 16 MB flash, u-blox NINA-W102 for BLE |
| DS18B20 waterproof probe | 1–10 | Used here: 5-pack, 6 × 50 mm stainless tube, 5 m cable, 3.0–5.5 V, −55 to +125 °C |
| Resistor 4.7 kΩ and 2.2 kΩ | 1 each | Pull-up for the 1-Wire bus; start with 4.7 kΩ, keep 2.2 kΩ ready (see Wiring) |
| Screw terminal board or breadboard | 1 | Screw terminals are more reliable for probes |
| Micro-USB cable | 1 | Programming and power |
| Power supply | 1 | USB adapter / power bank, or 5–21 V on VIN |
| Raspberry Pi 3/4/5/Zero 2 W | 0–1 | For automatic downloads; Bluetooth built in |

## 2. Wiring

![Wiring of the probes to the Nano](sensors.svg)

All sensors are wired in parallel to the same three lines; the board tells them
apart by their factory-programmed 64-bit address. One resistor is enough for all.

| DS18B20 wire | Typical colour | Nano pin |
| --- | --- | --- |
| VCC | Red | 3.3V |
| GND | Black | GND |
| DQ (data) | Yellow | D2 |
| 4.7 kΩ resistor | – | between D2 and 3.3V |

- Use **3.3V**, not 5V: the RP2040 pins are not 5 V tolerant.
- No parasite power (VDD tied to GND) – the sketch expects powered sensors.
- Colours as printed on the probes' spec sheet: red = VCC, yellow = DATA, black = GND.
- **How many probes:** set `NUM_PROBES` in the sketch to the number you solder on,
  1 to 10. The 1-Wire bus is limited by the total cable length rather than the number
  of probes: with a simple pull-up resistor about 200 m in total, and all cables
  meeting at the board (a star) is the least robust layout.
- **5 m cables:** five probes joined at the board make a star of 5 × 5 m = 25 m of
  cable, ten make 50 m. That usually works with 4.7 kΩ. If a column drops out or
  `STATUS` shows fewer probes than `NUM_PROBES`, swap in the 2.2 kΩ resistor. Don't go
  below ~1.5 kΩ.
- Shorten cables you don't need long rather than coiling them up; join them at a
  screw terminal right next to the board.
- The spec sheet doesn't name the chip. Most such probes are DS18B20; their
  addresses in `STATUS` then start with `28:`.
- Other data pin: change `ONE_WIRE_PIN` in the sketch.

## 3. Firmware setup

1. Arduino IDE 2.x → **Boards Manager** → install **Arduino Mbed OS Nano Boards**,
   select **Arduino Nano RP2040 Connect**. (Not the community "Raspberry Pi Pico/RP2040"
   core.)
2. **Library Manager** → install ArduinoBLE (Arduino), OneWire (Paul Stoffregen),
   DallasTemperature (Miles Burton), LittleFS_Mbed_RP2040 (Khoi Hoang).
3. Open `nano-t-logger.ino` and upload. The IDE needs the sketch in a folder of the
   same name: a `git clone` gives exactly that; from a GitHub ZIP (`nano-t-logger-main`)
   the IDE offers to move it into a `nano-t-logger` folder – accept.
4. Serial Monitor, 115200 baud: you should see the sensor count,
   `BLE advertising as nano-t-logger` and `Storage: flash (LittleFS)`.

Settings at the top of the sketch:

| Constant | Default | Meaning |
| --- | --- | --- |
| `NUM_PROBES` | 5 | Number of probes soldered on, 1–10 |
| `BLE_NAME` | nano-t-logger | Bluetooth name |
| `ONE_WIRE_PIN` | 2 | Data pin |
| `DEFAULT_INTERVAL_S` | 300 | Logging interval in s; also changeable at runtime with `INT`, saved in flash |
| `RP2040_FS_SIZE_KB` | 1024 | Flash for the log; keep ≤ 1024 |
| `USE_FLASH_STORAGE` | 1 | 0 = RAM only |

Changing `NUM_PROBES` or `RP2040_FS_SIZE_KB` later starts a new, empty log – download first.

## 4. How the firmware works

The main loop never blocks for long, so Bluetooth stays responsive while logging.

1. **Boot:** mount LittleFS (or fall back to RAM), load settings, scan the 1-Wire
   bus, start BLE advertising.
2. **Sensor columns:** on first boot the sensors are sorted by address and assigned
   to T1…Tn (n = `NUM_PROBES`); the assignment is saved. A sensor keeps its column; if one is unplugged
   its column stays empty instead of shifting the others. `SCAN` adds new sensors to
   free columns, `REMAP` starts over.
3. **Sampling:** start a conversion on all sensors, return to the loop, read 800 ms
   later (12-bit, 0.0625 °C steps).
4. **Storing:** each record holds a 4-byte timestamp and 2 bytes per probe (1/100 °C),
   appended to `log_cur.bin`. When that file reaches 40 % of the flash partition it
   becomes `log_old.bin` and the previous old file is deleted, so the newest 40–80 % of
   the partition is always kept. LittleFS is power-fail safe.
5. **Commands:** text from BLE or USB is collected until a line ending (or a 300 ms
   pause on BLE) and executed; the answer goes back the same way.

**Interval.** The default is 5 minutes. Change it in the sketch (`DEFAULT_INTERVAL_S`)
or at any time with `INT`, e.g. `INT 600` for 10 minutes; the board remembers it, and a
remembered value wins over `DEFAULT_INTERVAL_S` after a new upload (send `INT` again). A
conversion takes 0.75 s, so the probes idle almost all the time and do not self-heat.
LittleFS spreads the flash wear over the whole 1 MB, which lasts many decades even at
1 minute. How long the flash holds data depends on the interval and the number of
probes (see Limits). Air, water and soil rarely change meaningfully within 5 minutes;
use `INT 30` only for fast processes.

**Timestamps.** There is no battery-backed clock. Until `TIME` is sent, records are
stamped with seconds since power-up (`+3600s`). The download script sets the clock
on every run. After a power cut the clock must be set again.

**Bluetooth.** Nordic UART Service `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`,
RX (write) `…0002…`, TX (notify) `…0003…`. Data goes out in 20-byte notifications;
three days at 5 min (864 records, ~38 KB) take about 25 seconds. Logging pauses during a
download and catches up right after. Only one device can be connected at a time.

## 5. Commands

Send text lines over BLE or the USB Serial Monitor (line ending "Newline").

| Command | Example | Effect |
| --- | --- | --- |
| `HELP` | `HELP` | List commands |
| `NOW` | `NOW` | Read all sensors now (not stored) |
| `STATUS` | `STATUS` | Storage, record count, interval, clock, probes found / `NUM_PROBES`, addresses |
| `GET` | `GET` | Download the whole log as CSV |
| `GET n` | `GET 60` | Download the newest n records |
| `INT` | `INT 300` | Show/set interval in s (2–86,400), saved |
| `TIME` | `TIME 2026-12-13 14:30:00` | Show/set clock; unix seconds also accepted |
| `SCAN` | `SCAN` | Add newly connected sensors |
| `REMAP` | `REMAP` | Re-assign all columns sorted by address |
| `CLEAR YES` | `CLEAR YES` | Erase the log |

**Labelling sensors:** send `NOW`, warm one probe in your hand for 30 s, send `NOW`
again and see which column rises. Write it down (or label the cable); `STATUS` shows the
address per column.

## 6. Downloading from a Raspberry Pi or Linux PC

`nano-t-logger.sh` is a standalone bash script for a headless Pi: one file, started by
cron, no user interaction. Each run:

1. connects to the Nano via [ble-serial](https://github.com/Jakeler/ble-serial) (MIT),
   which turns the board's Bluetooth link into a virtual serial port `/tmp/ttyBLE`;
2. sets the board clock to the Pi's time;
3. asks for the logging interval, downloads the **last 3 days** (864 records at 5 min)
   and checks the count;
4. saves them as `data/raw/YYYY-MM-DD_HHMM_nano-t-logger.csv`;
5. rebuilds the export `data/nano-t-logger.tsv` from all raw files (section 8);
6. writes one line per attempt to `data/download.log`.

**Overlap is intended.** Every download covers 3 days, so up to two failed nights in
a row lose nothing: the next good run fills the gap. The raw files overlap; the export
has every reading exactly once. If a connection fails, the script resets the Bluetooth
adapter and retries twice, 2 minutes apart. A lock file prevents two runs at once.

### Setup (once)

```sh
sudo apt update && sudo apt install -y python3-venv bluez
sudo rfkill unblock bluetooth
python3 -m venv ~/bleenv
~/bleenv/bin/pip install ble-serial
~/bleenv/bin/ble-scan                 # note the address shown for "nano-t-logger"
git clone https://github.com/fgreil/nano-t-logger ~/nano-t-logger && chmod +x ~/nano-t-logger/nano-t-logger.sh
```

Put the address into the script (`ADDR=` near the top), then test:

```sh
~/nano-t-logger/nano-t-logger.sh
tail ~/nano-t-logger/data/download.log
```

### Settings in the script

| Setting | Default | Meaning |
| --- | --- | --- |
| `ADDR` | – | BLE address of the Nano (or pass it as first argument) |
| `DAYS` | 3 | Days per download; the record count follows the board's interval |
| `TRIES` / `RETRY_WAIT` | 3 / 120 s | Attempts per run and pause between them |

Nothing is ever deleted: raw downloads take about 100 KB per day.

### Run it every night

`crontab -e`, then add:

```
15 2 * * * $HOME/nano-t-logger/nano-t-logger.sh >/dev/null 2>&1
```

The script logs to `data/download.log` itself. A run takes about a minute; logging on
the Nano pauses during the transfer and catches up right after. Keep the Pi within
~10 m of the Nano and close any phone app connected to it – only one connection at a
time.

**Windows:** use the web app (section 7).

## 7. Web app for phone and PC

`nano-t-logger.html` is a single page that talks to the Nano directly from the browser,
using the browser's built-in Web Bluetooth. It has no external libraries and needs no
installation. Use it for on-demand reading; the Pi does the nightly collection.

- **Connect** – pick *nano-t-logger*; the page sets the board clock and reads the status
- **Now** – current value of every probe, optionally refreshed every 10 s
- **Download** – last day, 3 days, 7 days or everything; saves two files, the export
  `…_nano-t-logger.tsv` (same format as the Pi's) and the raw `…_nano-t-logger.csv`,
  and draws a chart
- **Console** – send any command from section 5

**Browsers:** Chrome or Edge on Android, Windows and macOS. Not Firefox, not Safari
or any browser on iPhone. Web Bluetooth only works on pages served over `https://`
or from `localhost`.

### Hosting on GitHub Pages (free)

1. Push the repository to GitHub.
2. **Settings → Pages → Build and deployment:** Source *Deploy from a branch*,
   branch `main`, folder `/ (root)`, **Save**.
3. After a minute the app is at `https://fgreil.github.io/nano-t-logger/nano-t-logger.html`.
4. On Android, open it in Chrome and allow *Nearby devices* when asked.
   Chrome menu → **Add to Home screen** gives it an app icon.

### Running it locally on a PC

```sh
cd nano-t-logger
python3 -m http.server 8000      # or any other static web server
```

Then open `http://localhost:8000/nano-t-logger.html` in Chrome or Edge.

**Only one connection at a time:** disconnect in the page before the Pi's nightly
download, or the Pi run fails and the next night catches up.

### Other options

- **Serial Bluetooth Terminal** (Kai Morich, Play Store, closed source): manual
  terminal; type `GET` and save the text.
- **SimpleBluetoothLeTerminal** (same author, MIT): a base for a native Android
  app, built in Android Studio.

## 8. File formats

**Export (`.tsv`)** – the file to work with. Tab-separated, one row per reading, no
duplicates, sorted by date and time. The Pi rebuilds `data/nano-t-logger.tsv` from all
raw downloads after every run; the web app saves the same format.

```
# nano-t-logger - temperature log
# exported 2026-12-14 02:15:07 from 12 raw downloads; left out for lack of clock time: 0
# columns, tab-separated:
#   date   YYYY-MM-DD, local time of the logger
#   time   HH:mm:ss, local time of the logger
#   T1..T5  temperature in deg C, 2 decimals; empty = no reading
# when clocks go back in October, the repeated hour is kept only once
date	time	T1	T2	T3	T4	T5
2026-12-13	14:30:00	21.56	21.44	19.94		
2026-12-13	14:35:00	21.56	21.50			
```

- Lines starting with `#` describe the file; the next line names the columns.
- One temperature column per probe, T1 to Tn (n = `NUM_PROBES`). If `NUM_PROBES` was
  changed, the export has as many columns as the largest setting; older rows stay
  empty in the extra columns.
- Decimal point, not comma. In German-locale Excel, open it via
  **Data → From Text/CSV**, choose *Tab* as delimiter and *.* as decimal separator.
- Readings taken after a power cut, before the clock was set again, have no date and
  time; they are left out of the export and counted in the header.

**Raw data (`.csv`)** – exactly what the board sends on `GET`, kept in `data/raw/`
(Pi) or saved next to the export (web app). Downloads overlap, so the same reading
appears in several raw files.

```csv
#BEGIN records=3 interval=300
idx,time,T1,T2,T3,T4,T5
0,+62s,21.50,21.44,19.87,,
1,2026-12-13 14:30:00,21.56,21.44,19.94,,
2,2026-12-13 14:35:00,21.56,21.50,,,
#END records=3 ms=412
```

- `idx` counts from the oldest record still stored on the board.
- `time` is local date and time once the clock was set, else seconds since power-up
  (`+62s`).
- Empty value = no probe or failed reading (row 2: T3 disconnected).

## 9. Troubleshooting and limits

| Symptom | Cause and fix |
| --- | --- |
| `Sensors found: 0` | Missing pull-up, data not on D2, or VDD/GND swapped. Test with one sensor. |
| A column stays empty | Loose contact or long cable; 2.2 kΩ pull-up, shorter branches. |
| Gaps in one column | The probe lost power briefly and reported its start-up value 85.00 °C, which the firmware stores as empty. Frequent gaps: check wiring and the pull-up. |
| `Storage: RAM - lost at power-off!` | LittleFS did not mount – see flash note. |
| Pi: `no connection` in `data/download.log` | Board out of range, phone still connected, or wrong address; the next night catches up. |
| Download incomplete | Range or interference; retry, or `GET n` in smaller parts. |

**Flash note.** LittleFS_Mbed_RP2040 is no longer maintained. Its documentation
reports that newer boards with an ISSI flash chip did not mount with Mbed core 2.4.1+
and recommends core 2.3.1. If `STATUS` reports RAM, install **Arduino Mbed OS Nano
Boards 2.3.1** and upload again. Keep `RP2040_FS_SIZE_KB` ≤ 1024; users report
problems above ~1,500 KB.

**Limits**

- Storage at the default 5 min, by number of probes (halve the days at 2.5 min,
  double them at 10 min):

| Probes | Records kept | Days at 5 min |
| --- | --- | --- |
| 1 | 69,900–139,800 | 243–485 |
| 5 | 30,000–59,900 | 104–208 |
| 10 | 17,500–35,000 | 61–121 |

- ±0.5 °C per sensor; stored with 0.01 °C resolution.
- Clock lost on power-off; the Pi script and the web app set it on every connection.
- Local time: when clocks go back in October, one hour of readings appears twice with
  the same times; the export keeps it only once.
- One BLE connection at a time.

**Status.** A GitHub Action compiles the firmware on every push (see README). Firmware and script are not yet tested on hardware.
Test with one sensor and `INT 5` before a long run.

## 10. Updating the project page

`f418-nano-t-logger.html` is the page for f418.eu/nano-t-logger. Its three download
buttons are plain links to files in the same folder, so upload these four files together:

| File on the server | From the repository |
| --- | --- |
| `index.html` (or any name) | `f418-nano-t-logger.html` |
| `nano-t-logger.ino` | `nano-t-logger.ino` |
| `nano-t-logger.sh` | `nano-t-logger.sh` |
| `nano-t-logger.html` | `nano-t-logger.html` |

After changing the sketch, the script or the app, upload the changed file again; the
page itself stays as it is.

The wiring drawing is also inlined in the page; after changing `docs/sensors.svg`,
replace the `<svg …>…</svg>` inside `<div class="figure">` with the new file's content.

## Sources

- [LittleFS_Mbed_RP2040](https://github.com/khoih-prog/LittleFS_Mbed_RP2040)
- [Arduino forum: LittleFS mount size](https://forum.arduino.cc/t/nano-rp2040-littlefs-mbed-rp2040-mount-size/1379604)
- [ble-serial](https://github.com/Jakeler/ble-serial)
- [SimpleBluetoothLeTerminal](https://github.com/kai-morich/SimpleBluetoothLeTerminal)
- [Serial Bluetooth Terminal](https://play.google.com/store/apps/details?id=de.kai_morich.serial_bluetooth_terminal)
- [Nordic UART Service](https://docs.nordicsemi.com/r/bundle/nrf5_sdk_v17.1.1/page/ble_sdk_app_nus_eval.html)
