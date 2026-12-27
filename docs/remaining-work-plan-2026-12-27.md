# XGraph remaining-work deep dive and plan, 27 December 2026

This note re-inspects `KhwarizmiAnalytix/Graph` at commit `e63efb6`
(`fix: report async device failure and keep completion state alive`) and
turns the remaining findings into an implementation plan. The previous
verification is
[technical-review-verification-e63efb6-2026-12-27.md](technical-review-verification-e63efb6-2026-12-27.md).

The library is past the first 1.1 feature wave. The remaining work is
correctness, lint/CI, and production hardening. Pricing, automatic
differentiation, tensors and MPI stay outside the XGraph core.

Each finding says how it was established. **Run** means a command or test
showed it. **Read** means it comes from the code. **CI** means the public
GitHub checks already recorded for `e63efb6`.

## Scope

| Item | Value |
| --- | --- |
| Repository | `KhwarizmiAnalytix/Graph`, branch `main` |
| Commit at dive start | `e63efb6318e7266a488e4637f09315cced4f220e` |
| Machine | Apple silicon Mac, Homebrew LLVM 23.1.7 |
| Documented CMake tree | `build_ninja/` from `Scripts/setup.py config.build.test` |
| Extra trees already present | `build/` with benchmarks and examples; `/tmp/xgraph-p0-tsan`; `/tmp/xgraph-p0-asan` |
| Out of scope | CUDA/Metal backend, GitHub release, changing `ThirdParty/`, turning the helper budget into a global thread cap |

## Current shape

```mermaid
flowchart LR
    builder[xgraph_builder / discovery]
    graph[xgraph_dependency_graph]
    session[xgraph_session]
    executor[xgraph_executor]
    completion[device_completion]
    viewer[xgraph_trace viewer]

    builder --> graph
    graph --> session
    session --> executor
    executor --> completion
    session --> viewer
```

Version is 1.1.0. Sessions, `node_handle`, `set_inputs`, discovery
`async_work_`, helper `concurrency_budget`, `max_inflight_async`, and trace
format 2 are already in the tree. The 81 committed tests passed on Release,
ThreadSanitizer and ASan+UBSan in the previous verification.

## Findings

### P0. `max_inflight_async` is checked too early

**Read.** `work_on()` tests `async_launch_blocked()` under the scheduler
lock, then unlocks and runs `execute_node()`. The node's `async_work_`
launches the device operation. `inflight_count` is incremented later in
`arm_async()`. Two workers can both observe a free slot, both launch, and
only then register.

```mermaid
sequenceDiagram
    participant A as Worker A
    participant B as Worker B
    participant S as Scheduler lock
    A->>S: inflight_count is 0, slot free
    B->>S: inflight_count is 0, slot free
    A->>A: async_work_ launches
    B->>B: async_work_ launches
    A->>S: arm_async increments to 1
    B->>S: arm_async increments to 2
```

**Run.** The previous verification launched eight independent async nodes
with four threads and `max_inflight_async = 1`. Five Release repeats each
reported `peak_concurrent_launches=4`. The committed test
`inflight_limit_still_computes_every_async_node` only checks that both
nodes eventually finish.

The slot must be reserved under the lock before the worker unlocks and
launches. Immediate completion, a thrown launch, a skipped node, or a null
completion must release that reservation and put deferred async nodes back
on the ready heap.

### P0. Completion callbacks still capture a raw `run_state*`

**Read.** `xgraph_executor::run()` builds `run_state` on the stack.
`arm_async()` captures `this`. `evaluate()` returns only when
`completed == total_to_run` and `active == 0`. That ordering is meant to
keep the stack object alive until the last completion finishes.

**Run.** Earlier teardown stresses (200 overlapping completions, 500
detached callbacks) passed under ThreadSanitizer and ASan+UBSan. The
use-after-free was not reproduced. The residual risk remains because a
callback can still outlive the stack frame if a backend thread returns
from the callback after `evaluate()` has left `run()`.

Heap-own `run_state` with `shared_ptr` and capture that pointer in the
completion path. A late callback then keeps the run alive even if the
caller has already returned.

### P0. Lint fails after `lintrunner init`

**Run.** `lintrunner init` then selected files on this tree:

