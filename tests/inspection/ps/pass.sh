#!/bin/sh
# Test --ps for live runs and historical run selectors (--run-id, --last, --last-executed, --history)

set -eu

WAKE="${1:+$1/wake}"
WAKE="${WAKE:-wake}"

ready_file="/tmp/wake-ps-ready-$$"
RM_ARTIFACTS=".wake/locks/* $ready_file ok.txt second.txt done.txt"
cleanup() {
  if [ -n "${WAKE_PID:-}" ]; then
    kill -9 "$WAKE_PID" 2>/dev/null || true
    wait "$WAKE_PID" 2>/dev/null || true
  fi
  rm -rf $RM_ARTIFACTS
}
trap cleanup EXIT
rm -rf wake.db* wake.log .wake .build
cleanup

# Run 1: single successful job
"${WAKE}" -x 'buildSuccess Unit' >/dev/null

# Bare --ps must remain live-runs only
OUTPUT=$("${WAKE}" --ps)
echo "$OUTPUT" | grep -q "No runs currently in progress." || {
  echo "FAIL: bare --ps should only show live runs"
  echo "$OUTPUT"
  exit 1
}

# --history should display Run 1
OUTPUT=$("${WAKE}" --history)
echo "$OUTPUT" | grep -qE '^Run 1[[:space:]]+.*buildSuccess' || {
  echo "FAIL: expected Run 1 in --history"
  echo "$OUTPUT"
  exit 1
}

# --ps --last-executed shows Run 1 and make-ok [ok]
OUTPUT=$("${WAKE}" --ps --last-executed)
echo "$OUTPUT" | grep -qE '^Run 1 \[[0-9]+s\]:.*buildSuccess' || {
  echo "FAIL: expected Run 1 header in --ps --last-executed"
  echo "$OUTPUT"
  exit 1
}
echo "$OUTPUT" | grep -qE '\[ok\].*make-ok' || {
  echo "FAIL: expected make-ok [ok] in --ps --last-executed"
  echo "$OUTPUT"
  exit 1
}

# --ps --run-id 1 matches Run 1
OUTPUT=$("${WAKE}" --ps --run-id 1)
echo "$OUTPUT" | grep -qE '\[ok\].*make-ok' || {
  echo "FAIL: expected make-ok [ok] in --ps --run-id 1"
  echo "$OUTPUT"
  exit 1
}

# --run-id 1 also works with general DB inspection (--simple)
OUTPUT=$("${WAKE}" --run-id 1 --simple)
echo "$OUTPUT" | grep -q "make-ok" || {
  echo "FAIL: expected make-ok in --run-id 1 --simple"
  echo "$OUTPUT"
  exit 1
}

# Run 2: reuses make-ok (cached) and executes make-second
"${WAKE}" -x 'buildCachedAndNew Unit' >/dev/null

# --ps --last-executed shows only make-second (not cached make-ok)
OUTPUT=$("${WAKE}" --ps --last-executed)
echo "$OUTPUT" | grep -qE '\[ok\].*make-second' || {
  echo "FAIL: expected make-second [ok] in --ps --last-executed"
  echo "$OUTPUT"
  exit 1
}
if echo "$OUTPUT" | grep -q "make-ok"; then
  echo "FAIL: --ps --last-executed should not show cached make-ok"
  echo "$OUTPUT"
  exit 1
fi

# --ps --last shows both make-second [ok] and make-ok [cached]
OUTPUT=$("${WAKE}" --ps --last)
echo "$OUTPUT" | grep -qE '\[ok\].*make-second' || {
  echo "FAIL: expected make-second [ok] in --ps --last"
  echo "$OUTPUT"
  exit 1
}
echo "$OUTPUT" | grep -qE '\[cached\].*make-ok' || {
  echo "FAIL: expected make-ok [cached] in --ps --last"
  echo "$OUTPUT"
  exit 1
}

