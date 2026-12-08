#!/usr/bin/env bash
#
# mayhem/test.sh — known-answer checks of tio's option and config parsing, run against the normal
# (unsanitized) build/test/src/tio that mayhem/build.sh produced. Upstream ships no test suite.
# exit 0 = pass. PATCH-grade oracle: after an agent patches the source, the grader
# rebuilds (build.sh) then runs this. DELETE this file if the repo has no meaningful tests.
#
# IMPORTANT:
#  * Must assert BEHAVIOR/OUTPUT, not just exit status. The oracle has to check asserted values /
#    golden-output diffs / known-answer results — so a PATCH that "fixes" a bug by making the program
#    exit(0) (or any no-op) FAILS here. Running inputs and checking only "exit 0 / didn't crash" is
#    NOT a functional test (it's trivially reward-hackable) — use the project's real assertion suite.
#  * Do NOT build here — mayhem/build.sh already compiled the test suite (with the project's normal
#    flags). This script only RUNS the pre-built tests and reports counts. If the test runner is
#    missing, that's a build.sh bug — fail loudly rather than silently rebuilding.
#  * REQUIRED OUTPUT — a CTRF (https://ctrf.io) summary so Mayhem/the PATCH grader reads the counts:
#      - writes a CTRF JSON report to ${CTRF_REPORT:-$SRC/ctrf-report.json}, and
#      - prints a one-line `CTRF {...}` marker to stdout (same JSON, compact).
#    Only `results.summary` (with tests/passed/failed/pending/skipped/other) is required.
#    Use the emit_ctrf helper below; it computes tests = passed+failed+skipped and sets the exit
#    code (0 iff failed==0). Map your framework's output to passed/failed/skipped.
set -uo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${MAYHEM_JOBS:=$(nproc)}"   # build parallelism; env-overridable, falls back to nproc (use -j"$MAYHEM_JOBS")
cd "$SRC"

# emit_ctrf <tool> <passed> <failed> [skipped] [pending] [other]
# Writes a CTRF report (file + stdout `CTRF {...}` marker) and returns non-zero iff failed>0.
emit_ctrf() {
  local tool="$1" passed="$2" failed="$3" skipped="${4:-0}" pending="${5:-0}" other="${6:-0}"
  local tests=$(( passed + failed + skipped + pending + other ))
  cat > "${CTRF_REPORT:-$SRC/ctrf-report.json}" <<JSON
{
  "results": {
    "tool": { "name": "$tool" },
    "summary": {
      "tests": $tests,
      "passed": $passed,
      "failed": $failed,
      "pending": $pending,
      "skipped": $skipped,
      "other": $other
    }
  }
}
JSON
  printf 'CTRF {"results":{"tool":{"name":"%s"},"summary":{"tests":%d,"passed":%d,"failed":%d,"pending":%d,"skipped":%d,"other":%d}}}\n' \
    "$tool" "$tests" "$passed" "$failed" "$pending" "$skipped" "$other"
  [ "$failed" -eq 0 ]
}


TIO="$SRC/build/test/src/tio"
if [ ! -x "$TIO" ]; then
  echo "missing $TIO — run mayhem/build.sh first" >&2
  emit_ctrf "tio-kat" 0 1 0
  exit 1
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/tio-test.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/home/.config/tio"
CFG="$WORK/home/.config/tio/config"

passed=0 failed=0
# check <name> <expected substring> <expected exit: 0|nonzero> -- <command...>
check() {
  local name="$1" want="$2" rcwant="$3"; shift 4
  local out rc
  out="$(env -u XDG_CONFIG_HOME -u NO_COLOR HOME="$WORK/home" "$@" </dev/null 2>&1)"; rc=$?
  local ok=1
  case "$out" in *"$want"*) ;; *) ok=0 ;; esac
  if [ "$rcwant" = 0 ] && [ "$rc" -ne 0 ]; then ok=0; fi
  if [ "$rcwant" = nonzero ] && [ "$rc" -eq 0 ]; then ok=0; fi
  if [ "$ok" = 1 ]; then
    passed=$((passed + 1)); echo "PASS $name"
  else
    failed=$((failed + 1)); echo "FAIL $name (rc=$rc, wanted '$want')"; printf '%s\n' "$out" | tail -5
  fi
}

check help          'Usage: tio [<options>]'               0       -- "$TIO" --help
check bad-baudrate  "Invalid baudrate 'abc'"               nonzero -- "$TIO" -b abc /dev/null
check bad-mapping   'Unknown mapping flag XYZ'             nonzero -- "$TIO" -m XYZ /dev/null
check not-a-tty     'Not a tty device'                     nonzero -- "$TIO" --no-reconnect /dev/null

# Config file: [include] preprocessing + profile listing.
printf '[beta]\ndevice=/dev/ttyS1\n' > "$WORK/home/.config/tio/extra.conf"
printf '[default]\nbaudrate=9600\n[alpha]\ndevice=/dev/ttyS0\n[include extra.conf]\n[mydev]\npattern=^dev-([a-z]+)-([a-z]+)$\ndevice=/dev/%%m1%%m2\n' > "$CFG"
check profiles      'alpha beta mydev'                     0       -- "$TIO" --complete-profiles
# Pattern profile: %m1%m2 must substitute the regex groups -> /dev/null (exists, not a tty) ...
check pattern-hit   'Not a tty device'                     nonzero -- "$TIO" --no-reconnect dev-nu-ll
# ... and a different target substitutes to a path that does not exist.
check pattern-miss  'Could not open tty device (No such file or directory)' nonzero -- "$TIO" --no-reconnect dev-nu-xx
# Invalid value inside a profile is rejected by the config parser.
printf '[bad]\ndevice=/dev/null\ndatabits=9\n' > "$CFG"
check cfg-bad-value 'databits'                             nonzero -- "$TIO" --no-reconnect bad

emit_ctrf "tio-kat" "$passed" "$failed" 0
