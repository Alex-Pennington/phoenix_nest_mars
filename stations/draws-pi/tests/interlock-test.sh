#!/bin/bash
# The dummy-load interlock in draws-txwav and draws-ptt (gale-key's
# check_interlock rules). Drives `draws-txwav --check` with a fake clock
# (DRAWS_NOW) and made-up interlock files; draws-txwav's keying path with stale
# files on the real clock, through a fake draws-ptt that fails the test if it is
# ever called; and draws-ptt on and off on the real clock, through a fake
# pinctrl on PATH that only logs. Nothing keys: no audio device and no GPIO is
# opened. Set TMPDIR first: every scratch file goes under it.
# INTERLOCK_TEST_BIN runs another copy of bin/ (the mutation check).
# Needs bash, python3, date (GNU).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${INTERLOCK_TEST_BIN:-$HERE/bin}"
TXWAV="$BIN/draws-txwav"
PTT_BIN="$BIN/draws-ptt"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT

ME="$(id -un)"
F="$T/tx-enabled"
sed -e "s|^TX_ENABLE_FILE=.*|TX_ENABLE_FILE=$F|" \
    -e "s|^TX_ENABLE_RADIO=.*|TX_ENABLE_RADIO=test-radio|" \
    -e "s|^TX_ENABLE_HOST=.*|TX_ENABLE_HOST=test-host|" \
    -e "s|^TX_ENABLE_OWNER=.*|TX_ENABLE_OWNER=$ME|" \
    "$HERE/config/station.env" > "$T/station.env"
# The fake PTT: any call at all is a failure.
printf '#!/bin/bash\necho "$*" >> "%s/ptt.log"\nexit 1\n' "$T" > "$T/fake-ptt"
chmod +x "$T/fake-ptt"
export DRAWS_ENV="$T/station.env" DRAWS_PTT="$T/fake-ptt" DRAWS_DRY_RUN=1 \
    DRAWS_LOCK="$T/tx.lock" TMPDIR="$T"

n_ok=0
fail() { echo "FAIL: $*"; exit 1; }
pass() { echo "ok   $*"; n_ok=$((n_ok + 1)); }

# write DATE WRITTEN [EXTRA LINE...]: an interlock file, mode 0644.
write() {
    local d="$1" w="$2"; shift 2
    { echo "marker = DUMMY_LOAD_CONFIRMED"; echo "radio = test-radio"; echo "host = test-host"
      [[ -n "$d" ]] && echo "date = $d"
      [[ -n "$w" ]] && echo "written = $w"
      for l in "$@"; do echo "$l"; done; } > "$F"
    chmod 0644 "$F"
}
# holds NOW NAME / refused NOW WANT NAME: run --check at NOW.
holds() {
    local out rc=0; out="$(DRAWS_NOW="$1" "$TXWAV" --check 2>&1)" || rc=$?
    [[ $rc == 0 ]] || fail "$2: refused (rc=$rc): $out"
    pass "$2"
}
refused() {
    local out rc=0; out="$(DRAWS_NOW="$1" "$TXWAV" --check 2>&1)" || rc=$?
    [[ $rc == 3 ]] || fail "$3: rc=$rc, not 3: $out"
    [[ "$out" == *"keying is off"*"$2"* ]] || fail "$3: reason not '$2': $out"
    pass "$3 (refused: $2)"
}

NOW=2026-11-30T12:00:00Z
# The fixture: gale-key's interlock_text plus attested and by (greybeard-ale#30's fields).
cp "$HERE/tests/interlock-fixture.txt" "$F"; chmod 0644 "$F"
holds "$NOW" "fixture, at its written time"
holds 2026-11-30T13:00:00Z "fixture, exactly 60 min old"
refused 2026-11-30T13:01:00Z "61 min old" "fixture, 61 min old"

write 2026-11-30 2026-11-30T11:55:00Z
holds "$NOW" "fresh, 5 min old"
write 2026-11-30 2026-11-30T10:59:00Z
refused "$NOW" "61 min old" "61 min old"
write 2026-11-30 2026-11-30T12:04:00Z
holds "$NOW" "4 min ahead (inside gale-key's 5 min skew)"
write 2026-11-30 2026-11-30T12:06:00Z
refused "$NOW" "written in the future" "6 min ahead"
write 2026-11-29 2026-11-29T23:50:00Z
refused 2026-11-30T00:10:00Z "not today" "yesterday's file, 20 min old across UTC midnight"
write 2026-11-29 2026-11-29T12:00:00Z
refused "$NOW" "not today" "yesterday's file, 24 h old"
write 2026-11-30 2026-11-29T23:50:00Z
refused 2026-11-30T00:10:00Z "written on 2026-11-29" "dated today, written yesterday 20 min ago"

