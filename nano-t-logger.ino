/**
  @file    nano-t-logger.ino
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
  uint32_t intervalS;           ///< logging interval in seconds
  uint8_t  addr[NUM_PROBES][8]; ///< 1-Wire ROM code per column, all-zero = free
};
const uint32_t CFG_MAGIC = 0x544C4732;  // "TLG2"

// each of the two log files may use 40 % of the flash partition
const uint32_t RECORDS_PER_FILE = (RP2040_FS_SIZE_KB * 1024UL * 2 / 5) / sizeof(Record);

// ==== globals =================================================================
OneWire           oneWire(ONE_WIRE_PIN);
DallasTemperature sensors(&oneWire);
Config            cfg;

BLEService        nusService("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
BLECharacteristic rxChar("6E400002-B5A3-F393-E0A9-E50E24DCCA9E",
                         BLEWrite | BLEWriteWithoutResponse, 64);
BLECharacteristic txChar("6E400003-B5A3-F393-E0A9-E50E24DCCA9E",
                         BLENotify | BLERead, BLE_CHUNK);
bool bleOk = false;

#if USE_FLASH_STORAGE
  LittleFS_MBED* myFS = nullptr;
  #define FS_PATH(p) MBED_LITTLEFS_FILE_PREFIX p
  const char* CFG_PATH = FS_PATH("/config.bin");
  const char* LOG_OLD  = FS_PATH("/log_old.bin");
  const char* LOG_CUR  = FS_PATH("/log_cur.bin");
#endif
bool     flashOk  = false;
uint32_t oldCount = 0, curCount = 0;            // records in the two flash files
Record*  ring     = nullptr;                    // RAM fallback
uint16_t ringHead = 0, ringCount = 0;

// clock
uint64_t uptimeMs   = 0;
uint32_t lastMillis = 0;
bool     clockSet   = false;
int64_t  epochOffset = 0;                       // unix = uptimeS + epochOffset

// sampling
uint32_t nextSampleS  = 0;
bool     convPending  = false;
uint32_t convStartMs  = 0;
Record   lastRecord;
bool     haveLast     = false;

// command input
char     serBuf[96];  uint8_t serLen = 0;
char     bleBuf[96];  uint8_t bleLen = 0;  uint32_t bleLastRx = 0;
bool     toBle = false;                         // where replies go right now

// ==== clock ===================================================================

/**
 * @brief Advances the 64-bit uptime from millis(); call often.
 *
 * Handles the 49-day wrap-around of millis().
 */
void updateClock() {
  uint32_t m = millis();
  uptimeMs += (uint32_t)(m - lastMillis);
  lastMillis = m;
}

/**
 * @brief Seconds since power-up.
 * @return uptime in s
 */
uint32_t uptimeS() { return (uint32_t)(uptimeMs / 1000ULL); }

/**
 * @brief Timestamp for a new record.
 * @return unix time (local) once TIME was set, else seconds since power-up
 */
uint32_t nowStamp() { return clockSet ? (uint32_t)(epochOffset + uptimeS()) : uptimeS(); }

/**
 * @brief Days since 1970-01-01 for a calendar date (proleptic Gregorian).
 * @param y year
 * @param m month 1..12
 * @param d day 1..31
 * @return days since the epoch
 */
int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

/**
 * @brief Calendar date for a day count; inverse of daysFromCivil().
 * @param z days since 1970-01-01
 * @param[out] y year
 * @param[out] m month 1..12
 * @param[out] d day 1..31
 */
void civilFromDays(int64_t z, int& y, unsigned& m, unsigned& d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  y = (int)(yoe + era * 400);
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y += (m <= 2);
}

/**
 * @brief Formats a record timestamp.
 *
 * Writes "YYYY-MM-DD HH:MM:SS" or "+12345s".
 *
 * @param t   unix time, or seconds since power-up if below 1e9
 * @param out buffer, at least 24 bytes
 * @param n   size of out
 */
