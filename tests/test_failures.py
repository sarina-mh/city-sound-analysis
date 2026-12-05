import os
import resource
import shutil
import signal
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from reference import read_rows, reference  # noqa: E402
from test_pipeline import make_text, parse_output  # noqa: E402
import random  # noqa: E402

BIN = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "os_project2"))
OLD = b"OLD OUTPUT\n"
failures = 0
runs = 0
skipped = []


def fail(msg):
    global failures
    failures += 1
    print("FAIL:", msg)


def leftovers():
    """PIDs of live (non-zombie) os_project2 processes, found by scanning /proc."""
    found = []
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        try:
            with open("/proc/%s/stat" % name) as f:
                stat = f.read()
        except OSError:
            continue
        comm = stat[stat.index("(") + 1:stat.rindex(")")]
        state = stat[stat.rindex(")") + 2:].split()[0]
        if comm == "os_project2" and state != "Z":
            found.append(name)
    return found


def run(workdir, args, preexec=None, timeout=30):
    """Runs the program in its own session; kills the whole group on timeout."""
    global runs
    runs += 1
    p = subprocess.Popen([BIN] + args, cwd=workdir, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         preexec_fn=preexec, start_new_session=True)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.communicate()
        return None, b"", b""
    return p.returncode, out, err.decode(errors="replace")


def check_run(label, workdir, rc, err, expected_text, W, loader_ok=True):
    """Common verdict for a run in `workdir` that started with output.txt == OLD."""
    if rc is None:
        fail("%s: HANG (killed after timeout)" % label)
        return "hang"
    if rc < 0:
        fail("%s: killed by signal %d (crash instead of a clean error)" % (label, -rc))
        return "crash"
    if rc == 127 or "error while loading shared libraries" in err:
        skipped.append(label)
        return "env"
    tmp = [f for f in os.listdir(workdir) if f.startswith(".output.txt.tmp")]
    if tmp:
        fail("%s: temporary file left behind: %s" % (label, tmp))
    time.sleep(0.05)
    if leftovers():
        fail("%s: leftover os_project2 processes %s" % (label, leftovers()))
        for pid in leftovers():
            try: os.kill(int(pid), signal.SIGKILL)
            except OSError: pass
    out_path = os.path.join(workdir, "output.txt")
    if rc == 0:
        try:
            got = parse_output(out_path, W)
        except (ValueError, OSError) as e:
            fail("%s: exit 0 but output is invalid: %s" % (label, e))
            return "bad"
        for r, (g, e) in enumerate(zip(got, expected_text)):
            if len(g) != len(e) or any(abs(a - b) > 1e-6 for gc, ec in zip(g, e) for a, b in zip(gc, ec)):
                fail("%s: exit 0 but row %d is wrong" % (label, r))
                return "bad"
        if len(got) != len(expected_text):
            fail("%s: exit 0 but %d rows instead of %d" % (label, len(got), len(expected_text)))
            return "bad"
        return "ok"
    # failure: the previous output.txt must still be there, unchanged
    if os.path.isdir(out_path):
        return "failed"
    try:
        with open(out_path, "rb") as f:
            if f.read() != OLD:
                fail("%s: failed run (exit %d) but output.txt was modified" % (label, rc))
    except OSError:
        fail("%s: failed run but the old output.txt disappeared" % (label))
    if not err.strip():
        fail("%s: failed run (exit %d) printed no error message" % (label, rc))
    return "failed"


def fresh_dir(base):
    d = tempfile.mkdtemp(prefix="case_", dir=base)
    os.chmod(d, 0o777)
    with open(os.path.join(d, "output.txt"), "wb") as f:
        f.write(OLD)
    return d