rm -f "$F"
refused "$NOW" "no interlock file" "missing"
: > "$F"; chmod 0644 "$F"
refused "$NOW" "names marker" "empty (a touched file)"
write 2026-11-30 ""
refused "$NOW" "no written" "no written line"
write 2026-11-30 "2026-11-30 11:55"
refused "$NOW" "no written" "malformed written"
write 2026-11-30 2026-11-30T11:55:00Z "garbage line"
refused "$NOW" "unreadable" "malformed line (not key = value)"
write "" 2026-11-30T11:55:00Z
refused "$NOW" "not today" "no date line"
printf '\xff\xfe\n' > "$F"; chmod 0644 "$F"
refused "$NOW" "unreadable" "not UTF-8"
write 2026-11-30 2026-11-30T11:55:00Z; chmod 0200 "$F"
if [[ "$(id -u)" != 0 ]]; then refused "$NOW" "unreadable" "unreadable by this user"; fi

write 2026-11-30 2026-11-30T11:55:00Z
sed -i 's/^marker = .*/marker = PTT_CONFIRMED/' "$F"
refused "$NOW" "names marker" "another marker"
write 2026-11-30 2026-11-30T11:55:00Z; sed -i 's/^radio = .*/radio = other/' "$F"
refused "$NOW" "names radio" "another radio"
write 2026-11-30 2026-11-30T11:55:00Z; sed -i 's/^host = .*/host = other/' "$F"
refused "$NOW" "names host" "another host"
write 2026-11-30 2026-11-30T11:55:00Z; chmod 0664 "$F"
refused "$NOW" "writable by others" "group-writable"
write 2026-11-30 2026-11-30T11:55:00Z; mv "$F" "$T/real"; ln -s "$T/real" "$F"
refused "$NOW" "not a plain file" "a symlink to a good file"
rm -f "$F"; mv "$T/real" "$F"

write 2026-11-30 2026-11-30T11:55:00Z
holds "$NOW" "good file again"
cp "$T/station.env" "$T/station.env.good"
sed -i "s|^TX_ENABLE_OWNER=.*|TX_ENABLE_OWNER=root|" "$T/station.env"
if [[ "$(id -u)" != 0 ]]; then refused "$NOW" "not owned by root" "owner is not TX_ENABLE_OWNER"; fi
cp "$T/station.env.good" "$T/station.env"; sed -i "s|^TX_ENABLE_RADIO=.*|TX_ENABLE_RADIO=|" "$T/station.env"
refused "$NOW" "TX_ENABLE_RADIO is not set" "blank TX_ENABLE_RADIO (as shipped)"
cp "$T/station.env.good" "$T/station.env"; sed -i "s|^TX_ENABLE_HOST=.*|TX_ENABLE_HOST=|" "$T/station.env"
refused "$NOW" "TX_ENABLE_HOST is not set" "blank TX_ENABLE_HOST (as shipped)"
cp "$T/station.env.good" "$T/station.env"
refused "not-a-time" "DRAWS_NOW is not" "a malformed DRAWS_NOW"

# The keying path: the real clock, and DRAWS_NOW ignored. Stops before PTT.
: > "$T/burst.wav"
key() { local rc=0; out="$("$TXWAV" "$T/burst.wav" 2>&1)" || rc=$?; echo "$rc"; }
stale="$(date -u -d '-61 min' +%Y-%m-%dT%H:%M:%SZ)"
write "${stale%%T*}" "$stale"
rc="$(key)"; [[ $rc == 3 ]] || fail "keying path, 61 min old: rc=$rc"
pass "keying path refuses a file 61 min old on the real clock (exit 3)"
old="$(date -u -d '-1 day' +%Y-%m-%dT%H:%M:%SZ)"
write "${old%%T*}" "$old"
rc="$(DRAWS_NOW="$old" key)"; [[ $rc == 3 ]] || fail "keying path honoured DRAWS_NOW: rc=$rc"
pass "keying path ignores DRAWS_NOW (a day-old file, DRAWS_NOW set to its time: exit 3)"
rm -f "$F"
rc="$(key)"; [[ $rc == 3 ]] || fail "keying path, missing: rc=$rc"
pass "keying path refuses with no file (exit 3)"
[[ ! -e "$T/ptt.log" ]] || fail "PTT was called: $(cat "$T/ptt.log")"
pass "PTT never called"

