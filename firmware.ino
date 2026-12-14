/**
  @file    firmware.ino
  @brief   nano-t-logger firmware v1.1: temperature logger for the Arduino Nano RP2040 Connect
  @author  f418.eu <info@f418.eu>, written with Claude Opus 5.5 (Anthropic)
  @copyright SPDX-License-Identifier: GPL-3.0-or-later
  ---------------------------------------------------------------------------
  Arduino Nano RP2040 Connect
  - 1 to 10 DS18B20 temperature probes on one 1-Wire bus (pin D2), see NUM_PROBES
  - periodic logging to onboard flash (LittleFS), RAM fallback if flash fails
  - query / download over Bluetooth Low Energy (Nordic UART Service, NUS)
    -> use any BLE UART terminal, e.g. "Serial Bluetooth Terminal" (Android)
  - the same commands also work over the USB serial monitor (115200 baud)

  Board package : "Arduino Mbed OS Nano Boards"  (board: Arduino Nano RP2040 Connect)
  Libraries     : ArduinoBLE, OneWire, DallasTemperature, LittleFS_Mbed_RP2040

  Commands (case-insensitive, end with newline):
    HELP                     list commands
    NOW                      read all sensors right now (not stored)
    STATUS                   storage, record count, interval, clock, sensors
    GET                      download the whole log as CSV
    GET n                    download the last n records
    INT [seconds]            show / set logging interval (2 ... 86400)
    TIME [YYYY-MM-DD HH:MM:SS | unix-seconds]   show / set the clock
    SCAN                     look for newly connected sensors (keeps columns)
    REMAP                    forget all sensor assignments, re-assign sorted by address
    CLEAR YES                erase the whole log
  ---------------------------------------------------------------------------
*/

// ==== configuration ===========================================================
#define USE_FLASH_STORAGE   1       // 0 = RAM only (data lost on power-off)

// LittleFS_Mbed_RP2040 settings - must come before the #include
#define _LFS_LOGLEVEL_      1
#define RP2040_FS_SIZE_KB   1024    // flash partition for the log (keep <= 1024)
#define FORCE_REFORMAT      false

#include <ArduinoBLE.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <stdarg.h>
#if USE_FLASH_STORAGE
  #include <LittleFS_Mbed_RP2040.h>
#endif

const char*    FW_VERSION         = "1.1";
const char*    BLE_NAME           = "nano-t-logger";   // name shown in the phone app
const uint8_t  ONE_WIRE_PIN       = 2;              // D2, 4.7 kOhm pull-up to 3.3 V
// Number of probes soldered to the bus: set this before uploading (1 ... 10).
// Changing it later starts a new, empty log - download the old data first.
const uint8_t  NUM_PROBES         = 5;
static_assert(NUM_PROBES >= 1 && NUM_PROBES <= 10, "NUM_PROBES must be between 1 and 10");
const uint32_t DEFAULT_INTERVAL_S = 300;            // 5 min; change here or with INT at runtime
const uint32_t MIN_INTERVAL_S     = 2;              // a 12-bit conversion needs 750 ms
const uint32_t MAX_INTERVAL_S     = 86400;
const uint32_t CONVERSION_MS      = 800;
const uint16_t RAM_RECORDS        = 2000;           // fallback ring buffer size
const uint16_t BLE_CHUNK          = 20;             // bytes per notification (default MTU 23)
const uint8_t  BLE_CHUNK_DELAY_MS = 8;              // pacing between notifications
const uint16_t RX_IDLE_MS         = 300;            // run a BLE command if no newline arrives
const int16_t  NO_VALUE           = INT16_MIN;      // "sensor missing" marker

// ==== data types ==============================================================
/** @brief One stored reading of all probes; packed, 4 + 2 * NUM_PROBES bytes. */
struct __attribute__((packed)) Record {
  uint32_t t;                   ///< unix time (local) if >= 1e9, else seconds since power-up
  int16_t  c[NUM_PROBES];       ///< temperature in 1/100 degC per column, NO_VALUE if missing
};

/** @brief Settings kept in flash across restarts. */
struct Config {
  uint32_t magic;               ///< CFG_MAGIC, detects foreign or old files
  uint32_t numProbes;           ///< NUM_PROBES the log was written with
  uint32_t intervalS;           ///< lo