| File | Finding |
| --- | --- |
| `Examples/quantlib/main.cpp` | clang-format drift on `process` / `payoff`; clang-tidy cannot find `ql/quantlib.hpp` |
| `Testing/Cxx/BenchmarkXGraphExecutor.cpp` | clang-tidy cannot find `benchmark/benchmark.h` |
| `include/xgraph_types.h` | four `performance-unnecessary-value-param` reports on `std::string message` |

**Read.** clang-tidy picks the newest top-level compile database.
`build_ninja/compile_commands.json` is newer than `build/` and was
configured with benchmarks off, so the benchmark translation unit has no
compile command. The QuantLib example is absent from both databases
because QuantLib is not installed. CI lint never configures CMake, so the
runner has no compile database at all.

**Read.** `.lintrunner.toml` is policy-managed. `python -m lint_tool policy check`
currently reports `Linting policy OK`. The lint fix should not edit that
file.

The four status factories take `std::string` by value and `std::move` it.
Homebrew clang-tidy 23 still treats that as a const use. Changing the
public factories to `const std::string&` is source-compatible and matches
the check. Callers that pass a temporary still compile.

### P1. Helper budget is not a global thread cap

**Read.** `concurrency_budget` caps helper threads only. Calling threads
still participate so a nested evaluation can advance. The header already
documents that.

**Run.** The previous verification shared `max_helpers = 1` across two
callers and measured `peak_concurrent_node_work=3`. That is the documented
contract. Changing it to a cap on every execution thread would be a
deliberate API change and can deadlock nested `evaluate()`.

Keep the helper-only contract. Make the tests and docs state it plainly.

### P1. Integration, benchmarks, GPU, release

**Read.** There is still no CUDA, Metal or other device backend in this
repository. The QuantLib example is skipped unless `find_package(QuantLib)`
succeeds. CI does not enable examples and does not mention QuantLib.
`BenchmarkXGraphExecutor.cpp` covers diamond, wide, deep, pruned and
one-changed-input graphs. It has no portfolio or scenario graph.
No GitHub release is published from this dive.

Ubuntu packages `libquantlib0-dev`. Homebrew has a `quantlib` formula.
Those are enough to compile the optional example where the package is
present. A real GPU backend is a separate project.

### CI

**CI.** For `e63efb6`: 41 checks, 32 successful, 1 failed lint, 7
cancelled, 1 skipped policy. Cancelled jobs were macOS build and cache
jobs. This dive did not recover those logs (`gh` is not logged in; job
logs returned 403 earlier). Timeout or runner cancellation is still
unconfirmed.

Bazel `python3 setup_bazel.py config.build.test` still fails loading
`ThirdParty/benchmark/tools`. The documented library target remains
`python3 setup_bazel.py build --target //:XGraph`.

## Plan

Work stays on `main`.

```mermaid
flowchart TD
    dive[Deep dive e63efb6]
    p0a[Reserve inflight slots before launch]
    p0b[Heap-own run_state]
    p0c[Make lint pass after init]
    p1[Local P1: budget docs, portfolio benchmark, QuantLib where installed]
    verify[CMake tests, sanitizers, lint, Bazel library]
    later[Later: GPU backend, published release, macOS cancel diagnosis]

    dive --> p0a --> p0b --> p0c --> p1 --> verify
    verify --> later
```

### Step 1. Reserve `max_inflight_async` before launch

In `src/xgraph_executor.cpp`:

1. Under the scheduler lock, if the ready node is async, either defer it
   or increment `inflight_count` before unlocking.
2. Stop incrementing in `arm_async()`. The reservation already counted
   the launch.
3. If `execute_node()` finishes immediately, decrement the reservation and
   push `deferred_async` back onto the ready heap.
4. Keep the existing decrement in `complete_async()` for nodes that stay
   in flight.

Add regression tests in `Testing/Cxx/TestXGraphAsync.cpp`:

- eight independent async nodes, four threads, `max_inflight_async = 1`;
  peak concurrent `async_work_` calls must stay at 1;
- a throwing async launch with the limit set must still let a later async
  node run;
- an immediately ready completion with the limit set must still finish
  every node.

Success: the peak test fails on the current tree and passes after the
reservation change.

### Step 2. Heap-own `run_state`

1. Allocate `run_state` with `std::make_shared` in `run()`.
2. Give `run_state` `enable_shared_from_this`.
3. Capture `shared_from_this()` in the completion callback instead of
   `this`.
