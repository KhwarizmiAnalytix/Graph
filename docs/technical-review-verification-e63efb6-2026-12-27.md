# XGraph technical review verification, e63efb6

This note checks the latest review of 27 December 2026 against the local tree
at commit `e63efb6` (`fix: report async device failure and keep completion
state alive`). The incoming review said it inspected source and published CI
results, but did not compile or run the test suite. The two remaining
concurrency findings were based on source inspection.

No library source was changed. Extra programs lived outside the repository.

Each finding says how it was established. **Run** means a program showed it.
**Read** means it comes from the code. **CI** means the public GitHub check
runs for `e63efb6`.

## Scope

| Item | Value |
| --- | --- |
| Repository | `KhwarizmiAnalytix/Graph`, branch `main` |
| Commit | `e63efb6318e7266a488e4637f09315cced4f220e` |
| Machine | Apple silicon Mac |
| Documented CMake build | `Scripts/setup.py config.build.test` → `build_ninja/` |
| Extra builds | Existing ThreadSanitizer and ASan+UBSan trees from the 1.1 work |
| Incoming review limitation | Source and CI only; no independent compile |

## 1. CI status

**CI.** The public check runs for `e63efb6` match the incoming counts: 41
checks, 32 successful, 1 failed, 7 cancelled, 1 skipped. Failed: `lint`.
Skipped: `policy`. Cancelled: `build (macos-15, clang)`, three macOS cache
jobs, `macOS / Clang / Ninja / Debug`, `macOS / Clang / Ninja / Release`,
and `macOS / Clang / Xcode / Debug`.

These macOS jobs succeeded: `Installed and embedded XGraph / macos-15`,
`macOS / Clang / Xcode / Release`, `Coverage / macos-latest`, and
`helpers (macos-latest)`. Linux ThreadSanitizer and installed/embedded
consumers on Linux, macOS and Windows succeeded.

## 2. Claims that hold

**Read.** Sessions, checked `node_handle`s, `set_inputs()`, discovery
`async_work_`, trace version 2, and the linear-algebra and optional QuantLib
examples are in this tree. Version is 1.1.0. `docs/migration-1.1.md` exists.

**Run.** `./build_ninja/bin/XGraphCxxTests` passed 81 tests. The same suite
passed under ThreadSanitizer and under ASan+UBSan.

**Read.** After a completion callback, XGraph always calls `wait()`. An async
node is finalized only after launch bookkeeping and device completion.
`on_node_event` for async completion runs outside the scheduler lock.
`finish_launch()` runs after `keep_only_targets` cleanup.

## 3. P0 findings

### 3.1 `max_inflight_async` can be exceeded

**Read.** `work_on()` checks `async_launch_blocked()` under the scheduler
lock, then unlocks and runs `execute_node()`. The node's `async_work_`
launches the device operation. `inflight_count` is incremented later in
`arm_async()`. Two workers can both observe a free slot, both launch, and
only then register.

**Run.** Eight independent async nodes, `number_of_threads = 4`,
`max_inflight_async = 1`. The launch body counted concurrent
`async_work_` calls. Five Release repeats each reported
`peak_concurrent_launches=4` and `launched=8`. The committed test
`inflight_limit_still_computes_every_async_node` only checks that both
nodes eventually finish.

The incoming recommendation is right: reserve the slot before launch.

### 3.2 Asynchronous state lifetime

**Read.** Completion callbacks capture a raw pointer to stack `run_state`.
`evaluate()` returns only when `completed == total_to_run` and `active == 0`.
`completed` is incremented after the completion path, including the observer
call. That ordering is meant to keep `run_state` alive until the last
completion finishes.

**Run.** Two stresses did not crash or report a sanitizer finding:

- 200 repeats of two async nodes completed from two threads, Release, TSan
  and ASan+UBSan
- 500 repeats of detached `on_complete` callbacks, TSan and ASan+UBSan

The earlier launch/teardown race from `3e95f80` looks closed in this tree.
A residual risk remains because callbacks still hold a raw `run_state*`.
This verification did not reproduce a use-after-free. The incoming
"potential race" is therefore unconfirmed by execution here.

## 4. Other remaining items

### 4.1 Lint

**Run.** `lintrunner init` then `lintrunner --all-files` fails on this Mac,
matching the CI lint job. Findings:

- `Examples/quantlib/main.cpp`: clang-format drift, and clang-tidy cannot
  find `ql/quantlib.hpp`
- `Testing/Cxx/BenchmarkXGraphExecutor.cpp`: clang-tidy cannot find
  `benchmark/benchmark.h`
- `include/xgraph_types.h`: four `performance-unnecessary-value-param`
  reports on existing `std::string message` parameters

`lintrunner --all-files` without `init` had passed earlier. CI runs `init`.

### 4.2 Concurrency budget

**Read.** `concurrency_budget` caps helper threads only. Calling threads
still participate. The completion waiter thread is not budgeted. The header
documents that calling threads still participate.

**Run.** Two executors shared `max_helpers = 1`. Two concurrent evaluations
of eight independent 30 ms nodes reported `peak_concurrent_node_work=3`.
That is the two calling threads plus one helper. The budget is not a cap
on every execution thread.

### 4.3 GPU, QuantLib, benchmarks, release

**Read.** There is still no CUDA, Metal or other device backend in this
repository. The QuantLib example is skipped unless `find_package(QuantLib)`
succeeds. CI does not enable examples and does not mention QuantLib.

**Read.** `BenchmarkXGraphExecutor.cpp` covers diamond, wide, deep,
pruned and one-changed-input graphs. It has no portfolio, scenario or
incremental-repricing benchmark.

**Read.** No GitHub release is published from this verification. Public API
1.1 additions are documented in `docs/migration-1.1.md`. Compatibility
guarantees beyond that note are not separately versioned.

## 5. Checks run

```sh
cd Scripts
python3 setup.py config.build.test
# Release build_ninja: XGraphCxxTests passed, 81 tests.

./build_ninja/bin/XGraphCxxTests
# 81 tests passed.

/tmp/xgraph-p0-tsan/bin/XGraphCxxTests
# 81 tests passed.

/tmp/xgraph-p0-asan/bin/XGraphCxxTests
# 81 tests passed.

lintrunner init
lintrunner --all-files
# Failed: QuantLib format/header, benchmark header, xgraph_types.h value-param.

# Temporary programs, linked against each library:
# max_inflight_async=1, 4 threads: peak concurrent launches = 4
# concurrency_budget=1, two callers: peak concurrent node work = 3
# async teardown stresses: no sanitizer finding
```

Not run: a real device backend, the QuantLib example, portfolio or scenario
benchmarks, and a published release.

## 6. Disposition

The incoming review's account of 1.1 features, CI counts, lint failure and
the `max_inflight_async` hole matches this tree. The inflight limit was
reproduced: four launches ran at once with a limit of one.

The lifetime finding is weaker. The code still uses raw `run_state*`
callbacks, but the teardown stresses here did not reproduce a race. Treat
that item as residual risk until a regression test or a heap-owned run
state closes it.

The concurrency budget behaves as documented: helpers are capped, callers
are not. Making it a global execution-thread cap would be a contract
change, not a silent bug in the current header.

The next implementation work should start with reserving inflight slots
before launch, then lint/CI, then a lifetime regression that would catch a
late callback after `evaluate()` returns. This verification did not change
the library.
