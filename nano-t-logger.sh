#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 f418.eu <info@f418.eu> - written with Claude Opus 5.5 (Anthropic)
#
# nano-t-logger.sh - unattended download of the nano-t-logger log on a (headless) Raspberry Pi
#
# Each run downloads the last DAYS days of readings (default 3), saves them as
# data/raw/YYYY-MM-DD_HHMM_nano-t-logger.csv and rebuilds the export data/nano-t-logger.tsv.
# Downloads overlap on purpose: a failed night is filled in by the next run.
#
# Needs: bluez + ble-serial (https://github.com/Jakeler/ble-serial, MIT)
#   sudo apt install -y python3-venv bluez
#   python3 -m venv ~/bleenv && ~/bleenv/bin/pip install ble-serial
#
# Usage:  ./nano-t-logger.sh [ble-address]        (or set ADDR below)
# Exit:   0 ok (or already running), 1 all attempts failed

set -u

# ==== settings ================================================================
ADDR="${1:-${NANO_T_LOGGER_ADDR:-AA:BB:CC:DD:EE:FF}}"   # BLE address of the Nano (ble-scan)
DAYS=3            # days per download; the record count follows the board's interval
TRIES=3            # attempts per run
RETRY_WAIT=120     # seconds between attempts
ROOT="$(cd "$(dirname "$0")" && pwd)"   # repository root
DATA="$ROOT/data"
RAW_DIR="$DATA/raw"
TSV="$DATA/nano-t-logger.tsv"
LOG="$DATA/download.log"
BLE_SERIAL="${BLE_SERIAL:-$HOME/bleenv/bin/ble-serial}"
PORT=/tmp/ttyBLE

# ==== functions ===============================================================

#######################################
# Writes a time-stamped line to stdout and the log file.
# Globals:
#   LOG
# Arguments:
#   Message words.
# Outputs:
#   The line on stdout.
#######################################
log() { echo "$(date '+%F %T') $*" | tee -a "$LOG"; }

#######################################
# One connection attempt: sets the board clock, reads the interval,
# downloads DAYS days of records and checks the #BEGIN/#END counts.
# Globals:
#   ADDR, BLE_SERIAL, PORT, DAYS
# Arguments:
#   Path of the raw CSV to write (without the # lines).
# Returns:
#   0 if complete, 1 on no connection or an incomplete transfer.
#######################################
fetch_once() {
  local out="$1" raw bridge want got
  raw=$(mktemp)

  "$BLE_SERIAL" -d "$ADDR" -p "$PORT" >/tmp/ble-serial.log 2>&1 &
  bridge=$!

  for _ in $(seq 30); do [ -e "$PORT" ] && break; sleep 1; done
  if [ ! -e "$PORT" ]; then
    log "  no connection to $ADDR ($(tail -n 1 /tmp/ble-serial.log))"
    kill "$bridge" 2>/dev/null; wait "$bridge" 2>/dev/null; rm -f "$raw"; return 1
  fi
  sleep 2

  stty -F "$PORT" raw -echo
  exec 3<>"$PORT"
  printf 'TIME %s\n' "$(date '+%F %T')" >&3        # keep the board clock right
  sleep 1
  # ask for the logging interval, then fetch DAYS days' worth of records
  local line interval="" last
  printf 'INT\n' >&3
  while read -r -t 10 -u 3 line; do
    case "$line" in Interval:*) interval=$(echo "$line" | tr -dc '0-9'); break ;; esac
  done
  [ -n "$interval" ] && [ "$interval" -gt 0 ] || interval=300
  last=$(( DAYS * 86400 / interval + 1 ))
  log "  interval ${interval} s -> last $last records"
  printf 'GET %s\n' "$last" >&3
  timeout 600 awk '/^#BEGIN/{on=1} on{print; fflush()} /^#END/{exit}' <&3 >"$raw"
  exec 3>&-
  kill "$bridge" 2>/dev/null; wait "$bridge" 2>/dev/null

  want=$(sed -n 's/^#BEGIN records=\([0-9]*\).*/\1/p' "$raw")
  got=$(grep -cv -e '^#' -e '^idx,' "$raw")
  if [ -z "$want" ] || ! grep -q '^#END' "$raw" || [ "$got" -ne "$want" ]; then
    log "  incomplete: ${got:-0} of ${want:-?} records"
    rm -f "$raw"; return 1
  fi
  grep -v '^#' "$raw" >"$out"
  rm -f "$raw"
}

