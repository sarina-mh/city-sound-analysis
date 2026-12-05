#!/bin/sh
# End-to-end tests of the whole program: process handling, files and failures.
# (Numerical correctness against the reference is tested in test_pipeline.py.)
# Every run is wrapped in `timeout` to catch hangs. Runs in a scratch directory.
BIN=$(pwd)/os_project2
WORK=$(mktemp -d /tmp/os2_e2e.XXXXXX)
trap 'rm -rf "$WORK"' EXIT
cd "$WORK" || exit 1
fail=0

bad() { echo "FAIL: $*"; fail=1; }

# run_ok <name> <input-file> [args...]  -> expects exit 0
run() { timeout 30 "$BIN" "$@" >stdout.txt 2>stderr.txt; echo $?; }
no_leftovers() { [ -z "$(ls -A | grep -E '^\.output\.txt\.tmp')" ]; }

# ---- 1. empty and blank-only input -> empty output, exit 0
: > empty.txt
rm -f output.txt
[ "$(run empty.txt)" = 0 ] || bad "empty input should succeed"
[ -f output.txt ] && [ ! -s output.txt ] || bad "empty input must give an empty output.txt"
printf '\n  \n\t\n\n' > blank.txt
rm -f output.txt
[ "$(run blank.txt)" = 0 ] || bad "blank-only input should succeed"
[ -f output.txt ] && [ ! -s output.txt ] || bad "blank-only input must give an empty output.txt"
no_leftovers || bad "temp file left behind (empty input)"

# ---- 2. small rows (no full window) -> one ROW record each, zero chunks
printf '1 2 3\n\n4 5\n  -0.5\t1.2e-3  \n' > small.txt
rm -f output.txt
[ "$(run small.txt)" = 0 ] || bad "small rows should succeed"
printf 'ROW 0 0\nROW 1 0\nROW 2 0\n' > expected.txt
cmp -s output.txt expected.txt || bad "small rows: wrong output"
[ ! -s stdout.txt ] || bad "nothing may be written to stdout"
no_leftovers || bad "temp file left behind (small rows)"

# ---- 3. rows of many lengths incl. outlier thresholds; no input sequence gaps
python3 - <<'PY'
import random
random.seed(1)
with open("lengths.txt", "w") as f:
    for n in (1, 49, 50, 51, 100, 101, 1000, 44099):
        f.write(" ".join(repr(random.uniform(-1000, 1000)) for _ in range(n)) + "\n")
        if n == 51: f.write("\n")
PY
rm -f output.txt
[ "$(run lengths.txt)" = 0 ] || bad "varied lengths should succeed (large rows through 3 stages)"
printf 'ROW 0 0\nROW 1 0\nROW 2 0\nROW 3 0\nROW 4 0\nROW 5 0\nROW 6 0\nROW 7 0\n' > expected.txt
cmp -s output.txt expected.txt || bad "varied lengths: wrong output"

# ---- 4. the input file name/path is arbitrary, output goes to the current directory
mkdir -p sub/dir
cp small.txt "sub/dir/my data.txt"
rm -f output.txt
[ "$(run "sub/dir/my data.txt")" = 0 ] || bad "path with spaces / subdirectory"
[ -f output.txt ] && [ ! -f sub/dir/output.txt ] || bad "output.txt must be in the current directory"
rm -f output.txt
[ "$(run "$WORK/small.txt" 4 2)" = 0 ] || bad "absolute path + W + C arguments"

# ---- 5. bad input: non-zero exit, error mentions the physical line, no output, no temp file
printf '1 2\n\n3 abc\n' > badtoken.txt
rm -f output.txt
[ "$(run badtoken.txt)" != 0 ] || bad "invalid token must fail"
grep -q 'line 3' stderr.txt || bad "error message must name line 3"
[ ! -e output.txt ] || bad "failed run must not create output.txt"
no_leftovers || bad "failed run left a temp file"

for spec in "NaN" "Infinity" "1e101" "-1e101" "1e400" "0x10" "1e" "--1"; do
    printf '1 2\n%s\n' "$spec" > bad.txt
    [ "$(run bad.txt)" != 0 ] || bad "token '$spec' must fail"
    grep -q 'line 2' stderr.txt || bad "token '$spec': error must name line 2"
done

python3 -c "print(' '.join(['1']*100001))" > toolong.txt
[ "$(run toolong.txt)" != 0 ] || bad "row with 100001 numbers must fail"

# ---- 6. missing / unreadable input
rm -f output.txt
[ "$(run /no/such/file.txt)" != 0 ] || bad "missing file must fail"
[ ! -e output.txt ] || bad "missing file must not create output.txt"
[ "$(run "$WORK")" != 0 ] || bad "a directory as input must fail"

# ---- 7. an older output.txt survives failures and is replaced on success
printf 'OLD CONTENT\n' > output.txt
[ "$(run badtoken.txt)" != 0 ] || bad "should fail"
[ "$(cat output.txt)" = "OLD CONTENT" ] || bad "old output.txt was modified by a failed run"
no_leftovers || bad "temp file left behind after failure with old output"
[ "$(run small.txt)" = 0 ] || bad "should succeed"
printf 'ROW 0 0\nROW 1 0\nROW 2 0\n' > expected.txt
cmp -s output.txt expected.txt || bad "old output.txt was not replaced on success"

# ---- 8. rows with full windows: the example from the project text (W=4, C=2)
printf 'KEEP\n' > output.txt
printf '1 2 3\n5 5 5 5 5 5 5 5\n' > win.txt
[ "$(run win.txt 4 2)" = 0 ] || bad "window example should succeed"
printf 'ROW 0 0\nROW 1 2\nCHUNK 0 0.000000 0.000000 0.000000 0.000000\nCHUNK 1 0.000000 0.000000 0.000000 0.000000\n' > expected.txt
cmp -s output.txt expected.txt || bad "window example: wrong output"
no_leftovers || bad "temp file left behind (windows)"
# a failure AFTER windows were already processed must still leave the old output alone
printf 'KEEP\n' > output.txt
printf '1 2 3 4 5 6 7 8\n9 9 9 9 9 9 9 9\n1 2 x\n' > win_bad.txt
[ "$(run win_bad.txt 4 3)" != 0 ] || bad "bad token after window rows must fail"
grep -q 'line 3' stderr.txt || bad "window run: error must name line 3"
[ "$(cat output.txt)" = "KEEP" ] || bad "output.txt damaged by failed run with windows"
no_leftovers || bad "temp file left behind after failed run with windows"

# ---- 9. no zombie / leftover processes after any of the runs above
sleep 0.2
if pgrep -x os_project2 >/dev/null 2>&1; then bad "leftover os_project2 processes"; fi

# ---- 10. spec example: first input from the project text (W=4 would need windows) -> only rows
printf '1 2 3\n5 5 5 5 5 5 5 5\n' > spec.txt
rm -f output.txt
[ "$(run spec.txt)" = 0 ] || bad "default W: rows shorter than 44100"
printf 'ROW 0 0\nROW 1 0\n' > expected.txt
cmp -s output.txt expected.txt || bad "spec example with default W"

[ $fail -eq 0 ] && echo "e2e tests: ok"
exit $fail