void formatStamp(uint32_t t, char* out, size_t n) {
  if (t >= 1000000000UL) {
    int y; unsigned mo, d;
    civilFromDays(t / 86400UL, y, mo, d);
    uint32_t s = t % 86400UL;
    snprintf(out, n, "%04d-%02u-%02u %02lu:%02lu:%02lu", y, mo, d,
             (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
  } else {
    snprintf(out, n, "+%lus", (unsigned long)t);
  }
}

/**
 * @brief Formats a temperature in 1/100 degC as "21.56".
 * @param v   value, NO_VALUE gives an empty string
 * @param out buffer, at least 10 bytes
 * @param n   size of out
 */
void formatTemp(int16_t v, char* out, size_t n) {
  if (v == NO_VALUE) { out[0] = 0; return; }
  int a = v < 0 ? -v : v;
  snprintf(out, n, "%s%d.%02d", v < 0 ? "-" : "", a / 100, a % 100);
}

// ==== output ==================================================================

/**
 * @brief Sends bytes as BLE notifications in BLE_CHUNK pieces.
 *
 * Paced with BLE_CHUNK_DELAY_MS so no phone drops packets.
 *
 * @param data bytes to send
 * @param len  number of bytes
 * @return false if the central disconnected meanwhile
 */
bool bleSend(const uint8_t* data, size_t len) {
  while (len) {
    if (!BLE.connected()) return false;
    size_t n = len < BLE_CHUNK ? len : BLE_CHUNK;
    txChar.writeValue(data, n);
    data += n; len -= n;
    BLE.poll();
    delay(BLE_CHUNK_DELAY_MS);
  }
  return true;
}

/**
 * @brief printf-style reply to whoever sent the current command.
 * @param fmt printf format, result is cut at 159 characters
 * @return false if the BLE link was lost (stop sending)
 */
bool say(const char* fmt, ...) {
  char buf[160];
  va_list ap; va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return true;
  if (n >= (int)sizeof(buf)) n = sizeof(buf) - 1;
  if (toBle) return bleSend((const uint8_t*)buf, n);
  Serial.write((const uint8_t*)buf, n);
  return true;
}

// ==== config ==================================================================

/**
 * @brief Tells whether a 1-Wire address slot is free.
 * @param a 8-byte ROM code
 * @return true if all bytes are zero
 */
bool addrEmpty(const uint8_t* a) { for (int i = 0; i < 8; i++) if (a[i]) return false; return true; }

/**
 * @brief Resets cfg to defaults: no probes assigned, DEFAULT_INTERVAL_S.
 */
void defaultConfig() {
  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = CFG_MAGIC;
  cfg.numProbes = NUM_PROBES;
  cfg.intervalS = DEFAULT_INTERVAL_S;
}
// forward declarations: used by loadConfig() before their definitions
void clearLog();
void saveConfig();

/**
 * @brief Loads the saved settings from flash into cfg.
 *
 * If they were written for another NUM_PROBES (or by an older
 * firmware), the stored records no longer fit: the log is cleared
 * and fresh settings are saved.
 */
void loadConfig() {
  defaultConfig();
#if USE_FLASH_STORAGE
  if (!flashOk) return;
  FILE* f = fopen(CFG_PATH, "rb");
  if (!f) return;
  Config c;
  bool ok = fread(&c, sizeof(c), 1, f) == 1 && c.magic == CFG_MAGIC && c.numProbes == NUM_PROBES;
  fclose(f);
  if (ok && c.intervalS >= MIN_INTERVAL_S && c.intervalS <= MAX_INTERVAL_S) { cfg = c; return; }
  if (!ok) {
    Serial.println("! settings were for another NUM_PROBES - starting a new log");
    clearLog();
    saveConfig();
  }
#endif
}

/**
 * @brief Writes cfg to flash (no-op when running from RAM).
 */
void saveConfig() {
#if USE_FLASH_STORAGE
  if (!flashOk) return;
  FILE* f = fopen(CFG_PATH, "wb");
  if (!f) return;
  fwrite(&cfg, sizeof(cfg), 1, f);
  fclose(f);
#endif
}

// ==== sensors =================================================================

/**
 * @brief Formats a ROM code as "28:FF:...:XX".
 * @param a   8-byte ROM code
 * @param out buffer, at least 24 bytes
 */
void addrToStr(const uint8_t* a, char* out) {   // out >= 24 chars
  char* p = out;                                 // "28:FF:..:XX" = 23 chars + NUL
  for (int i = 0; i < 8; i++) p += sprintf(p, i < 7 ? "%02X:" : "%02X", a[i]);
}

/**
 * @brief Finds the column a probe is assigned to.
 * @param a 8-byte ROM code
 * @return column 0..NUM_PROBES-1, or -1
 */
int findSlot(const uint8_t* a) {
  for (int i = 0; i < NUM_PROBES; i++) if (memcmp(cfg.addr[i], a, 8) == 0) return i;
  return -1;
}

/**
 * @brief Number of columns with a probe assigned.
 * @return 0..NUM_PROBES
 */
int assignedCount() {
  int n = 0;
  for (int i = 0; i < NUM_PROBES; i++) if (!addrEmpty(cfg.addr[i])) n++;
  return n;
}

/**
 * @brief Searches the 1-Wire bus and assigns probes to columns.
 *
 * Also sets 12-bit resolution and saves cfg if anything changed.
 *
 * @param remap false: keep existing columns, put new probes into free ones;
 *              true: clear all, assign found probes sorted by ROM code
 * @return number of DS18B20-family devices found
 */
int scanSensors(bool remap) {
  sensors.begin();
  sensors.setWaitForConversion(false);
  uint8_t found[16][8]; int nf = 0;
  int total = sensors.getDeviceCount();
  for (int i = 0; i < total && nf < 16; i++) {
    DeviceAddress a;
    if (sensors.getAddress(a, i) && sensors.validFamily(a)) { memcpy(found[nf++], a, 8); }
  }
  // sort ascending so the order is reproducible
  for (int i = 0; i < nf; i++)
    for (int j = i + 1; j < nf; j++)
      if (memcmp(found[j], found[i], 8) < 0) {
        uint8_t t[8]; memcpy(t, found[i], 8); memcpy(found[i], found[j], 8); memcpy(found[j], t, 8);
      }
  if (remap) memset(cfg.addr, 0, sizeof(cfg.addr));
  int added = 0;
  for (int i = 0; i < nf; i++) {
    sensors.setResolution(found[i], 12);
    if (findSlot(found[i]) >= 0) continue;
    int slot = -1;
    for (int s = 0; s < NUM_PROBES; s++) if (addrEmpty(cfg.addr[s])) { slot = s; break; }
    if (slot < 0) break;                       // more than NUM_PROBES found: ignore the rest
    memcpy(cfg.addr[slot], found[i], 8);
    added++;
  }
  if (added || remap) saveConfig();
  return nf;
}

/**
 * @brief Reads the converted temperatures into a record.
 *
 * Call CONVERSION_MS after requestTemperatures().
 *
 * @param r record to fill; empty columns and failed reads get NO_VALUE
 */
void readInto(Record& r) {
  r.t = nowStamp();
  for (int i = 0; i < NUM_PROBES; i++) {
    r.c[i] = NO_VALUE;
    if (addrEmpty(cfg.addr[i])) continue;
    float c = sensors.getTempC(cfg.addr[i]);
    if (c == DEVICE_DISCONNECTED_C) continue;
    int16_t v = (int16_t)lroundf(c * 100.0f);
    if (v == 8500) continue;                     // 85.00 = power-on value after a brief power loss
    r.c[i] = v;
  }
}

// ==== storage =================================================================
#if USE_FLASH_STORAGE

/**
 * @brief Number of whole records in a log file.
 * @param path file path
 * @return records, 0 if missing
 */
uint32_t fileRecords(const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fclose(f);
  return sz > 0 ? (uint32_t)sz / sizeof(Record) : 0;
}
#endif

/**
 * @brief Mounts LittleFS and counts stored records.
 *
 * Falls back to a RAM ring of RAM_RECORDS if the mount fails.
 */
void storageInit() {
#if USE_FLASH_STORAGE
  myFS = new LittleFS_MBED();
  flashOk = myFS->init();
  if (flashOk) {
    oldCount = fileRecords(LOG_OLD);
    curCount = fileRecords(LOG_CUR);
    return;
  }
  Serial.println("! LittleFS mount failed - using RAM buffer");
#endif
  ring = new Record[RAM_RECORDS];
}

/**
 * @brief Records currently stored.
 * @return count over both log files or the RAM ring
 */
uint32_t totalRecords() { return flashOk ? oldCount + curCount : ringCount; }

/**
 * @brief Upper bound of stored records.
 * @return records before the oldest are dropped
 */
uint32_t capacity()     { return flashOk ? 2 * RECORDS_PER_FILE : RAM_RECORDS; }

/**
 * @brief Appends a record to the log.
 *
 * When log_cur.bin is full it becomes log_old.bin, replacing the
 * previous one, so the newest 40..80 % of the partition is kept.
 *
 * @param r record to store
 * @return false on a write error
 */
bool storeRecord(const Record& r) {
#if USE_FLASH_STORAGE
  if (flashOk) {
    if (curCount >= RECORDS_PER_FILE) {         // rotate: drop oldest half
      remove(LOG_OLD);
      rename(LOG_CUR, LOG_OLD);
      oldCount = curCount;
      curCount = 0;
    }
    FILE* f = fopen(LOG_CUR, "ab");
    if (!f) return false;
    bool ok = fwrite(&r, sizeof(r), 1, f) == 1;
    fclose(f);
    if (ok) curCount++;
    return ok;
  }
#endif
  if (!ring) return false;
  ring[(ringHead + ringCount) % RAM_RECORDS] = r;
  if (ringCount < RAM_RECORDS) ringCount++;
  else ringHead = (ringHead + 1) % RAM_RECORDS;
  return true;
}

/**
 * @brief Deletes all stored records.
 */
void clearLog() {
#if USE_FLASH_STORAGE
  if (flashOk) { remove(LOG_OLD); remove(LOG_CUR); oldCount = curCount = 0; return; }
#endif
  ringHead = ringCount = 0;
}

/** @brief Callback for forEachRecord(): gets the index and record, returns false to stop. */
typedef bool (*RecordFn)(uint32_t idx, const Record& r);

/**
 * @brief Calls fn for stored records, oldest first.
 * @param from  index of the first record (0 = oldest)
 * @param count number of records
 * @param fn    callback; returns false to stop
 */
void forEachRecord(uint32_t from, uint32_t count, RecordFn fn) {
  uint32_t end = from + count;
#if USE_FLASH_STORAGE
  if (flashOk) {
    const char* files[2]  = { LOG_OLD, LOG_CUR };
    uint32_t    counts[2] = { oldCount, curCount };
    uint32_t base = 0;
    for (int k = 0; k < 2; k++) {
      uint32_t first = from > base ? from - base : 0;          // index inside this file
      uint32_t last  = end - base < counts[k] ? end - base : counts[k];
      if (end > base && first < last) {
        FILE* f = fopen(files[k], "rb");
        if (f) {
          fseek(f, (long)(first * sizeof(Record)), SEEK_SET);
          Record r;
          for (uint32_t i = first; i < last; i++) {
            if (fread(&r, sizeof(r), 1, f) != 1) break;
            if (!fn(base + i, r)) { fclose(f); return; }
          }
          fclose(f);
        }
      }
      base += counts[k];
    }
    return;
  }
#endif
  for (uint32_t i = from; i < end && i < ringCount; i++)
    if (!fn(i, ring[(ringHead + i) % RAM_RECORDS])) return;
}

// ==== sampling ================================================================

/**
 * @brief Short flash of the onboard LED after each stored record.
 */
void blinkLed() { digitalWrite(LED_BUILTIN, HIGH); delay(30); digitalWrite(LED_BUILTIN, LOW); }

/**
 * @brief Non-blocking sampling state machine; call from loop().
 *
 * Starts a conversion when a sample is due and stores the record
 * CONVERSION_MS later, so Bluetooth stays responsive meanwhile.
 */
void serviceSampling() {
  uint32_t now = uptimeS();
  if (!convPending && now >= nextSampleS) {
    sensors.requestTemperatures();             // non-blocking (setWaitForConversion(false))
    convPending = true;
    convStartMs = millis();
  }
  if (convPending && millis() - convStartMs >= CONVERSION_MS) {
    convPending = false;
    readInto(lastRecord);
    haveLast = true;
    if (!storeRecord(lastRecord)) Serial.println("! write failed");
    blinkLed();
    nextSampleS += cfg.intervalS;
    if (nextSampleS <= now) nextSampleS = now + cfg.intervalS;   // fell behind: resync
  }
}

// ==== commands ================================================================

/**
 * @brief Sends one record as a CSV line (used by GET).
 * @param idx index of the record
 * @param r   the record
 * @return false if the link was lost
 */
bool csvLine(uint32_t idx, const Record& r) {
  char line[160], ts[24], v[10];
  formatStamp(r.t, ts, sizeof(ts));
  int n = snprintf(line, sizeof(line), "%lu,%s", (unsigned long)idx, ts);
  for (int i = 0; i < NUM_PROBES; i++) {
    formatTemp(r.c[i], v, sizeof(v));
    n += snprintf(line + n, sizeof(line) - n, ",%s", v);
  }
  return say("%s\n", line);
}

/**
 * @brief HELP: lists the commands.
 */
void cmdHelp() {
  say("Commands:\n");
  say(" NOW | STATUS | GET [n]\n");
  say(" INT [s] | TIME [YYYY-MM-DD HH:MM:SS]\n");
  say(" SCAN | REMAP | CLEAR YES | HELP\n");
}

/**
 * @brief NOW: reads all probes immediately, without storing.
 */
void cmdNow() {
  sensors.requestTemperatures();
  uint32_t t0 = millis();
  while (millis() - t0 < CONVERSION_MS) { BLE.poll(); delay(5); }
  Record r; readInto(r);
  char ts[24]; formatStamp(r.t, ts, sizeof(ts));
  say("NOW %s\n", ts);
  for (int i = 0; i < NUM_PROBES; i++) {
    if (addrEmpty(cfg.addr[i])) continue;
    char v[10]; formatTemp(r.c[i], v, sizeof(v));
    say(" T%d: %s C\n", i + 1, v[0] ? v : "--");
  }
  if (assignedCount() == 0) say(" no sensors - check wiring, then SCAN\n");
}

/**
 * @brief STATUS: storage, record count, interval, clock, probes and addresses.
 */
void cmdStatus() {
  char ts[24];
  say("nano-t-logger fw %s\n", FW_VERSION);
  say("Storage: %s\n", flashOk ? "flash (LittleFS)" : "RAM - lost at power-off!");
  say("Records: %lu / %lu\n", (unsigned long)totalRecords(), (unsigned long)capacity());
  say("Interval: %lu s\n", (unsigned long)cfg.intervalS);
  formatStamp(nowStamp(), ts, sizeof(ts));
  say("Clock: %s%s\n", ts, clockSet ? "" : " (not set, use TIME)");
  say("Probes: %d / %d\n", assignedCount(), NUM_PROBES);
  for (int i = 0; i < NUM_PROBES; i++) {
    if (addrEmpty(cfg.addr[i])) continue;
    char a[24], v[10];
    addrToStr(cfg.addr[i], a);
    formatTemp(haveLast ? lastRecord.c[i] : NO_VALUE, v, sizeof(v));
    say(" T%d %s %s\n", i + 1, a, v[0] ? v : "--");
  }
}

/**
 * @brief GET [n]: sends the log, or its newest n records, as CSV.
 *
 * Framed by #BEGIN / #END lines carrying the count for checking.
 *
 * @param arg optional record count
 */
void cmdGet(const char* arg) {
  uint32_t total = totalRecords();
  uint32_t n = total;
  if (arg && *arg) { long k = atol(arg); if (k > 0 && (uint32_t)k < total) n = (uint32_t)k; }
  uint32_t from = total - n;
  uint32_t t0 = millis();
  if (!say("#BEGIN records=%lu interval=%lu\n", (unsigned long)n, (unsigned long)cfg.intervalS)) return;
  char head[96];
  int h = snprintf(head, sizeof(head), "idx,time");
  for (int i = 0; i < NUM_PROBES; i++) h += snprintf(head + h, sizeof(head) - h, ",T%d", i + 1);
  say("%s\n", head);
  forEachRecord(from, n, csvLine);
  say("#END records=%lu ms=%lu\n", (unsigned long)n, (unsigned long)(millis() - t0));
}

/**
 * @brief INT [s]: shows or sets the logging interval.
 * @param arg optional new interval in seconds (MIN_INTERVAL_S..MAX_INTERVAL_S)
 */
void cmdInt(const char* arg) {
  if (arg && *arg) {
    long s = atol(arg);
    if (s < (long)MIN_INTERVAL_S || s > (long)MAX_INTERVAL_S) {
      say("ERR interval %lu..%lu s\n", (unsigned long)MIN_INTERVAL_S, (unsigned long)MAX_INTERVAL_S);
      return;
    }
    cfg.intervalS = (uint32_t)s;
    saveConfig();
    nextSampleS = uptimeS() + cfg.intervalS;
  }
  say("Interval: %lu s\n", (unsigned long)cfg.intervalS);
}

/**
 * @brief TIME [date time | unix]: shows or sets the clock.
 * @param arg "YYYY-MM-DD HH:MM:SS" (local time) or unix seconds
 */
void cmdTime(char* arg) {
  if (arg && *arg) {
    uint32_t epoch = 0;
    for (char* p = arg; *p; p++) if (*p == 'T' || *p == 't') *p = ' ';
    int y; unsigned mo, d, h = 0, mi = 0, s = 0;
    int got = sscanf(arg, "%d-%u-%u %u:%u:%u", &y, &mo, &d, &h, &mi, &s);
    if (got >= 3) {
      if (y < 2020 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59) {
        say("ERR bad date\n"); return;
      }
      epoch = (uint32_t)(daysFromCivil(y, mo, d) * 86400LL + h * 3600UL + mi * 60UL + s);
    } else {
      epoch = strtoul(arg, nullptr, 10);
      if (epoch < 1577836800UL) { say("ERR use YYYY-MM-DD HH:MM:SS\n"); return; }
    }
    epochOffset = (int64_t)epoch - (int64_t)uptimeS();
    clockSet = true;
  }
  char ts[24]; formatStamp(nowStamp(), ts, sizeof(ts));
  say("Clock: %s%s\n", ts, clockSet ? "" : " (not set)");
}

/**
 * @brief Parses one command line and runs it.
 * @param line    command text, modified in place
 * @param fromBle true: answer over BLE, false: over USB serial
 */
void handleCommand(char* line, bool fromBle) {
  toBle = fromBle;
  while (*line == ' ') line++;
  if (!*line) return;
  char* arg = strchr(line, ' ');
  if (arg) { *arg++ = 0; while (*arg == ' ') arg++; }
  for (char* p = line; *p; p++) *p = toupper(*p);

  if      (!strcmp(line, "HELP") || !strcmp(line, "?")) cmdHelp();
  else if (!strcmp(line, "NOW"))    cmdNow();
  else if (!strcmp(line, "STATUS")) cmdStatus();
  else if (!strcmp(line, "GET"))    cmdGet(arg);
  else if (!strcmp(line, "INT"))    cmdInt(arg);
  else if (!strcmp(line, "TIME"))   cmdTime(arg);
  else if (!strcmp(line, "SCAN"))   { int n = scanSensors(false); say("Found %d, assigned %d\n", n, assignedCount()); }
  else if (!strcmp(line, "REMAP"))  { int n = scanSensors(true);  say("Found %d, assigned %d (sorted)\n", n, assignedCount()); }
  else if (!strcmp(line, "CLEAR")) {
    if (arg && (!strcmp(arg, "YES") || !strcmp(arg, "yes"))) { clearLog(); say("Log cleared\n"); }
    else say("Send CLEAR YES to erase the log\n");
  }
  else say("? unknown command, send HELP\n");
  toBle = false;
}

/**
 * @brief Collects characters into a line buffer; runs the command on CR or LF.
 * @param c       received character
 * @param buf     line buffer
 * @param len     current length, updated
 * @param cap     size of buf
 * @param fromBle where the line came from
 */
void feed(char c, char* buf, uint8_t& len, uint8_t cap, bool fromBle) {
  if (c == '\r' || c == '\n') {
    if (len) { buf[len] = 0; handleCommand(buf, fromBle); len = 0; }
  } else if (len < cap - 1) {
    buf[len++] = c;
  }
}

/**
 * @brief Reads commands from USB serial and BLE; call from loop().
 *
 * Some apps send no line ending: a BLE line is also run after
 * RX_IDLE_MS without new characters.
 */
void serviceInput() {
  while (Serial.available()) feed((char)Serial.read(), serBuf, serLen, sizeof(serBuf), false);

  if (!bleOk) return;
  BLE.poll();
  if (rxChar.written()) {
    int n = rxChar.valueLength();
    const uint8_t* v = rxChar.value();
    for (int i = 0; i < n; i++) feed((char)v[i], bleBuf, bleLen, sizeof(bleBuf), true);
    bleLastRx = millis();
  }
  // some apps send without a line ending: run the command after a short pause
  if (bleLen && millis() - bleLastRx > RX_IDLE_MS) {
    bleBuf[bleLen] = 0; bleLen = 0;
    handleCommand(bleBuf, true);
  }
}

// ==== setup / loop ============================================================

/**
 * @brief Arduino entry: storage, settings, probes, Bluetooth, first status.
 */
void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 2000) {}   // don't block when running on battery
  lastMillis = millis();

  storageInit();
  loadConfig();
  int n = scanSensors(assignedCount() == 0);    // first boot: assign sorted
  Serial.print("Sensors found: "); Serial.println(n);

  if (BLE.begin()) {
    BLE.setLocalName(BLE_NAME);
    BLE.setDeviceName(BLE_NAME);
    BLE.setAdvertisedService(nusService);
    nusService.addCharacteristic(rxChar);
    nusService.addCharacteristic(txChar);
    BLE.addService(nusService);
    BLE.advertise();
    bleOk = true;
    Serial.print("BLE advertising as "); Serial.println(BLE_NAME);
  } else {
    Serial.println("! BLE init failed - USB serial only");
  }

  nextSampleS = uptimeS() + 2;                  // first sample shortly after boot
  toBle = false;
  cmdStatus();
}

/**
 * @brief Restarts advertising after a disconnect; call from loop().
 *
 * Whether ArduinoBLE does this by itself depends on its version.
 */
void serviceBle() {
  static bool wasConnected = false;
  if (!bleOk) return;
  bool now = BLE.connected();
  if (wasConnected && !now) BLE.advertise();
  wasConnected = now;
}

/**
 * @brief Arduino main loop: clock, commands, Bluetooth, sampling.
 */
void loop() {
  updateClock();
  serviceInput();
  serviceBle();
  serviceSampling();
}
