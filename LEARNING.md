# Learning report

## Experiment 1 memory after fork
Prediction: the child gets a copy of the parent's memory, so changing a global, a stack and a heap variable
in the child will not change the parent's values.
Observation: the child printed global=99 stack=77 heap=1000 at the same virtual addresses the parent
printed; after waitpid the parent still had global=42 stack=7 heap=100.
Explanation: fork duplicates the address space (copy-on-write): equal virtual addresses, different physical
pages once written. Results must therefore travel through pipes, and a worker can read the window Stage 3 held
at fork time without any message.

## Experiment 2 the lost EOF
Prediction: EOF reaches the reader only when every write end in every process is closed; a forgotten
copy means the reader waits forever even though the writer exited.
Observation: (1) all unused ends closed: EOF after 0 ms; (2) the reader kept its own write end: data "hello"
arrived, but no EOF in 1 s (1001 ms); (3) a sibling holding a copy for 1.5 s: no EOF at 1 s, EOF 499 ms later.
Explanation: the kernel reports EOF when the pipe's write-end reference count reaches zero. fork copies
descriptors, so each process must close the ends it does not use. That is why every stage and worker closes
all unrelated ends.

## Experiment 3  big reply and the order of waiting 
Prediction: a child writing 1 MiB into a 64 KiB pipe blocks until the parent reads. waitpid before reading
deadlocks; reading to EOF first and then waitpid works.
Observation: capacity 65536 bytes. Waiting first: the child was still running after 2004 ms (blocked in
write); draining then freed it (1048576 bytes read, exit 0). Reading first: 1048576 bytes, exit 0, ~0 ms.
Explanation: waitpid waits for the child's exit, the child waits for pipe space, the parent does not read:
a circular wait. Stage 3 therefore drains every worker pipe to EOF before it calls waitpid.

## Use of AI
 Tool: Claude, used for planning from the project text, the tests,fixing Makefile, reviewing codes for potential problems and formatting the .md documents.
 Results are compared with an independent reference implementation written in Python (tests/reference.py).
 Checks found real problems that were fixed: a SIGXFSZ kill that left the temporary file, an out-of-bounds write in one of my own tests, and wrong test expectations.
