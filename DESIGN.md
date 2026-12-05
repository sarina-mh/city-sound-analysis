# Design

## 1. Process tree and channels

main ---- Stage 1 (read file, outliers) ---- Stage 2 (Min–Max) ---- Stage 3 (windows) ---- worker per window
 the three stages are siblings: all are direct children of main; only Stage 3 forks workers
main --path--> S1 --array+mask--> S2 --normalized array+mask--> S3 --ordered row results--> main

main creates the four unnamed pipes (path, p12, p23, out)  before the first fork , forks the three
stages, then closes the ends it does not need. main never opens the input file: it only sends the path.
Each worker answers over its own private pipe to Stage 3, never directly to main.

## 2. File descriptors
| process | keeps open | closes |
|---|---|---|
| main (after forks) | path write end until the path is sent, out read end, temp output file (opened after the forks, so no child inherits it) | the other 6 pipe ends |
| Stage 1 | path read, p12 write, the input file | all other pipe ends |
| Stage 2 | p12 read, p23 write | all other pipe ends |
| Stage 3 | p23 read, out write, per batch: read ends of worker pipes | write ends of worker pipes (right after fork) |
| worker | only the write end of its private pipe | Stage 3's two pipes, own read end, read ends of sibling workers |

A stage closes its own two descriptors before returning, so EOF reaches the next stage at once. A stray extra
write end would delay EOF (experiment 2), which is why every process closes everything it does not use.

## 3. Communication protocol
A pipe is a byte stream without message boundaries, so every message is framed:
[type: 1 byte][payload length: 4 bytes][payload] (native byte order: all processes are forks of one program).

| type | payload |
|---|---|
| PATH | length, path bytes (1…4096) |
| ARRAY | row seq (u64), n (u32), n doubles, n mask bytes (0 = healthy, 1 = outlier) |
| WORKER_RESULT | window id (u32), count (u32), W doubles |
| ROW_RESULT | seq (u64), chunk count K (u32), value count (u32), K·W doubles (chunk ids are implied by order) |
| DONE | total number of rows (u64) |
| ERROR | code (u32), text length (u32), text (≤ 512 bytes) |

Why binary: exact doubles without text conversion, exact size checks, a hard bound (≤ 1 MiB) and no parsing
ambiguity. No pointers, std::vector or std::string objects are ever sent.
Reliable I/O: read_all/write_all loop over partial transfers and retry on EINTR; read_all tells a
clean EOF (before the first byte) from a truncated message; a write to a closed reader is EPIPE (SIGPIPE is ignored).
recv_message rejects unknown types and lengths above 1 MiB  before  allocating; decoders require the exact
payload size, limits and mask bytes in {0, 1}.
Contract: main → Stage 1: one PATH message. Each stage sends its ARRAY/ROW_RESULT messages in row order, then
 DONE  with the row count, then closes. A stage that fails reports to stderr once and sends  ERROR  downstream;
the next stages forward it unchanged and exit 1. EOF alone never means success.

## 4. Worker management and the cap C
For a row with K = n / W full windows (K = 0: no worker, but a zero-chunk result is still returned) Stage 3 works in
 batches : fork up to C workers (one per window), read each reply completely from its private pipe in window
order, then waitpid the whole batch, then start the next batch. At most C workers are ever forked but unreaped, and
with C > 1 they really run in parallel (fork+wait per worker is not used).
Deadlock avoidance: a full-size reply is 44100 × 8 ≈ 350 KB, far above the 64 KiB pipe buffer. A worker blocks in
write until Stage 3 reads, so Stage 3  drains every pipe to EOF before waitpid  and closes the read end first
(experiment 3). No sleep is used anywhere.
Failure inside a batch: the other replies are still drained and  all  workers are reaped before the error is
reported; no later batch starts. Stage 3 checks each reply (type, window id, W values, nothing after it) and each exit status.
Workers repair a window with the original normalized values and mask, searching only inside their own window.

## 5. Errors and safe output
 Every error (arguments, path, tokens, ranges, long rows, partial/invalid messages, premature EOF, failing
  pipe/fork/read/write/waitpid, EPIPE, output failures, non-zero exits) ends in exit status 1 with a message.
 main succeeds only if it received all rows in order, a valid DONE with the right count, a clean EOF,  and  all
  three stages exited with status 0. Only then is .output.txt.tmp.<pid> renamed to output.txt (atomic, same directory).
  On failure the temp file is deleted, the old output.txt is untouched, main closes the result pipe (so writers get
  EPIPE instead of blocking) and reaps all children: no zombies, no hangs.
 SIGPIPE and SIGXFSZ are ignored so a vanished reader or a full disk become ordinary write errors;
  exceptions (e.g. bad_alloc) are caught in main and in every stage.

## 6. Order of the output
Row ids are checked to be consecutive at every hop (Stage 2, Stage 3, main); chunks are stored by window id, so the
order is independent of the order in which workers finish (tested with deliberately delayed workers).

## 7. Test seams
window_workers.hpp has three function pointers (on_fork, on_reap, in_worker), null in the real program, used by
tests/test_stage3.cpp to count forks, check the cap, delay or break workers and audit their descriptors.
