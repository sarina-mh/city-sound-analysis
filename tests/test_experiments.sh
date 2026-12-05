# Runs the three OS experiments (each under a timeout) and checks that they behave as predicted.
fail=0
for e in exp1_fork_memory exp2_lost_eof exp3_big_reply; do
    out=$(timeout 30 ./experiments/$e 2>&1); rc=$?
    if [ $rc -ne 0 ] || ! printf '%s' "$out" | grep -q '^RESULT:'; then
        echo "FAIL: experiments/$e (exit $rc)"; printf '%s\n' "$out"; fail=1
    fi
done
[ $fail -eq 0 ] && echo "experiments: ok"
exit $fail