#######################################
# Rebuilds the export from ALL raw downloads: duplicates from the
# overlapping downloads removed, sorted by date and time, tab-separated.
# Rows without clock time (+123s, after a power cut) are left out.
# The column count is the largest found, so changing NUM_PROBES loses nothing.
# Globals:
#   RAW_DIR, TSV
# Arguments:
#   None.
# Outputs:
#   Number of data rows in the export.
#######################################
build_tsv() {
  local tmp rows skipped ncol
  tmp=$(mktemp)
  LC_ALL=C awk -F, -v OFS='\t' '
    FNR == 1 { n = NF - 2; if (n > maxn) maxn = n; next }   # header: idx,time,T1..Tn
    $2 ~ /^\+/ { l = $0; sub(/^[^,]*,/, "", l)            # no clock time yet:
                  if (!(l in noclock)) { noclock[l]; nc++ }; next }   # count once
    {
      split($2, dt, " ")
      row = dt[1] OFS dt[2]
      for (k = 3; k <= NF; k++) row = row OFS $k
      rows[$2] = row; cols[$2] = NF - 2                    # later downloads win
    }
    END {
      for (t in rows) { r = rows[t]; for (k = cols[t]; k < maxn; k++) r = r OFS; print r }
      print nc + 0 > "/dev/stderr"; print maxn + 0 > "/dev/stderr"
    }
  ' "$RAW_DIR"/*_nano-t-logger.csv 2>"$tmp.meta" | LC_ALL=C sort >"$tmp"
  skipped=$(sed -n 1p "$tmp.meta"); ncol=$(sed -n 2p "$tmp.meta")
  rows=$(wc -l <"$tmp")
  {
    echo "# nano-t-logger - temperature log"
    echo "# exported $(date '+%F %T') from $(ls "$RAW_DIR"/*_nano-t-logger.csv | wc -l) raw downloads; left out for lack of clock time: $skipped"
    echo "# columns, tab-separated:"
    echo "#   date   YYYY-MM-DD, local time of the logger"
    echo "#   time   HH:mm:ss, local time of the logger"
    echo "#   T1..T$ncol  temperature in deg C, 2 decimals; empty = no reading"
    echo "# when clocks go back in October, the repeated hour is kept only once"
    printf 'date\ttime'; for k in $(seq "$ncol"); do printf '\tT%d' "$k"; done; echo
    cat "$tmp"
  } >"$TSV.tmp" && mv "$TSV.tmp" "$TSV"
  rm -f "$tmp" "$tmp.meta"
  echo "$rows"
}

#######################################
# Switches the Pi's Bluetooth adapter off and on before a retry.
# Arguments:
#   None.
#######################################
reset_adapter() {
  bluetoothctl power off >/dev/null 2>&1; sleep 2
  bluetoothctl power on  >/dev/null 2>&1; sleep 3
}

#######################################
# Entry point: lock, up to TRIES attempts, then the export.
# Globals:
#   TRIES, RETRY_WAIT, RAW_DIR
# Arguments:
#   Optional BLE address (read into ADDR at the top).
# Returns:
#   Exits 0 on success or if already running, 1 if all attempts failed.
#######################################
main() {
  exec 9>/tmp/nano-t-logger.lock
  flock -n 9 || { echo "already running"; exit 0; }

  mkdir -p "$RAW_DIR"
  local out rows
  out="$RAW_DIR/$(date +%F_%H%M)_nano-t-logger.csv"

  for attempt in $(seq "$TRIES"); do
    log "attempt $attempt/$TRIES, $ADDR, last $DAYS days"
    if fetch_once "$out"; then
      rows=$(build_tsv)
      log "ok: $(($(wc -l <"$out") - 1)) records saved, $(basename "$TSV") now has $rows rows"
      exit 0
    fi
    [ "$attempt" -lt "$TRIES" ] && { reset_adapter; sleep "$RETRY_WAIT"; }
  done
  log "FAILED after $TRIES attempts - next run will catch up"
  exit 1
}

[[ "${BASH_SOURCE[0]}" == "$0" ]] && main "$@"