# draws-ptt: on runs the same check on the real clock; off never checks.
# A fake pinctrl, first on PATH, logs instead of driving a GPIO.
mkdir -p "$T/fakebin"
printf '#!/bin/bash\necho "$*" >> "%s/pinctrl.log"\n' "$T" > "$T/fakebin/pinctrl"
chmod +x "$T/fakebin/pinctrl"
export PATH="$T/fakebin:$PATH"
[[ "$(command -v pinctrl)" == "$T/fakebin/pinctrl" ]] || fail "the fake pinctrl is not the one on PATH"
PL="$T/pinctrl.log"
# ptt ARG: run draws-ptt for real (not dry), with only the fake pinctrl to drive.
ptt() { local rc=0; DRAWS_DRY_RUN=0 "$PTT_BIN" "$@" >/dev/null 2>"$T/ptt.err" || rc=$?; echo "$rc"; }
asserted() { [[ -e "$PL" ]] && grep -q "op dh" "$PL"; }
PIN="$(grep '^PTT_GPIO_LEFT=' "$T/station.env" | cut -d= -f2)"

rm -f "$F" "$PL"
rc="$(ptt on)"; [[ $rc == 3 ]] || fail "ptt on, missing: rc=$rc"
! asserted || fail "ptt on, missing: PTT asserted"
grep -q "keying is off" "$T/ptt.err" || fail "ptt on, missing: no reason: $(cat "$T/ptt.err")"
pass "draws-ptt on refuses with no file (exit 3), PTT never asserted"
: > "$F"; chmod 0644 "$F"
rc="$(ptt on)"; [[ $rc == 3 ]] || fail "ptt on, touched: rc=$rc"
! asserted || fail "ptt on, touched: PTT asserted"
pass "draws-ptt on refuses a touched file (exit 3), PTT never asserted"
write "${stale%%T*}" "$stale"
rc="$(ptt on)"; [[ $rc == 3 ]] || fail "ptt on, 61 min old: rc=$rc"
! asserted || fail "ptt on, 61 min old: PTT asserted"
# Within an hour after 00:00 UTC the stale file is yesterday's too: either reason.
grep -q -E "61 min old|not today" "$T/ptt.err" || fail "ptt on, 61 min: reason not shown: $(cat "$T/ptt.err")"
pass "draws-ptt on refuses a file 61 min old (exit 3, reason shown), PTT never asserted"
write "${old%%T*}" "$old"
rc="$(DRAWS_NOW="$old" ptt on)"; [[ $rc == 3 ]] || fail "ptt on honoured DRAWS_NOW: rc=$rc"
! asserted || fail "ptt on with DRAWS_NOW: PTT asserted"
pass "draws-ptt on ignores DRAWS_NOW (a day-old file, DRAWS_NOW set to its time: exit 3)"
mkdir -p "$T/lone"; cp "$PTT_BIN" "$T/lone/draws-ptt"
now="$(date -u +%Y-%m-%dT%H:%M:%SZ)"; write "${now%%T*}" "$now"
rc=0; DRAWS_DRY_RUN=0 "$T/lone/draws-ptt" on >/dev/null 2>&1 || rc=$?
[[ $rc == 3 ]] || fail "ptt on without draws-txwav beside it: rc=$rc"
! asserted || fail "ptt on without draws-txwav: PTT asserted"
pass "draws-ptt on refuses when draws-txwav (the check) is not beside it, even with a good file"
rc="$(ptt off)"; [[ $rc == 0 ]] || fail "ptt off with a good file: rc=$rc"
rm -f "$F"
rc="$(ptt off)"; [[ $rc == 0 ]] || fail "ptt off, missing: rc=$rc"
write "${stale%%T*}" "$stale"
rc="$(ptt off)"; [[ $rc == 0 ]] || fail "ptt off, stale: rc=$rc"
sed -i "s|^TX_ENABLE_RADIO=.*|TX_ENABLE_RADIO=|" "$T/station.env"
rc="$(ptt off)"; [[ $rc == 0 ]] || fail "ptt off, blank radio: rc=$rc"
cp "$T/station.env.good" "$T/station.env"
[[ "$(grep -c "^set $PIN op dl$" "$PL")" == 4 ]] || fail "ptt off did not drive the pin low 4 times: $(cat "$PL")"
! asserted || fail "PTT asserted during the off cases"
pass "draws-ptt off always works (good, missing, stale, blank TX_ENABLE_RADIO): pin low, never high"
rm -f "$PL"
write "${now%%T*}" "$now"
rc="$(ptt on)"; [[ $rc == 0 ]] || fail "ptt on, fresh: rc=$rc $(cat "$T/ptt.err")"
[[ "$(cat "$PL")" == "set $PIN op dh" ]] || fail "ptt on, fresh: pinctrl log: $(cat "$PL")"
rm -f "$F"
pass "draws-ptt on with a fresh file asserts the fake pin (the gate passes what it should)"

echo "$n_ok ok, 0 FAIL"
