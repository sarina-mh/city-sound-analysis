"""End-to-end tests: run ./os_project2 and compare output.txt with the independent
reference. Record counts, order, number of values per CHUNK and the 6-digit
format must be exact; values may differ by at most 1e-6."""
import os
import random
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from reference import read_rows, reference  # noqa: E402

BIN = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "os_project2"))
TOL = 1e-6
failures = 0
comparisons = 0
rows_checked = 0
chunks_checked = 0


def fail(msg):
    global failures
    failures += 1
    print("FAIL:", msg)


def run_program(workdir, input_path, W=None, C=None, timeout=120):
    args = [BIN, input_path]
    if C is not None and W is None:
        W = 44100  # C is the third argument, so W must be written out
    if W is not None:
        args.append(str(W))
    if C is not None:
        args.append(str(C))
    try:
        p = subprocess.run(args, cwd=workdir, capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return None
    return p


def parse_output(path, W):
    """Strict parser of the output format. Returns list of (seq, [chunks]) or raises ValueError."""
    with open(path, "rb") as f:
        data = f.read()
    if data and not data.endswith(b"\n"):
        raise ValueError("file does not end with a newline")
    text = data.decode("ascii")
    lines = text.split("\n")[:-1] if text else []
    chunk_re = re.compile(r"^CHUNK (\d+)((?: -?\d+\.\d{6}){%d})$" % W)
    rows, i = [], 0
    while i < len(lines):
        m = re.match(r"^ROW (\d+) (\d+)$", lines[i])
        if not m:
            raise ValueError("line %d is not a ROW record: %r" % (i + 1, lines[i][:60]))
        seq, k = int(m.group(1)), int(m.group(2))
        if seq != len(rows):
            raise ValueError("ROW ids are not consecutive")
        i += 1
        chunks = []
        for j in range(k):
            if i >= len(lines):
                raise ValueError("missing CHUNK records")
            cm = chunk_re.match(lines[i])
            if not cm:
                raise ValueError("bad CHUNK record: %r" % lines[i][:60])
            if int(cm.group(1)) != j:
                raise ValueError("CHUNK ids out of order")
            chunks.append([float(v) for v in cm.group(2).split()])
            i += 1
        rows.append(chunks)
    return rows


def compare(name, text, W, C, workdir):
    """Writes `text` as input, runs the program, compares with the reference."""
    inp = os.path.join(workdir, "input.txt")
    with open(inp, "w") as f:
        f.write(text)
    out = os.path.join(workdir, "output.txt")
    if os.path.exists(out):
        os.remove(out)
    p = run_program(workdir, inp, W, C)
    global comparisons
    comparisons += 1
    label = "%s (W=%s C=%s)" % (name, W, C)
    if p is None:
        fail("%s: TIMEOUT" % label)
        return None
    if p.returncode != 0:
        fail("%s: exit code %d, stderr: %s" % (label, p.returncode, p.stderr[:200]))
        return None
    Wv = W if W is not None else 44100
    try:
        got = parse_output(out, Wv)
    except ValueError as e:
        fail("%s: %s" % (label, e))
        return None
    expect = reference(read_rows(inp), Wv)
    if len(got) != len(expect):
        fail("%s: %d ROW records, expected %d" % (label, len(got), len(expect)))
        return None
    for r, (g, e) in enumerate(zip(got, expect)):
        if len(g) != len(e):
            fail("%s: row %d has %d chunks, expected %d" % (label, r, len(g), len(e)))
            return None
        for c, (gc, ec) in enumerate(zip(g, e)):
            worst = max(abs(a - b) for a, b in zip(gc, ec))
            if worst > TOL:
                fail("%s: row %d chunk %d differs by %g" % (label, r, c, worst))
                return None
    with open(out, "rb") as f:
        raw = f.read()
    if b"-0.000000" in raw:
        fail("%s: output contains a negative zero" % label)
    global rows_checked, chunks_checked
    rows_checked += len(got)
    chunks_checked += sum(len(g) for g in got)
    with open(out, "rb") as f:
        return f.read()


# ------------------------------------------------------------------ data generators
def fmt(v):
    return repr(v)


def gen_row(rng, n, kind):
    if kind == "uniform":
        v = [rng.uniform(-1000, 1000) for _ in range(n)]
    elif kind == "heavy":
        # a contiguous block of tiny and a block of huge values -> consecutive outliers
        v = [rng.uniform(0, 1) for _ in range(n)]
        k = n // 50 + 2
        if n > 2 * k + 2:
            lo = rng.randrange(0, n - k)
            for i in range(lo, min(n, lo + k)):
                v[i] = -50.0 - rng.random()
            hi = rng.randrange(0, n - k)
            for i in range(hi, min(n, hi + k)):
                if v[i] >= 0:
                    v[i] = 50.0 + rng.random()
    elif kind == "ties":
        v = [float(rng.randrange(0, 5)) for _ in range(n)]
    elif kind == "const":
        v = [3.25] * n
    elif kind == "negative":
        v = [-rng.uniform(1, 10) for _ in range(n)]
    elif kind == "extreme":
        v = [rng.choice([-1e100, 1e100, 0.0, 1e-100, 12345.678]) for _ in range(n)]
    else:
        raise ValueError(kind)
    return " ".join(fmt(x) for x in v)


def make_text(rng, lengths, kind):
    return "\n".join(gen_row(rng, n, kind) for n in lengths) + "\n"


def main():
    rng = random.Random(20240601)
    with tempfile.TemporaryDirectory(prefix="os2_pipe_") as d:
        # 1. the example from the project text, byte for byte
        inp = os.path.join(d, "spec.txt")
        with open(inp, "w") as f:
            f.write("1 2 3\n5 5 5 5 5 5 5 5\n")
        p = run_program(d, inp, 4, 2)
        expected = ("ROW 0 0\nROW 1 2\n"
                    "CHUNK 0 0.000000 0.000000 0.000000 0.000000\n"
                    "CHUNK 1 0.000000 0.000000 0.000000 0.000000\n")
        with open(os.path.join(d, "output.txt")) as f:
            if p is None or p.returncode != 0 or f.read() != expected:
                fail("spec example differs from the text of the project")

        # 2. window boundaries: n = W-1, W, W+1, 2W-1, 2W, 2W+1, 3W, around the 50-sample threshold
        W = 7
        lengths = [1, W - 1, W, W + 1, 2 * W - 1, 2 * W, 2 * W + 1, 3 * W, 49, 50, 51, 100, 101]
        for kind in ("uniform", "heavy", "ties", "negative"):
            for C in (1, 2, 3, 4):
                compare("boundaries/" + kind, make_text(rng, lengths, kind), W, C, d)

        # 3. many windows (more than C), consecutive outliers, windows made only of outliers
        for C in (1, 2, 3, 4):
            compare("many windows", make_text(rng, [1000, 777, 1500], "heavy"), 7, C, d)
        compare("tiny W", make_text(rng, [100, 99, 101, 250], "heavy"), 2, 4, d)
        compare("tiny W ties", make_text(rng, [200, 201], "ties"), 2, 3, d)
        compare("W=50 ties", make_text(rng, [200, 1000], "ties"), 50, 4, d)
        compare("W=3 uniform", make_text(rng, [10, 200, 301], "uniform"), 3, 2, d)

        # 4. constant rows, extreme magnitudes
        compare("constant", make_text(rng, [20, 60, 100], "const"), 4, 4, d)
        compare("extreme magnitudes", make_text(rng, [20, 80, 200], "extreme"), 5, 3, d)

        # 5. input formatting: blank lines, tabs, runs of spaces, scientific notation, no final newline
        text = "\n  \n1e0\t2.5E-1   -3e+0 .5 4. +7 0 -0 1e1 2 3 4\n\n\t\n" + \
               " ".join("%.3e" % rng.uniform(-9, 9) for _ in range(60)) + "\n   \n5 6 7 8 9 10 11"
        compare("formatting", text, 3, 2, d)
        compare("negative zeros", "0 -0 5 -0.0\n-0 0 -0 -0.0 7 0\n-0.0 -0 -0 0\n", 2, 2, d)
        compare("empty file", "", 4, 2, d)
        compare("blank only", "\n \n\t\n", 4, 2, d)

        # 6. default window size: one second at 44100 samples
        lengths = [1, 40000, 44099, 44100, 44101, 88200, 100000]
        text = make_text(rng, lengths, "heavy")
        outs = []
        for C in (None, 1, 2, 3, 4):
            outs.append(compare("default W", text, None, C, d))
        if len(set(o for o in outs if o is not None)) > 1:
            fail("output depends on C")
        compare("default W uniform", make_text(rng, [88200, 100000, 44100], "uniform"), None, None, d)
        compare("W=10000 C=2", make_text(rng, [100000, 99999, 20001], "heavy"), 10000, 2, d)
        compare("W=44100 explicit", make_text(rng, [88200], "ties"), 44100, 4, d)

        # 7. the same input gives the same bytes for every C
        text = make_text(rng, [300, 1000, 55], "heavy")
        outs = [compare("C independence", text, 6, C, d) for C in (1, 2, 3, 4)]
        if len(set(o for o in outs if o is not None)) > 1:
            fail("output depends on C (W=6)")

    if failures == 0:
        print("pipeline tests: ok (%d runs, %d rows, %d chunks compared with the reference)"
              % (comparisons, rows_checked, chunks_checked))
        return 0
    print("pipeline tests: %d failure(s)" % failures)
    return 1


if __name__ == "__main__":
    sys.exit(main())