def main():
    rng = random.Random(7)
    with tempfile.TemporaryDirectory(prefix="os2_fail_") as base:
        os.chmod(base, 0o755)
        inp = os.path.join(base, "input.txt")
        W, C = 4, 4
        with open(inp, "w") as f:
            f.write(make_text(rng, [30, 100, 57, 300, 8], "heavy"))
        os.chmod(inp, 0o644)
        expected = reference(read_rows(inp), W)
        args = [inp, str(W), str(C)]
        is_root = os.geteuid() == 0

        # 1. sanity: the plain run works in this setup
        d = fresh_dir(base)
        rc, _, err = run(d, args)
        if check_run("baseline", d, rc, err, expected, W) != "ok":
            fail("baseline run did not succeed (rc=%s): %s" % (rc, err[:200]))

        # 2. no room for the output: the temporary file hits the file size limit
        for limit in (0, 1, 100, 1000, 5000):
            d = fresh_dir(base)
            def pre(limit=limit):
                resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))
            rc, _, err = run(d, args, pre)
            v = check_run("file size limit %d" % limit, d, rc, err, expected, W)
            if limit <= 1000 and v == "ok":
                fail("file size limit %d: output cannot fit but the run reported success" % limit)

        # 3. output location problems
        d = fresh_dir(base)                      # output.txt is a directory: rename must fail
        os.remove(os.path.join(d, "output.txt"))
        os.mkdir(os.path.join(d, "output.txt"))
        rc, _, err = run(d, args)
        check_run("output.txt is a directory", d, rc, err, expected, W)
        if rc == 0:
            fail("output.txt is a directory: run must fail")
        if not os.path.isdir(os.path.join(d, "output.txt")):
            fail("output.txt directory was destroyed")

        d = fresh_dir(base)                      # working directory removed: temp file cannot be created
        def pre_rmdir(d=d):
            os.chdir(d)
            os.rmdir(d) if False else shutil.rmtree(d)
        rc, _, err = run(base, args, pre_rmdir)
        if rc is None: fail("removed cwd: HANG")
        elif rc < 0: fail("removed cwd: crash by signal %d" % -rc)
        elif rc == 0: fail("removed cwd: run must fail")
        elif "cannot create" not in err: fail("removed cwd: unexpected message: %s" % err[:120])
        time.sleep(0.05)
        if leftovers(): fail("removed cwd: leftover processes")

        # 4. descriptor exhaustion: every limit gives success or a clean failure
        outcomes = {}
        for n in range(4, 40):
            d = fresh_dir(base)
            def pre(n=n):
                resource.setrlimit(resource.RLIMIT_NOFILE, (n, n))
            rc, _, err = run(d, args, pre)
            v = check_run("RLIMIT_NOFILE=%d" % n, d, rc, err, expected, W)
            outcomes[v] = outcomes.get(v, 0) + 1
        print("  descriptor limits 4..39:", outcomes)
        if outcomes.get("failed", 0) == 0:
            fail("descriptor sweep never hit a failure path (test is not effective)")

        # 5. process exhaustion (fork failures in main and in Stage 3) -- needs root to switch user
        if is_root:
            outcomes = {}
            for n in range(1, 14):
                d = fresh_dir(base)
                def pre(n=n):
                    os.setgroups([]); os.setgid(65534); os.setuid(65534)
                    resource.setrlimit(resource.RLIMIT_NPROC, (n, n))
                rc, _, err = run(d, args, pre)
                v = check_run("RLIMIT_NPROC=%d" % n, d, rc, err, expected, W)
                outcomes[v] = outcomes.get(v, 0) + 1
            print("  process limits 1..13:", outcomes)
            if outcomes.get("failed", 0) < 3 or outcomes.get("ok", 0) == 0:
                fail("process sweep did not exercise both failure and success paths")
        else:
            skipped.append("RLIMIT_NPROC sweep (needs root to switch user)")

        # 6. little memory
        outcomes = {}
        for mb in (8, 12, 16, 20, 30, 40, 60, 100, 200):
            d = fresh_dir(base)
            def pre(mb=mb):
                resource.setrlimit(resource.RLIMIT_AS, (mb << 20, mb << 20))
            rc, _, err = run(d, args, pre)
            v = check_run("RLIMIT_AS=%dMB" % mb, d, rc, err, expected, W)
            outcomes[v] = outcomes.get(v, 0) + 1
        print("  memory limits:", outcomes)

        # 7. bigger rows under the same stresses (messages larger than the pipe buffer)
        big = os.path.join(base, "big.txt")
        with open(big, "w") as f:
            f.write(make_text(rng, [100000, 88200], "uniform"))
        os.chmod(big, 0o644)
        bexp = reference(read_rows(big), 44100)
        for n in (12, 14, 16, 20, 30):
            d = fresh_dir(base)
            def pre(n=n):
                resource.setrlimit(resource.RLIMIT_NOFILE, (n, n))
            rc, _, err = run(d, [big], pre)
            check_run("big rows RLIMIT_NOFILE=%d" % n, d, rc, err, bexp, 44100)
        outcomes = {}
        for mb in (30, 40, 50, 60, 80, 120, 200, 400):
            d = fresh_dir(base)
            def pre(mb=mb):
                resource.setrlimit(resource.RLIMIT_AS, (mb << 20, mb << 20))
            rc, _, err = run(d, [big], pre)
            v = check_run("big rows RLIMIT_AS=%dMB" % mb, d, rc, err, bexp, 44100)
            outcomes[v] = outcomes.get(v, 0) + 1
        print("  big rows, memory limits:", outcomes)
        d = fresh_dir(base)
        def pre_fs():
            resource.setrlimit(resource.RLIMIT_FSIZE, (1 << 20, 1 << 20))
        rc, _, err = run(d, [big], pre_fs)
        v = check_run("big rows, 1 MiB file limit", d, rc, err, bexp, 44100)
        if v == "ok":
            fail("big rows with a 1 MiB file limit cannot succeed")

    for s in skipped:
        print("  skipped:", s)
    print("failure tests: %s (%d runs)" % ("ok" if failures == 0 else "%d failure(s)" % failures, runs))
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
