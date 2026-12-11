#!/bin/sh
# Test --history output format and historical job queries (-v, --run-id, --last, --last-executed, filters)

set -eu

WAKE="${1:+$1/wake}"
WAKE="${WAKE:-wake}"

RM_ARTIFACTS=".wake/locks/* .started ok.txt second.txt"
cleanup() {
  if [ -n "${WAKE_PID:-}" ]; then
    kill -9 $WAKE_PID 2>/dev/null || true
    wait $WAKE_PID 2>/dev/null || true
  fi
  rm -rf $RM_ARTIFACTS
}
trap cleanup EXIT
rm -rf wake.db* wake.log .wake .build
cleanup

# Run 1: A quick completed build with no jobs
"${WAKE}" -x 'True'

# Verify completed run shows column headers, Run ID, status, and duration
OUTPUT=$("${WAKE}" --history)
echo "$OUTPUT" | grep -qE '^RUN[[:space:]]+START[[:space:]]+END[[:space:]]+STATUS[[:space:]]+DURATION[[:space:]]+COMMAND$' || {
  echo "FAIL: expected column headers in --history"
  echo "$OUTPUT"
  exit 1
}
if echo "$OUTPUT" | grep -qE '^1[[:space:]]+.*\[done\][[:space:]]+[0-9]+s[[:space:]]+.*True'; then
  echo "PASS: completed run shows Run ID, status, and duration"
else
  echo "FAIL: expected completed run with Run ID, status, and duration"
  echo "$OUTPUT"
  exit 1
fi

# Run 2: single successful job
"${WAKE}" -x 'buildSuccess Unit' >/dev/null

# Bare --ps must remain live-runs only
OUTPUT=$("${WAKE}" --ps)
echo "$OUTPUT" | grep -q "No runs currently in progress." || {
  echo "FAIL: bare --ps should only show live runs"
  echo "$OUTPUT"
  exit 1
}

# --history --last-executed shows Run 2 and make-ok [ok]
OUTPUT=$("${WAKE}" --history --last-executed)
echo "$OUTPUT" | grep -qE '^Run 2 \[[0-9]+s\]:.*buildSuccess' || {
  echo "FAIL: expected Run 2 header in --history --last-executed"
  echo "$OUTPUT"
  exit 1
}
echo "$OUTPUT" | grep -qE '\[ok\].*make-ok' || {
  echo "FAIL: expected make-ok [ok] in --history --last-executed"
  echo "$OUTPUT"
  exit 1
}

# --history --run-id 2 matches Run 2
OUTPUT=$("${WAKE}" --history --run-id 2)
echo "$OUTPUT" | grep -qE '\[ok\].*make-ok' || {
  echo "FAIL: expected make-ok [ok] in --history --run-id 2"
  echo "$OUTPUT"
  exit 1
}

# --run-id 2 also works with general DB inspection (--simple)
OUTPUT=$("${WAKE}" --run-id 2 --simple)
echo "$OUTPUT" | grep -q "make-ok" || {
  echo "FAIL: expected make-ok in --run-id 2 --simple"
  echo "$OUTPUT"
  exit 1
}

# Run 3: reuses make-ok (cached) and executes make-second
"${WAKE}" -x 'buildCachedAndNew Unit' >/dev/null

# --history --last-executed shows only make-second (not cached make-ok)
OUTPUT=$("${WAKE}" --history --last-executed)
echo "$OUTPUT" | grep -qE '\[ok\].*make-second' || {
  echo "FAIL: expected make-second [ok] in --history --last-executed"
  echo "$OUTPUT"
  exit 1
}
if echo "$OUTPUT" | grep -q "make-ok"; then
  echo "FAIL: --history --last-executed should not show cached make-ok"
  echo "$OUTPUT"
  exit 1
fi

# --history --last omits cached make-ok unless --cached is passed
OUTPUT=$("${WAKE}" --history --last)
echo "$OUTPUT" | grep -qE '\[ok\].*make-second' || {
  echo "FAIL: expected make-second [ok] in --history --last"
  echo "$OUTPUT"
  exit 1
}
if echo "$OUTPUT" | grep -q "make-ok"; then
  echo "FAIL: --history --last should omit cached make-ok without --cached"
  echo "$OUTPUT"
  exit 1
fi

