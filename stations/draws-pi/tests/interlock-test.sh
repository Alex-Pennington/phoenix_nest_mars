#!/bin/bash
# The dummy-load interlock in draws-txwav (gale-key's check_interlock rules).
# Drives `draws-txwav --check` with a fake clock (DRAWS_NOW) and made-up
# interlock files, and draws-txwav's keying path with stale files on the real
# clock. Nothing keys: --check opens no audio and no PTT, and every keying-path
# case here is refused before PTT, through a fake draws-ptt that fails the test
# if it is ever called. Set TMPDIR first: every scratch file goes under it.
# INTERLOCK_TEST_TXWAV runs another copy of draws-txwav (the mutation check).
# Needs bash, python3, date (GNU).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TXWAV="${INTERLOCK_TEST_TXWAV:-$HERE/bin/draws-txwav}"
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

echo "$n_ok ok, 0 FAIL"
