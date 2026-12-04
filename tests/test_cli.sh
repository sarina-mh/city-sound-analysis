#!/bin/sh
# CLI tests. While the program is unfinished, a valid command line prints
# "TODO" and exits 1; an invalid one prints "error:" and exits 1.
# So we judge by the message, not the exit code.
BIN=./os_project2
fail=0

reject() {   # these command lines must be rejected
    out=$(timeout 5 $BIN "$@" 2>&1 >/dev/null)
    case "$out" in error:*) ;; *) echo "FAIL (should reject): $*"; fail=1 ;; esac
}
accept() {   # these command lines must pass argument parsing
    out=$(timeout 5 $BIN "$@" 2>&1 >/dev/null)
    case "$out" in TODO*) ;; *) echo "FAIL (should accept): $*"; fail=1 ;; esac
}

# wrong number of arguments / bad path
reject
reject in.txt 10 2 junk
reject ""

# bad W
reject in.txt 1
reject in.txt 0
reject in.txt 44101
reject in.txt 5.0
reject in.txt 10abc
reject in.txt +5
reject in.txt -5
reject in.txt " 5"
reject in.txt ""
reject in.txt 1e3
reject in.txt 99999999999999999999999

# bad C
reject in.txt 10 0
reject in.txt 10 5
reject in.txt 10 2x
reject in.txt 10 -1
reject in.txt 10 1.0
reject in.txt 10 ""

# good
accept in.txt
accept in.txt 2
accept in.txt 44100
accept in.txt 10000 2
accept in.txt 4 1
accept in.txt 4 4
accept in.txt 0010 02

[ $fail -eq 0 ] && echo "cli tests: ok"
exit $fail