# --history --last --cached shows both make-second [ok] and make-ok [cached]
OUTPUT=$("${WAKE}" --history --last --cached)
echo "$OUTPUT" | grep -qE '\[ok\].*make-second' || {
  echo "FAIL: expected make-second [ok] in --history --last --cached"
  echo "$OUTPUT"
  exit 1
}
echo "$OUTPUT" | grep -qE '\[cached\].*make-ok' || {
  echo "FAIL: expected make-ok [cached] in --history --last --cached"
  echo "$OUTPUT"
  exit 1
}

# --history --run-id 3 omits cached make-ok unless --cached is passed
OUTPUT=$("${WAKE}" --history --run-id 3)
echo "$OUTPUT" | grep -qE '\[ok\].*make-second' || {
  echo "FAIL: expected make-second [ok] in --history --run-id 3"
  echo "$OUTPUT"
  exit 1
}
if echo "$OUTPUT" | grep -q "make-ok"; then
  echo "FAIL: --history --run-id 3 should omit cached make-ok without --cached"
  echo "$OUTPUT"
  exit 1
fi

# --history --run-id 3 --cached includes cached make-ok
OUTPUT=$("${WAKE}" --history --run-id 3 --cached)
echo "$OUTPUT" | grep -qE '\[ok\].*make-second' || {
  echo "FAIL: expected make-second [ok] in --history --run-id 3 --cached"
  echo "$OUTPUT"
  exit 1
}
echo "$OUTPUT" | grep -qE '\[cached\].*make-ok' || {
  echo "FAIL: expected make-ok [cached] in --history --run-id 3 --cached"
  echo "$OUTPUT"
  exit 1
}

# --history --cached shows all runs including cached hits under Run 3
OUTPUT=$("${WAKE}" --history --cached)
echo "$OUTPUT" | grep -qE '\[cached\].*make-ok' || {
  echo "FAIL: expected make-ok [cached] in --history --cached"
  echo "$OUTPUT"
  exit 1
}

# Run 4: failing job (exit 7)
"${WAKE}" -x 'buildFail Unit' >/dev/null

OUTPUT=$("${WAKE}" --history --last-executed)
echo "$OUTPUT" | grep -qE '\[exit 7\].*make-fail' || {
  echo "FAIL: expected make-fail [exit 7] in --history --last-executed"
  echo "$OUTPUT"
  exit 1
}

