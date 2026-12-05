#!/usr/bin/env python3
"""Independent reference implementation of the whole pipeline (written straight
from the project text, deliberately NOT sharing any code with the C++ program).

reference(rows, W) -> for each row a list of chunks (each chunk: W floats).
"""


def outlier_mask(x):
    n = len(x)
    if n < 50:
        return [0] * n
    s = sorted(x)
    lo = s[(n - 1) // 50]
    hi = s[(49 * (n - 1) + 49) // 50]
    return [1 if (v < lo or v > hi) else 0 for v in x]


def normalize(x):
    a, b = min(x), max(x)
    if a == b:
        return [0.0] * len(x)
    return [(v - a) / (b - a) for v in x]


def repair(window, mask):
    out = []
    w = len(window)
    for i in range(w):
        if mask[i] == 0:
            out.append(window[i])
            continue
        left = i - 1
        while left >= 0 and mask[left]:
            left -= 1
        right = i + 1
        while right < w and mask[right]:
            right += 1
        if left >= 0 and right < w:
            out.append((window[left] + window[right]) / 2.0)
        elif left >= 0:
            out.append(window[left])
        elif right < w:
            out.append(window[right])
        else:
            out.append(0.0)
    return out


def reference(rows, W):
    result = []
    for x in rows:
        mask = outlier_mask(x)
        y = normalize(x)
        chunks = []
        for j in range(len(x) // W):
            lo, hi = j * W, (j + 1) * W
            chunks.append(repair(y[lo:hi], mask[lo:hi]))
        result.append(chunks)
    return result


def read_rows(path):
    rows = []
    with open(path) as f:
        for line in f:
            tokens = line.split()
            if tokens:
                rows.append([float(t) for t in tokens])
    return rows