4. Keep the scheduler's raw `run_state*` list. Those pointers are only
   used while the run is registered; the shared pointer covers callbacks
   that outlive `run_to_completion()`.

Add a regression that stores a completion callback, finishes `evaluate()`,
then invokes the callback again. Repeat under the ordinary test binary
and under the sanitizer builds.

### Step 3. Lint and CI compile database

1. clang-format `Examples/quantlib/main.cpp`.
2. Change the four status factories to `const std::string&`.
3. Configure the lint job so `compile_commands.json` exists and covers
   benchmarks and examples: `--benchmark=on --examples=on`.
4. Install QuantLib on the lint runner (`libquantlib0-dev`) and locally
   when verifying lint on this Mac.
5. Leave `.lintrunner.toml` unchanged.

Success: `lintrunner init && lintrunner --all-files` passes, and
`python -m lint_tool policy check` still reports OK.

### Step 4. Locally feasible P1

1. Keep `concurrency_budget` as a helper-thread cap. Clarify the existing
   tests and `docs/README.md` / `docs/migration-1.1.md` if the wording can
   be misread as a global cap.
2. Add a portfolio-style benchmark: several market inputs, curve nodes,
   many independent pricing sinks, one changed quote.
3. Build the QuantLib example on this Mac once QuantLib is installed.
4. Do not add a fake GPU backend. Do not publish a release from this
   work.

### Step 5. Verification

```sh
cd Scripts
python3 setup.py config.build.test
python3 setup.py build.test --build-dir ../build_ninja
python3 setup.py config.build.test --build-dir /tmp/xgraph-p0-tsan --sanitizer.thread
python3 setup.py config.build.test --build-dir /tmp/xgraph-p0-asan --sanitizer.address --sanitizer.undefined
python3 setup_bazel.py build --target //:XGraph
lintrunner init
lintrunner --all-files
python3 -m lint_tool policy check
```

Also rebuild the existing `build/` tree with benchmarks and examples so
the portfolio benchmark compiles.

## What this plan will not do

- Change the helper-budget contract into a global execution-thread cap.
- Add CUDA, Metal, or any other device runtime.
- Edit `ThirdParty/`.
- Enable the skipped `lint-policy` workflow (`if: false` stays).
- Commit or push.

## Local implementation status

The P0 and local P1 steps above were carried out on this working tree after
the dive. Inflight slots are reserved before launch, `run_state` is
heap-owned, lint passes after `lintrunner init`, the QuantLib example
builds on this Mac, and a portfolio benchmark was added.

## Remaining hanging issues

These items are still open after the local implementation.

| Issue | Why it is still hanging |
| --- | --- |
| CI lint on GitHub | The lint-job fix configures a compile database and installs QuantLib. GitHub still needs to run that job on the pushed commit. |
| Cancelled macOS CI jobs | For `e63efb6`, seven macOS build and cache jobs were cancelled. Job logs were not recovered, so timeout versus runner cancellation is still unconfirmed. |
| Skipped policy workflow | `.github/workflows/lint-policy.yml` still has `if: false`. Local `python -m lint_tool policy check` reports OK. |
| Bazel test helper | `python3 setup_bazel.py config.build.test` still fails loading `ThirdParty/benchmark/tools` (`@tools_pip_deps`). The documented library target remains `//:XGraph`. |
| QuantLib on GitHub CI | The example now builds on this Mac with Homebrew QuantLib 1.44.1. The Ubuntu lint job that installs `libquantlib0-dev` has not run on GitHub. |
| No device backend | There is still no CUDA, Metal, HIP or other GPU runtime in this repository. Callers supply `device_completion`. |
| No published release | Version is 1.1.0 and `docs/migration-1.1.md` exists. No GitHub release or separate compatibility guarantee has been published. |
| Helper budget contract | `concurrency_budget` still caps helper threads only. Calling threads still participate. That is the documented contract, not an unfinished silent cap. |

`__pycache__/` is now listed in `.gitignore`, so the leftover
`Scripts/helpers/__pycache__/` and `Testing/CMake/__pycache__/` directories
are no longer untracked noise.

## Disposition

The local P0 work is ready to land on `main`. After that, the hanging
items are CI confirmation, the cancelled macOS jobs, Bazel test loading, a
real device backend, and a published release. GPU support and a published
release stay later work.
