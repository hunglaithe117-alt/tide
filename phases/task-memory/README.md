# Task memory

One file per executed task: `T{N}.{M}.md`, created when the task starts (not at plan time).

Required content, appended as the task runs:

- **Files inspected / changed** — paths, not summaries.
- **Deviations** — anything done differently from the task file and why.
- **Evidence** — the exact command run at the settled state, its exit status, and the
  relevant output lines. For `[manual]` checks, the observation and who performed it.
- **Remaining unverified** — what the task's Verification block promised but did not prove.
- **Lessons** — only what a future task would otherwise rediscover.

A task is not complete until its evidence block is filled in. A phase README's exit gate
cites these files; a green `ctest` in a chat message is not evidence.