# --history -v shows all runs (1-4) with executed jobs
OUTPUT=$("${WAKE}" --history -v)
echo "$OUTPUT" | grep -qE '^Run 1 ' || { echo "FAIL: missing Run 1 in --history -v"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '^Run 2 ' || { echo "FAIL: missing Run 2 in --history -v"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '^Run 3 ' || { echo "FAIL: missing Run 3 in --history -v"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '^Run 4 ' || { echo "FAIL: missing Run 4 in --history -v"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[ok\].*make-ok' || { echo "FAIL: missing make-ok in --history -v"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[exit 7\].*make-fail' || { echo "FAIL: missing make-fail in --history -v"; echo "$OUTPUT"; exit 1; }

# --history --failed only shows Run 4
OUTPUT=$("${WAKE}" --history --failed)
echo "$OUTPUT" | grep -qE '\[exit 7\].*make-fail' || {
  echo "FAIL: expected make-fail in --history --failed"
  echo "$OUTPUT"
  exit 1
}
if echo "$OUTPUT" | grep -qE '^Run [123] '; then
  echo "FAIL: --history --failed should skip runs without failed jobs"
  echo "$OUTPUT"
  exit 1
fi

# Run 5: Start a long-running build (finishes signal-started, then sleeps in sleep-forever)
"${WAKE}" -x 'longRunningBuild Unit' >/dev/null &
WAKE_PID=$!

# Wait for signal-started to finish and sleep-forever to be active
for _ in $(seq 1 100); do
  if [ -f .started ] && "${WAKE}" --ps | grep -q "sleep-forever"; then
    break
  fi
  sleep 0.1
done
[ -f .started ] || { echo "FAIL: longRunningBuild did not start"; exit 1; }

# Verify running build shows [running] in bare --history
OUTPUT=$("${WAKE}" --history)
if echo "$OUTPUT" | grep -qE '^5[[:space:]]+.*\.\.\.[[:space:]]+\[running\][[:space:]]+-[[:space:]]+.*longRunningBuild'; then
  echo "PASS: running build shows [running]"
else
  echo "FAIL: expected running build marker"
  echo "$OUTPUT"
  exit 1
fi

# Bare --ps shows only active sleep-forever in Run 5 (not finished signal-started, not Runs 1-4)
OUTPUT=$("${WAKE}" --ps)
echo "$OUTPUT" | grep -qE '^Run 5:' || { echo "FAIL: expected Run 5 in bare --ps"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -q "sleep-forever" || { echo "FAIL: expected sleep-forever in bare --ps"; echo "$OUTPUT"; exit 1; }
if echo "$OUTPUT" | grep -q "signal-started"; then
  echo "FAIL: bare --ps should not show finished signal-started"
  echo "$OUTPUT"
  exit 1
fi
if echo "$OUTPUT" | grep -qE '^Run [1234]'; then
  echo "FAIL: bare --ps should not show historical runs"
  echo "$OUTPUT"
  exit 1
fi

# --history --run-id 5 shows ONLY already-completed signal-started (not in-flight sleep-forever)
OUTPUT=$("${WAKE}" --history --run-id 5)
echo "$OUTPUT" | grep -qE '^Run 5 \[running\]:' || { echo "FAIL: expected Run 5 [running]"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[ok\].*signal-started' || { echo "FAIL: expected signal-started [ok]"; echo "$OUTPUT"; exit 1; }
if echo "$OUTPUT" | grep -q "sleep-forever"; then
  echo "FAIL: --history --run-id 5 should not show in-flight sleep-forever"
  echo "$OUTPUT"
  exit 1
fi

# Kill the build (simulate crash)
kill -9 $WAKE_PID 2>/dev/null || true
wait $WAKE_PID 2>/dev/null || true
unset WAKE_PID

# Ensure --history can detect run liveness when only read-only.
chmod -w .wake/locks/*

OUTPUT=$("${WAKE}" --history)
if echo "$OUTPUT" | grep -qE '^5[[:space:]]+.*\?\?\?[[:space:]]+\[crashed\][[:space:]]+-[[:space:]]+.*longRunningBuild'; then
  echo "PASS: crashed build shows [crashed]"
else
  echo "FAIL: expected crashed build marker"
  echo "$OUTPUT"
  exit 1
fi

# --history --run-id 5 on crashed run shows both finished signal-started and canceled sleep-forever
OUTPUT=$("${WAKE}" --history --run-id 5)
echo "$OUTPUT" | grep -qE '^Run 5 \[crashed\]:' || { echo "FAIL: expected Run 5 [crashed]"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[ok\].*signal-started' || { echo "FAIL: expected signal-started [ok]"; echo "$OUTPUT"; exit 1; }
echo "$OUTPUT" | grep -qE '\[canceled\].*sleep-forever' || { echo "FAIL: expected sleep-forever [canceled]"; echo "$OUTPUT"; exit 1; }

# --history --canceled only shows Run 5's canceled job
OUTPUT=$("${WAKE}" --history --canceled)
echo "$OUTPUT" | grep -qE '\[canceled\].*sleep-forever' || { echo "FAIL: expected sleep-forever in --history --canceled"; echo "$OUTPUT"; exit 1; }
if echo "$OUTPUT" | grep -qE '^Run [1234] '; then
  echo "FAIL: --history --canceled should skip runs without canceled jobs"
  echo "$OUTPUT"
  exit 1
fi

# Error cases
if "${WAKE}" --history --run-id 999 >/dev/null 2>&1; then
  echo "FAIL: expected --history --run-id 999 to fail"
  exit 1
fi
if "${WAKE}" --history --active >/dev/null 2>&1; then
  echo "FAIL: expected --history --active to fail"
  exit 1
fi
if "${WAKE}" --ps --history >/dev/null 2>&1; then
  echo "FAIL: expected --ps --history to fail"
  exit 1
fi
if "${WAKE}" --ps --run-id 2 >/dev/null 2>&1; then
  echo "FAIL: expected --ps --run-id 2 to fail"
  exit 1
fi
if "${WAKE}" --cached >/dev/null 2>&1; then
  echo "FAIL: expected bare --cached to fail"
  exit 1
fi
if "${WAKE}" --history --last-executed --cached >/dev/null 2>&1; then
  echo "FAIL: expected --history --last-executed --cached to fail"
  exit 1
fi
if "${WAKE}" --ps --last >/dev/null 2>&1; then
  echo "FAIL: expected --ps --last to fail"
  exit 1
fi

echo "All history tests passed"
