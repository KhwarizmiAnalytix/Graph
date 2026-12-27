# XGraph technical review verification, 2026-12-27

This note checks the updated technical review of 27 December 2026,
[technical-review-2026-12-27.md](technical-review-2026-12-27.md), against the
local tree at commit `3e95f80` (`feat: schedule async GPU nodes through caller
completion hooks`). The incoming review said it could not clone the repository
or run the latest revision. This verification reads the same sources, builds
the library, runs the existing tests, and adds temporary programs that exercise
the asynchronous paths the committed tests do not lock down.

No library source was changed. The programs used for the extra checks lived
outside the repository.

Each finding says how it was established. **Run** means a program showed it.
**Read** means it comes from the code. **CI** means the public GitHub check
runs for `3e95f80`.

## Scope

| Item | Value |
| --- | --- |
| Repository | `KhwarizmiAnalytix/Graph`, branch `main` |
| Commit | `3e95f80c3e87c9ef16a80c6b66441421c0705e17` |
| Machine | Apple silicon Mac, Clang 23.1.7 |
| Existing Release tree | `build/`, shared library, tests already built from this commit |
| Extra builds | ThreadSanitizer, and AddressSanitizer with UndefinedBehaviorSanitizer, both through `Scripts/setup.py` |

## 1. CI status

**CI.** The public check runs for `3e95f80` match the incoming review: 41
checks, 36 successful, 3 cancelled, 2 skipped, 0 failed. The cancelled jobs
are `Cache & Icecc / macos-sccache`, `Installed and embedded XGraph /
macos-15`, and `macOS / Clang / Xcode / Release`. The skipped jobs are
`lint` and `policy`. Linux ThreadSanitizer, Linux and Windows installed and
embedded consumers, and coverage on all three platforms succeeded.

Linux ThreadSanitizer passing does not clear the asynchronous failure path.
On this Mac, the committed failure test is timing-dependent (section 3.1).

## 2. Architecture claims that still hold

These points of the incoming review match the current code.

- Evaluation goes through `xgraph_session`. The graph is shared structure, the
  executor is shared infrastructure, and a session copy is a scenario.
- `xgraph_executor_options::submit` lets a caller hand work to another pool.
- `xgraph::call()` adapts an ordinary function. The header documents that the
  function must not be overloaded or generic, and that calling it through a
  const object must be valid. A result that cannot be copied is stored as
  `std::shared_ptr<const T>`.
- Discovery recipes carry a name, ordered keys and synchronous `node_work`.
  Asynchronous nodes are added only through `xgraph_builder::add_async_node`.
- `device_completion` has no CUDA, Metal or other device dependency.
- The viewer lives under `Examples/viewer` and uses the public API.
  `xgraph_trace` records one run at a time.
- `xgraph_session` stores a raw `xgraph_executor*`. The header requires the
  executor to outlive the session.
- `set_input` accepts any in-range id that is an input of this graph. The
  guide already states that a session accepts a node id from another graph
  and uses the node with that number.
- There is no `set_inputs` batch update and no `node_handle` type.
- The executor starts up to `number_of_threads - 1` helpers. Each calling
  thread also runs nodes of its own evaluation.

The scheduler timings quoted from the 26 December design review were not
repeated here. They still precede the asynchronous commit.

## 3. Asynchronous findings

### 3.1 Failed device work can be reported as success

**Run.** `device_completion::ready()` is documented to return true when the
work has finished, successfully or not. `wait()` reports failure by throwing.
After a completion callback, `run_state::arm_async` does this:

```cpp
if (!done->ready())
{
    done->wait();
}
```

If the work has already finished with an error, `ready()` is true, `wait()`
is skipped, and `complete_async` records success.

A temporary program waited until the node had launched and `on_complete` had
registered, then failed the completion. The evaluation reported success, the
GPU value stayed in the session, the dependent ran, and the independent node
also ran. The same program failed the completion immediately, as the
committed test does: that path reported failure, because `invoke` still saw
`ready()` as false or called `wait()` on the already-finished handle.

The default `on_complete` waits and then invokes the callback. A second
temporary completion used that default, waited until `wait()` had been
entered, then finished with an exception. `wait()` threw, the waiter called
the finish path, `ready()` was already true, and the evaluation again
reported success and cached the value.

So the defect is not limited to a custom `on_complete`. Both the overridden
callback path and the default wait path can drop a late failure.

**The committed test does not lock this down. Run.**
`XGraphAsync.failed_completion_skips_dependents` calls `fail()` immediately
after starting `evaluate`, without waiting for launch or callback
registration. In the existing Release tree it passed 50 times out of 50. In
the AddressSanitizer tree the eight async tests passed. In the
ThreadSanitizer tree the same test failed on the first full run
(`status.ok()` was true) and then failed 3 times out of 10 when repeated.
When `fail()` wins the race and the handle is already finished before
`invoke` returns, `invoke` calls `wait()` and the test passes. When
registration wins, the finish path skips `wait()` and the test fails.

The incoming review's required regression test is the right one: wait until
registration is complete, then fail, then check that the device node failed,
dependents were skipped, independent nodes continued, and the failed value
was not cached.

