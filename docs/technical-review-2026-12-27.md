# XGraph — Updated technical review

Reviewed on 27 December 2026

- Repository: [KhwarizmiAnalytix/Graph](https://github.com/KhwarizmiAnalytix/Graph)
- Branch: `main`
- Latest commit: `3e95f80`
- Previous review baseline: `d50bfb2`
- Seven new commits since the previous review.

The project has made substantial progress towards the objective: a standalone,
high-performance computational dependency graph that can serve XSigma as well
as other pricing and numerical libraries.

A later local verification of this review is in
[technical-review-verification-2026-12-27.md](technical-review-verification-2026-12-27.md).
That note compiles and runs the same commit. This file is the review itself,
including the diagrams that belong with it.

## 1. Changes since the previous review

| Commit | Change | Importance |
| --- | --- | --- |
| `572ede2` | Unified session evaluation and shared scheduler | Critical |
| `b9968fd` | Embedding into C++-only projects on Linux | High |
| `2cf454b` | Updated design review and implementation progress | Medium |
| `75c53da` | Local graph viewer for dependencies and execution | High |
| `a7e73b7` | Simplified submodule checkout and Bazel dependencies | Medium |
| `ca4ac58` | Viewer lint corrections | Low |
| `3e95f80` | Asynchronous GPU execution through external completion hooks | Critical |

## 2. Latest CI status

| Result | Count |
| --- | ---: |
| Successful | 36 |
| Cancelled | 3 |
| Skipped | 2 |
| Failed | 0 |

41 GitHub status checks on the latest commit.

| Validation | Status |
| --- | --- |
| Linux GCC and Clang | Passed |
| Windows MSVC, Clang and Clang-CL | Passed |
| Linux ThreadSanitizer | Passed |
| Linux installed and embedded consumer | Passed |
| Windows installed and embedded consumer | Passed |
| Code coverage jobs on all three platforms | Passed |
| macOS installed and embedded consumer | Cancelled |
| macOS Xcode Release | Cancelled |
| Lint and lint policy | Skipped |

This is a clear improvement. The external-consumer tests and ThreadSanitizer
verification, which were missing from the CI matrix in the previous review,
are now present.

The commit has no explicitly failed check, although GitHub marks it as not
fully successful because of the cancelled jobs.

[View the latest GitHub Actions validation.](https://github.com/KhwarizmiAnalytix/Graph/commit/3e95f80)

## 3. Progress against the previous development plan

The biggest improvement is that most of the previously proposed architectural
changes have now been implemented, rather than remaining design proposals.

| Previous recommendation | Current status |
| --- | --- |
| Remove dependency on XSigma | Done |
| Hide the Parallel implementation from consumers | Done |
| Support standalone installation | Done |
| Support embedding in C++-only projects | Done |
| Unify evaluation through sessions | Done |
| Share one scheduler across concurrent evaluations | Done |
| Allow external thread pools | Done |
| Pass node inputs by reference | Done |
| Integrate ordinary C++ functions through `call()` | Done |
| Support move-only results through shared ownership | Done via adapter |
| Iterative dependency discovery | Done |
| Custom key hash and equality types | Done |
| Per-node failure reporting | Done |
| Early release of intermediate results | Done |
| Execution visualization | Added |
| Asynchronous device execution | Needs correction |
| Strict global thread budget | Remaining |
| Stronger node identity | Remaining |
| External pricing-library integration tests | Partial |
| Stable public release | Pending |

Sources: updated design review and current implementation.

## 4. Review of the new architecture

**Library-independent architecture.** XSigma, QuantLib and other numerical
libraries can supply their own functions, keys and execution infrastructure.
QuantLib integration remains to be demonstrated.

The new architecture has the right separation of responsibilities.

| Component | Responsibility |
| --- | --- |
| `xgraph_builder` | Explicit graph construction |
| `xgraph_discovery` | Automatic dependency discovery |
| `xgraph_dependency_graph` | Graph structure and topology |
| `xgraph_node_inputs` | Access to dependency values without payload copies |
| `xgraph_call` | Adaptation of existing C++ functions |
| `xgraph_session` | Inputs, cached results and incremental evaluation |
| `xgraph_executor` | Parallel scheduling |
| `xgraph_completion` | Asynchronous completion |
| `xgraph_passes` | Graph algorithms and liveness analysis |
| `xgraph_trace` | Execution recording and visualization outside the core |

```mermaid
flowchart TB
    subgraph consumers["Consuming libraries"]
        xsigma["XSigma"]
        quantlib["QuantLib"]
        other["Other numerical libraries"]
    end

    subgraph public["Public construction and evaluation"]
        discovery["xgraph_discovery"]
        builder["xgraph_builder"]
        call["xgraph_call"]
        session["xgraph_session"]
    end

    subgraph core["Frozen graph and execution"]
        graph["xgraph_dependency_graph"]
        inputs["xgraph_node_inputs"]
        executor["xgraph_executor"]
        completion["xgraph_completion"]
        passes["xgraph_passes"]
    end

    trace["xgraph_trace / viewer<br/>outside the core"]

    xsigma --> discovery
    quantlib --> builder
    other --> call
    discovery --> builder
    call --> builder
    builder --> graph
    session --> graph
    session --> executor
    executor --> inputs
    executor --> completion
    executor --> passes
    executor -.-> trace
    session -.-> trace
```

I would retain this architecture. Another major architectural rewrite is no
longer necessary.

### 4.1. Shared scheduler — substantial improvement

Previously, a graph execution occupied workers even when it had no remaining
ready tasks.

The implementation now provides:

- Independent execution state for each evaluation.
- Ready queues shared through a common scheduler.
- Calling-thread participation.
- Critical-path-based node priority.
- Support for concurrent scenario evaluations.
- Support for nested evaluations.
- Optional caller-supplied task submission.

Using a callback rather than forcing implementations of a large executor
interface is a particularly good design choice.

For example, an external library can connect its existing worker pool using:

```cpp
xgraph::xgraph_executor_options options;

options.number_of_threads = 8;

options.submit = [&](std::function<void()> task) {
    existing_pool.enqueue(std::move(task));
};
```

XGraph does not need to know whether the underlying implementation is oneTBB,
Parallel or a proprietary bank scheduler.

#### Reported performance improvements

The updated design document contains measurements against the previous
commit, on a 14-core Apple Silicon machine.

Repository-reported timings, Release build:

| Case | Before | After | Change |
| --- | ---: | ---: | ---: |
| 1,000-node dependency chain | 7.4–8.6 µs/node | 0.076 µs/node | ~105× |
| Single-node evaluation | 45–49 µs | 0.30–0.31 µs | ~154× |
| 1,000 independent nodes, 4 threads | 0.35–0.37 µs/node | 0.22 µs/node | ~1.6× |

The reported 76 nanoseconds per node for a dependency chain is excellent and
meets the indicative 100 ns target from the previous roadmap.

However, these measurements precede the latest asynchronous execution
changes. The portfolio scenario benchmark has also not been repeated on the
committed scheduler. Both should be repeated before making performance
guarantees.

### 4.2. Unified sessions — correct decision

Removing the numerous execution methods and consolidating evaluation through
`xgraph_session` was justified.

In particular, removing `run_incremental()` eliminates the previously
identified risk of accidentally reusing cached values for a different graph
with identical node IDs and version stamps.

The separation is now much clearer:

| Object | State |
| --- | --- |
| Graph | Shared computation structure |
| Executor | Shared execution infrastructure |
| Session | Individual market or computation state |
| Scenario | Copy of a session with modified inputs |

```mermaid
flowchart LR
    graph["Graph<br/>shared computation structure"]
    executor["Executor<br/>shared execution infrastructure"]
    session["Session<br/>market or computation state"]
    scenarioA["Scenario A<br/>copied session, shocked inputs"]
    scenarioB["Scenario B<br/>copied session, shocked inputs"]

    graph --> session
    executor --> session
    session --> scenarioA
    session --> scenarioB
```

This is exactly what is needed for market-data shocks, portfolio valuation,
calibration, stress testing and sensitivity calculations.

The session invalidation implementation also accounts for intermediate values
that have been released, rather than incorrectly stopping invalidation at an
empty cache slot.

### 4.3. Function adaptation — good for external libraries

The new `xgraph_call.h` makes the integration considerably more natural.

An ordinary numerical function such as:

```cpp
double price(
    const Trade& trade,
    const DiscountCurve& curve
);
```

can now be adapted using:

```cpp
auto work = xgraph::call(price);
```

The original pricing function does not need to inherit from XGraph classes or
receive graph-specific arguments.

This is strategically important if you integrate:

- XSigma
- QuantLib
- Open Source Risk Engine
- Proprietary bank pricing libraries
- Numerical solvers
- Linear algebra libraries
- Automatic differentiation libraries

There are some remaining limitations: overloaded functions, generic lambdas
and non-const callable objects are not directly supported by `call()`.
Move-only results are supported by wrapping them in shared pointers, rather
than through a universal move-only value container.

These are acceptable limitations for an initial release.

### 4.4. Dependency discovery — much improved

The new `xgraph_discovery.h` replaces recursive resolution with an iterative
implementation.

A rule returns a recipe containing:

- Node name.
- Ordered dependencies.
- Computation function.

The discovery engine manages traversal, missing keys and cycle detection.

This removes the previous arbitrary recursive-depth limitations and the
problems associated with registering dependencies as side effects of
recursive function calls.

Importantly, the meaning of the dependency keys remains entirely under the
control of the consumer. A pricing library can define keys for curves, trades
or market data, while another application can use matrix, solver or
simulation identifiers.

## 5. Critical findings in the latest asynchronous execution implementation

This is where I would concentrate the next development effort.

The overall design of asynchronous completion is correct. The
implementation, however, has several issues that should be resolved before
production use.

### P0.1. A failed GPU operation can be reported as successful

**Critical correctness issue**

File: `src/xgraph_executor.cpp`, `run_state::arm_async()`.

The completion callback currently contains:

```cpp
if (!done->ready()) {
    done->wait();
}
```

However, the public `device_completion` contract states that `ready()`
returns true when device work has finished, whether successfully or
unsuccessfully.

It is `wait()` that reports an error by throwing.

The following sequence is therefore possible:

1. A node launches a GPU calculation.
2. The calculation fails asynchronously.
3. The completion callback is invoked.
4. `ready()` returns true.
5. `wait()` is skipped.
6. The scheduler records the node as successful.
7. Its result can be cached and consumed by dependent nodes.

```mermaid
sequenceDiagram
    participant Node as Async node
    participant GPU as Device work
    participant CB as Completion callback
    participant Sched as Scheduler
    participant Dep as Dependent node

    Node->>GPU: launch
    GPU-->>CB: finished with failure
    CB->>GPU: ready()
    GPU-->>CB: true
    Note over CB: wait() is skipped
    CB->>Sched: record success
    Sched->>Dep: cached result
```

For a pricing library, this could produce incorrect prices, sensitivities or
risk calculations rather than a visible exception.

#### Recommended correction

After completion notification, always retrieve or validate the completion
outcome.

The immediate correction is:

```cpp
try {
    done->wait();
} catch (...) {
    error = std::current_exception();
}
```

A better long-term solution is to let the callback receive an explicit
success or failure result.

#### Required regression test

The existing `failed_completion_skips_dependents` test calls `done->fail()`
immediately after starting the evaluation. It does not guarantee that the
scheduler has registered the completion callback first.

Consequently, it can pass by testing the already-completed failure path
instead of the delayed failure path.

Add a deterministic test that waits until registration is complete, triggers
the failure, then verifies:

- The device node is marked failed.
- Dependents are skipped.
- Independent nodes continue.
- The failed value is not cached.

### P0.2. Potential asynchronous lifetime race

**Critical concurrency risk**

The asynchronous node registers its completion callback inside `invoke()`,
before `execute_node()` has finished processing the dependencies.

A completion callback may run immediately or on a backend thread.

In that situation, `complete_async()` can release successors and increment
the completed-node count while the original launching worker is still
accessing the evaluation state.

Because `run_state` is allocated on the evaluation caller's stack, early
completion can potentially allow evaluation to return while another worker
still references that state.

This creates a possible use-after-free or race condition.

```mermaid
sequenceDiagram
    participant Launch as Launch worker
    participant CB as Completion callback
    participant Caller as Evaluation caller

    Launch->>Launch: invoke() registers callback
    CB->>CB: complete_async() releases successors
    CB->>Caller: last node finished
    Caller->>Caller: evaluate() returns, run_state destroyed
    Launch->>Launch: execute_node() still uses run_state
```

#### Recommended correction

Use an explicit asynchronous node state machine.

Finalization must occur only after both conditions hold:

- The launch worker has finished its bookkeeping.
- The actual asynchronous operation has completed.

I would validate this with AddressSanitizer and ThreadSanitizer, especially
with immediate callbacks, external submission that executes inline, and very
short device operations.

### P0.3. Observer callbacks executed under the scheduler mutex

**High priority**

The new `complete_async()` function acquires the scheduler mutex and invokes
the node-event observer before releasing it.

A user-supplied observer could:

- Perform slow logging.
- Acquire another mutex.
- Trigger another graph evaluation.
- Interact with an external application.

This introduces potential deadlocks and unnecessary contention across
otherwise unrelated evaluations.

Recommendation: record the state transition under the scheduler lock, but
execute consumer callbacks outside it. Preserve ordering and evaluation
lifetime explicitly.

### P0.4. Asynchronous registration failures need stronger guarantees

If registering a completion callback throws, the system must distinguish:

- Device operation failed.
- Callback registration failed.
- Operation is still running.
- Callback was registered despite an exception.
- Completion was already delivered.

These are not equivalent conditions.

A robust asynchronous contract needs exactly-once finalization and a clear
ownership model for both the execution state and device resources.

## 6. GPU execution: is the design direction correct?

Yes. I would keep GPU orchestration in XGraph, but not GPU computation.

I particularly like that the new `device_completion` interface has no direct
dependency on CUDA, Metal or another GPU API.

That means XGraph can potentially orchestrate computations implemented in
your LinearAlgebra and ParallelCommunicator repositories without being tied
to either.

### Responsibility boundary

| Functionality | XGraph | External library |
| --- | --- | --- |
| Dependency scheduling | ✓ | |
| Parallel CPU execution | ✓ | Can provide threads |
| Tracking asynchronous operations | ✓ | |
| Launching GPU kernels | | ✓ |
| CUDA/HIP streams | | ✓ |
| GPU memory allocation | | ✓ |
| Tensor operations | | ✓ |
| Host/device transfers | | ✓ |
| Device selection | | ✓ |
| MPI communication | | ✓ |
| Incremental computation | ✓ | |

This is the right division.

### Additional GPU-related work

| Improvement | Priority |
| --- | --- |
| Correct asynchronous error propagation | P0 |
| Guarantee completion-state lifetime | P0 |
| Support asynchronous work in discovery recipes | P1 |
| Add resource limits for in-flight operations | P1 |
| Separate blocking completion waits from CPU workers | P1 |
| Test a real CUDA or other device backend | P1 |
| Document GPU memory ownership | P1 |
| Measure mixed CPU/GPU workloads | P1 |
| Stream-aware optimization | P2 |

Currently, a discovery recipe accepts synchronous `node_work`, whereas
asynchronous nodes are constructed through `add_async_node()`. These two
construction paths should become consistent.

Also, the default completion implementation blocks while waiting, and
completion waiters can be submitted directly to the CPU pool. Therefore, the
current architecture does not guarantee that all CPU workers remain
available during device execution.

I would generalize the concept eventually from `device_completion` to
`completion_handle`. The same mechanism could then support asynchronous I/O,
remote pricing services, MPI operations and other external computations.

I would not make PyTorch, CUDA or ParallelCommunicator mandatory XGraph
dependencies.

## 7. Graph viewer

**Excellent addition**

The local viewer introduced in `75c53da` is highly relevant for professional
pricing infrastructure.

The implementation is located under `Examples/viewer` and includes a C++
trace recorder and a local web application.

Most importantly, it consumes the public XGraph interface, rather than
requiring GUI functionality inside the scheduler.

A graph viewer could eventually display a pricing calculation like this:

```mermaid
flowchart TB
    quotes["Market quotes<br/>Cached"]
    curve["Discount curve<br/>Cached"]
    trade["Trade terms<br/>Recomputed"]
    gpu["GPU price<br/>Failed"]
    risk["Delta / risk<br/>Skipped"]
    hedge["Independent hedge<br/>Recomputed"]

    quotes --> curve
    curve --> gpu
    trade --> gpu
    gpu --> risk
```

Illustrative pricing dependency visualization — proposed usage, not a
screenshot of the current application. The four labels are the states the
viewer should eventually distinguish: cached, recomputed, failed and skipped.

### Recommended viewer development

1. Display execution time for each node.
2. Highlight cache hits and invalidated nodes.
3. Display the critical path.
4. Filter by scenario and evaluation ID.
5. Show CPU execution versus asynchronous device waiting.
6. Compare two executions.
7. Display failure propagation and original error messages.
8. Export traces to Chrome Trace or Perfetto formats.
9. Support large graphs with filtering and clustered nodes.

The current trace model represents one captured run. It should eventually
support multiple concurrent runs without mixing their events.

For commercial pricing deployments, exported traces should avoid exposing
confidential trade data or market values unless explicitly requested.

## 8. Remaining architectural improvements

### 8.1. Control total CPU concurrency

The current executor creates up to `number_of_threads - 1` helpers, and each
calling thread participates in its evaluation.

With eight configured threads and ten concurrent callers, execution can
therefore involve up to seventeen participating threads before considering
external asynchronous waiters or nested BLAS threads.

For a bank pricing library this matters because there may already be:

- Portfolio-level parallelism.
- Scenario-level parallelism.
- Graph-level parallelism.
- MKL or OpenMP parallelism.
- GPU execution.

I recommend introducing an optional shared concurrency budget, rather than
another thread-pool implementation.

### 8.2. Protect graph identity

Node IDs are ordinary numeric identifiers local to a graph.

A node ID from graph A can accidentally be passed to a session belonging to
graph B. If it is within range, the wrong input could be modified without
detection.

A low-cost improvement would be optional checked handles:

```cpp
struct node_handle {
    graph_id graph;
    node_id node;
};
```

Internally, the scheduler can continue using compact numeric IDs, preserving
performance.

### 8.3. Session lifetime and executor ownership

`xgraph_session` still stores a raw pointer to its executor.

This creates a lifetime requirement: the executor must outlive the session
and its evaluations.

It would be more flexible to allow an executor to be supplied at evaluation
time, particularly when the same graph or session needs to be evaluated
using different thread pools.

This is not urgent, but it is worth considering before stabilizing the public
API.

### 8.4. Batch input updates

For a pricing library with thousands of market-data quotes, updating every
quote independently may cause repeated traversal of the same dependency
subgraph.

Consider adding:

```cpp
session.set_inputs(updates);
```

The implementation should combine the affected nodes, perform one
invalidation pass and commit the input updates consistently.

This would be particularly valuable for yield-curve calibration, historical
scenario generation and large market-data refreshes.

### 8.5. Prove genuine third-party integration

A successful standalone CMake consumer is necessary, but it does not
demonstrate that a complex third-party pricing library can safely use
XGraph.

I would add three reference integrations.

| Integration | What it demonstrates |
| --- | --- |
| XSigma/Instruments | Existing portfolio pricing |
| QuantLib | Independent pricing-library interoperability |
| Standalone linear algebra | Independence from finance entirely |

The QuantLib example should explicitly address mutable lazy objects,
evaluation-date state, thread-local configuration and thread safety.

The updated repository design report mentions successful tests with
Instruments, but it also states that the public XSigma repository has its own
graph implementation and does not yet consume this standalone library.

## 9. XGraph compared with other established frameworks

The following is a qualitative architectural comparison, not a benchmark.

| Capability | XGraph | Taskflow | oneTBB Flow Graph | PyTorch |
| --- | --- | --- | --- | --- |
| Generic C++ computations | Yes | Yes | Yes | Mainly tensor workloads |
| Persistent computation sessions | Yes | Not a dedicated feature | Not a dedicated feature | Different execution model |
| Selective downstream recalculation | Yes | Application-managed | Application-managed | Not a general session feature |
| Automatic dependency discovery from keys | Yes | Application-managed | Application-managed | Different graph-capture mechanism |
| External function integration | Yes | Yes | Yes | Via operators and extensions |
| Parallel execution | Yes | Yes | Yes | Yes |
| Scenario-based cache sharing | Yes | Application-managed | Application-managed | Not a dedicated feature |
| Asynchronous GPU execution | Generic hooks, needs hardening | Supported integrations | Async integration mechanisms | Native device runtime |
| Native automatic differentiation | No | No | No | Yes |

XGraph's most interesting differentiator is the combination of:

Dependency discovery + persistent sessions + selective invalidation +
scenario sharing + generic function execution.

That combination is especially suitable for pricing and risk systems. It
should remain the central objective instead of positioning XGraph as a
replacement for PyTorch or every general-purpose task scheduler.

## 10. Revised development plan

Most of the previous roadmap can now be closed. I recommend focusing on the
following priorities.

### Remaining development checklist

0 / 19

#### P0 — Correctness and stability

- [ ] Fix asynchronous failure propagation
- [ ] Eliminate completion and launch lifetime races
- [ ] Move observer callbacks outside scheduler locks
- [ ] Define exactly-once asynchronous completion semantics
- [ ] Add deterministic asynchronous concurrency tests

#### P1 — Production readiness

- [ ] Implement an optional global concurrency budget
- [ ] Support asynchronous work in dependency discovery
- [ ] Bound in-flight device operations and completion waiters
- [ ] Repeat scheduler and portfolio benchmarks
- [ ] Add QuantLib and non-financial integration examples
- [ ] Add batch input updates
- [ ] Improve trace and multi-scenario diagnostics

#### P2 — Distribution and maturity

- [ ] Add graph-aware checked node handles
- [ ] Review session/executor ownership
- [ ] Version the trace format
- [ ] Complete macOS consumer CI
- [ ] Enable reliable lint checks
- [ ] Publish a versioned release and migration guide
- [ ] Clarify commercial distribution terms

### Recommended implementation sequence

| Phase | Scope | Indicative effort |
| --- | --- | --- |
| 1 | Asynchronous correctness and lifetime | 2–4 days |
| 2 | CPU concurrency and GPU resource management | 2–4 days |
| 3 | External pricing-library validation | 3–5 days |
| 4 | Performance and memory benchmarks | 2–3 days |
| 5 | API stabilization and release | 2–3 days |
| Total | Core production-readiness programme | 11–19 days |

These estimates are engineering estimates, not measured development
durations.

## 11. Updated evaluation

| Assessment | Score |
| --- | ---: |
| Overall | 8.8 / 10 |
| Previous review | 8.0 / 10 |
| Change | +0.8 points |
| Architectural design | 9.5 |
| Independence from XSigma | 9.5 |
| Dependency discovery | 9.2 |
| Incremental evaluation | 9.2 |
| CPU scheduling | 9.1 |
| Performance engineering | 9.0 |
| Build and portability | 9.0 |
| Observability | 8.5 |
| External integration evidence | 7.5 |
| Asynchronous GPU robustness | 6.5 |
| Production readiness | 8.0 |

Qualitative engineering assessment, not an independently measured benchmark
or certification.

## Final recommendation

XGraph is now much closer to what I would expect from a professional
computational graph infrastructure library for investment banks and
numerical systems.

The session redesign, reference-based input access, iterative discovery and
shared scheduler were the most important changes. They are now in place.

I would stop adding major features temporarily and concentrate on:

1. Asynchronous execution correctness.
2. Resource management and concurrency limits.
3. Real external-library integration.
4. Reproducible performance measurements.
5. Public API stabilization.

I would keep pricing, market data, calibration, AAD, tensor computation and
distributed communication outside the XGraph core. They should consume
XGraph rather than become part of it.

The architecture is now largely mature. The remaining challenge is
production robustness.

**Review limitation:** the original review verified the latest GitHub
commit, CI results, updated design documents and the relevant C++ source and
test files through GitHub. Direct repository cloning was unavailable because
of a certificate-validation error, so that review did not independently
compile or execute the latest revision. The asynchronous findings were based
on source-code inspection and were to be confirmed with the proposed
deterministic regression tests. No repository files were modified by that
review.

The later local verification is in
[technical-review-verification-2026-12-27.md](technical-review-verification-2026-12-27.md).