# Run 3: failing job (exit 7)
"${WAKE}" -x 'buildFail Unit' >/dev/null

OUTPUT=$("${WAKE}" --ps --last-executed)
echo "$OUTPUT" | grep -qE '\[exit 7\].*make-fail' || {
  echo "FAIL: expected make-fail [exit 7] in --ps --last-executed"
  echo "$OUTPUT"
  exit 1
}

# --ps --history shows all runs (1, 2, 3)
OUTPUT=$("${WAKE}" --ps --history)
echo "$OUTPUT" | grep -qE '^Run 1 ' || { echo "FAIL: missing Run 1 in --ps --history"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '^Run 2 ' || { echo "FAIL: missing Run 2 in --ps --history"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '^Run 3 ' || { echo "FAIL: missing Run 3 in --ps --history"; echo "$OUTPUT"; exit 1; }

# --ps --history --failed only shows Run 3
OUTPUT=$("${WAKE}" --ps --history --failed)
echo "$OUTPUT" | grep -qE '\[exit 7\].*make-fail' || {
  echo "FAIL: expected make-fail in --ps --history --failed"
  echo "$OUTPUT"
  exit 1
}
if echo "$OUTPUT" | grep -qE '^Run [12] '; then
  echo "FAIL: --ps --history --failed should skip runs without failed jobs"
  echo "$OUTPUT"
  exit 1
fi

# Run 4: live run with one finished job (step-done) and one running job (step-live)
PS_LIVE_READY="$ready_file" "${WAKE}" -x 'longRunningBuild Unit' >/dev/null &
WAKE_PID=$!

for _ in $(seq 1 100); do
  [ -f "$ready_file" ] && break
  sleep 0.1
done
[ -f "$ready_file" ] || { echo "FAIL: longRunningBuild did not start"; exit 1; }

# Bare --ps shows only active step-live in Run 4 (not finished step-done, not Runs 1-3)
OUTPUT=$("${WAKE}" --ps)
echo "$OUTPUT" | grep -qE '^Run 4:' || { echo "FAIL: expected Run 4 in bare --ps"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -q "step-live" || { echo "FAIL: expected step-live in bare --ps"; echo "$OUTPUT"; exit 1; }
if echo "$OUTPUT" | grep -q "step-done"; then
  echo "FAIL: bare --ps should not show finished step-done"
  echo "$OUTPUT"
  exit 1
fi
if echo "$OUTPUT" | grep -qE '^Run [123]'; then
  echo "FAIL: bare --ps should not show historical runs"
  echo "$OUTPUT"
  exit 1
fi

# --ps --run-id 4 shows both running step-live and finished step-done
OUTPUT=$("${WAKE}" --ps --run-id 4)
echo "$OUTPUT" | grep -qE '^Run 4 \[running\]:' || { echo "FAIL: expected Run 4 [running]"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[running\].*step-live' || { echo "FAIL: expected step-live [running]"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[ok\].*step-done' || { echo "FAIL: expected step-done [ok]"; echo "$OUTPUT"; exit 1; }

# Crash Run 4 and check canceled state
kill -9 "$WAKE_PID" 2>/dev/null || true
wait "$WAKE_PID" 2>/dev/null || true
unset WAKE_PID

OUTPUT=$("${WAKE}" --ps --run-id 4)
echo "$OUTPUT" | grep -qE '^Run 4 \[crashed\]:' || { echo "FAIL: expected Run 4 [crashed]"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[canceled\].*step-live' || { echo "FAIL: expected step-live [canceled]"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[ok\].*step-done' || { echo "FAIL: expected step-done [ok]"; echo "$OUTPUT"; exit 1; }

# Non-existent run ID fails with error
if "${WAKE}" --ps --run-id 999 >/dev/null 2>&1; then
  echo "FAIL: expected --ps --run-id 999 to fail"
  exit 1
fi

echo "All --ps tests passed"