### 3.2 Completion can finish a run while the launch worker still uses it

**Read.** `arm_async` registers the completion callback from `invoke`, before
`execute_node` has released dependency results. The callback may run at once
or on a backend thread. `complete_async` can then release successors and, if
this was the last node, wake the calling thread. `run_state` lives on the
stack of `xgraph_executor::run`. A helper that launched the node can still be
inside `execute_node` or `work_on` after the caller has returned.

`owner_life` keeps the scheduler alive. It does not keep `run_state` alive.

**Run, not reproduced as a crash.** A temporary stress program used an
`on_complete` that invoked its callback immediately, `submit` that started a
detached thread, four threads, and `keep_only_targets`. Two thousand
iterations produced the expected sink value every time, including under
ThreadSanitizer and under AddressSanitizer with
`detect_stack_use_after_return=1`. The existing 69 tests also produced no
sanitizer report. The race remains in the control flow. A sanitizer run of
the current tests is not evidence that the lifetime is safe.

The incoming recommendation stands: finish an asynchronous node only after
both the launch worker's bookkeeping and the device operation are done.

### 3.3 Observer callbacks run under the scheduler mutex

**Run.** Synchronous node events are emitted from `execute_node` without the
scheduler mutex. Asynchronous success and failure go through
`complete_async`, which holds `scheduler::mutex_` and then calls
`set_outcome`, which calls `on_node_event`.

A temporary program held a mutex on the main thread, started evaluation on
another thread, and made `on_node_event` take that same mutex on the
succeeded event. The observer entered, and `evaluate` was still blocked after
two seconds. After the main thread released the mutex, evaluation finished.
The same deadlock appeared under ThreadSanitizer and AddressSanitizer.

The public header says the hook must not modify graph state. It does not say
that the hook may not take another lock, log slowly, or start another
evaluation. Holding the scheduler mutex across that hook lets one evaluation
stall every other evaluation on the same executor, and it can deadlock.

### 3.4 Registration failure is not a separate outcome

**Read.** If `on_complete` throws, the waiter calls the same finish path used
for device completion. `claimed` makes `complete_async` run at most once.
That is not the same as a documented exactly-once contract. The code does
not distinguish a device failure, a registration failure, work that is still
running, a callback that was registered despite a throw, and a completion
that already arrived. Combined with 3.1, a throw from `wait()` inside the
default `on_complete` can also be turned into success.

## 4. Other remaining items

These incoming items match the tree. They were checked by reading, except
where noted.

| Item | Status at `3e95f80` |
| --- | --- |
| Asynchronous work in discovery recipes | Recipes still take `node_work` only |
| Bound on in-flight device work | Completions are stored in `inflight`; there is no limit |
| Completion waits on CPU workers | Default `on_complete` calls `wait()`. Waiters may also be submitted to the pool |
| Real device backend | Tests use fake completions only |
| Global thread budget | Each caller adds a participating thread; helpers are per executor, not a process-wide budget |
| QuantLib or other third-party pricing example | Not in this repository |
| Repeat of scheduler and portfolio timings after `3e95f80` | Not present in the tree; not repeated here |
| Bazel tests | `docs/README.md` states that there is no Bazel test target |

The incoming scores and the 11–19 day programme are judgements from that
review. This note does not re-score the library.

## 5. Checks run

```sh
./build/bin/XGraphCxxTests --gtest_filter='XGraphAsync.*'
# Release: 8 tests passed. The failure test also passed 50 repeated runs.

cd Scripts
python3 setup.py config.build.test --build-dir /tmp/xgraph-review-tsan \
  --sanitizer on --sanitizer-types thread --benchmark off --examples off \
  --clangtidy off
# 68 of 69 tests passed. XGraphAsync.failed_completion_skips_dependents failed.
# Ten repeats of that test: 3 failed, 7 passed.

python3 setup.py config.build.test --build-dir /tmp/xgraph-review-asan \
  --sanitizer on --sanitizer-types address,undefined --benchmark off \
  --examples off --clangtidy off
# 69 tests passed.
```

Temporary programs, linked against each of those libraries, showed:

- delayed failure after callback registration reported success and cached the
  value;
- delayed failure of the default `wait()` path reported success and cached
  the value;
- an observer that took a mutex held by the thread waiting for `evaluate`
  blocked the evaluation;
- immediate completion with detached `submit` did not crash in 2,000
  iterations.

GitHub CLI was not logged in. Check-run status was read from the public
GitHub API.

Not run: Bazel, lint, clang-tidy, the full Release suite beyond the async
filter, installed-consumer tests, and the scheduler benchmarks.

## 6. Disposition

The incoming review's account of the architecture, CI counts, and remaining
roadmap matches this tree. The four asynchronous findings are real. Two of
them were reproduced here: late device failure reported as success, and an
observer deadlock under the scheduler mutex. The lifetime race is present in
the code and was not caught by the sanitizer runs above. The committed
failure test can pass or fail according to timing, which is why a green
Release or CI run is not enough.

The next implementation work should start with those asynchronous defects
and a deterministic regression test for late failure. This verification did
not change the library.
