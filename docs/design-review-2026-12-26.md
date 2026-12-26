# Graph design review, 2026-12-26

This review judges Graph's design from first principles, at commit `b6e2e9b`. It
changed no code. The five changes in section 2 are proposals, and none has been
decided.

**The core is sound, but the API is built around the wrong class.** A frozen
graph, one node per key and cheap scenario copies are the right ideas, and they
are well tested. The pricing engine in Instruments, the only consumer found,
evaluates only through `graph_session`. Yet 60% of the library's lines serve the
run modes of `graph_executor` and recursive key resolution. The executor is also
what keeps scenarios from running in parallel.

| Change | What it brings | Tried | Effect on callers |
| --- | --- | --- | --- |
| [2.1 One ready queue per executor](#21-one-ready-queue-per-executor) | 30 scenarios in 6.4 ms instead of 36 to 40 ms | Yes | None |
| [2.2 Pass inputs by reference](#22-pass-inputs-by-reference) | No copies of results, and clear type errors | Yes | None |
| [2.3 Evaluate only through the session](#23-evaluate-only-through-the-session) | Inputs, reuse and cancellation in one call | No | Removes API |
| [2.4 Let discovery return data](#24-let-discovery-return-data) | No depth limit; every missing key, with its path | Yes | New API, then removes the old one |
| [2.5 Report every node's outcome](#25-report-every-nodes-outcome) | No lost or hidden failures | No | Changes the status type |

Each finding says how it was established. **Run** means that a test program
showed it. **Read** means that it comes from reading the code. Section 6 lists
the checks and their limits. The test programs and the prototype are not part of
any repository.

## 1 What to keep

- **The frozen graph.** It never changes, so runs and scenarios can share it.
- **One node per key.** A curve that many trades use is computed once.
- **Sessions.** A scenario is a copy that shares every result it does not change.
  In a graph of 1,000 nodes, a copy takes 1.5 µs.
- **The tests.** They compare sessions with a full recomputation on random
  graphs. All 77 pass, also under ThreadSanitizer and under AddressSanitizer
  with UndefinedBehaviorSanitizer.

## 2 Recommended changes

### 2.1 One ready queue per executor

**Today (Run).** Each run starts one long task per thread
([graph_executor.cpp:593](../include/graph_executor.cpp#L593)), and the calling
thread sleeps until the run ends
([graph_executor.cpp:622](../include/graph_executor.cpp#L622)). The tasks keep
their threads even when the run has nothing ready. As a result:

- Concurrent runs on one executor mostly take turns, although their nodes are
  independent. The header forbids such runs
  ([graph_executor.h:79](../include/graph_executor.h#L79)). In the tests they gave
  correct results and no ThreadSanitizer report, but they saved little time.
- A run started inside a node waits for threads that the outer run holds, and
  hangs.
- Each finished node wakes every thread
  ([graph_executor.cpp:424](../include/graph_executor.cpp#L424)), so small nodes
  get slower as threads are added.

**Proposal.** Share the threads between runs, and let the calling thread work.

1. The executor owns `number_of_threads - 1` threads. The thread that calls
   `evaluate()` is the last one.
2. Each run keeps its own ready nodes, ordered by priority. The executor keeps a
   list of the runs that have some.
3. A free thread takes the most urgent node of the first run in the list and
   moves that run to the end, so that no run starves another.
4. The calling thread takes nodes of its own run only. A run started inside a
   node therefore always advances.
5. A thread that finishes a node goes on with the most urgent node that became
   ready. It queues the others and wakes at most one idle thread for each.

**Result (Run).** The engine priced 2,000 swaps on two curves, each calibrated to
15 quotes. Each of the 30 scenarios changed one quote. Every price matched a
single-threaded reference.

| 30 scenarios | 4 threads, today | 4 threads, prototype | 10 threads, today | 10 threads, prototype |
| --- | ---: | ---: | ---: | ---: |
| Session copies, one after another | 45 to 46 ms | 43 to 45 ms | 46 ms | 42 to 43 ms |
| Session copies on several threads, one executor | 44 to 46 ms | 13 ms | 36 to 40 ms | **6.4 ms** |
| A single-thread executor and a base session per thread | 19 to 20 ms | 18 ms | 10 ms | 9.5 ms |

The cost of scheduling a node that does nothing, in µs:

| Threads | 1 | 4 | 14 |
| --- | ---: | ---: | ---: |
| Chain of 1,000 nodes, per node, today | 0.12 to 0.13 | 0.34 to 0.35 | 3.6 to 6.5 |
| The same, prototype | 0.05 to 0.06 | 0.05 to 0.06 | 0.05 to 0.06 |
| Run of a single node, today | 4.3 | 10 | 40 |
| The same, prototype | 0.12 | 0.12 | 0.12 |

The gain is smaller when all nodes are independent: 0.20 µs instead of 0.26 µs
per node on 14 threads.

**What goes away.** Graph uses only `threaded_callback_queue` from Parallel.
Without that dependency, `parallel.h` leaves the public header
([graph_executor.h:20](../include/graph_executor.h#L20)), and an installed Graph
needs no second package. The Bazel files that support Parallel can go too, and so
can the `_Exit()` call in
[GraphTestMain.cpp](../Testing/Cxx/GraphTestMain.cpp#L42).

**Cost.**

- Graph owns about 180 lines of threading code.
- Every calling thread computes in addition to the executor's own threads, so
  many concurrent callers can use more threads than the machine has cores.
- A node may run on the calling thread, which then needs enough stack for it.

**Until then.** Give each calling thread a single-thread executor and a base
session of its own, as in the last row of the first table. One base cannot serve
them all, because a copied session keeps its executor
([graph_session.h:84](../include/graph_session.h#L84)). Waking the threads only
when a run ends is a three-line change that brings the chain on 14 threads down
to 1.0 µs per node. The tasks still keep their threads, so it does not help
concurrent runs.

### 2.2 Pass inputs by reference

**Today (Run).** Work receives a `std::vector<std::any>`
([graph_types.h:22](../include/graph_types.h#L22)), so the executor copies each
input for each consumer
([graph_executor.cpp:500](../include/graph_executor.cpp#L500)). Sixteen consumers
of one result make sixteen copies. Returning shared pointers avoids this, but
every author has to remember it. With GCC's standard library, copying a
`std::any` that holds a shared pointer also allocates memory.

When work reads an input with the wrong type, the status says only
`bad any cast`. It names neither the node nor the input.

**Proposal.** Give the work a view of its inputs.

```cpp
class node_inputs
{
public:
    std::size_t     size() const;
    const std::any& operator[](std::size_t i) const;

    // Throws if the input is missing or has another type.
    template <class T> const T& get(std::size_t i) const;

    // Copies every input, so that existing work still compiles.
    operator std::vector<std::any>() const;
};

using node_work = std::function<std::any(const node_inputs& inputs)>;
```

**Result (Run).** The backward pass of a sum, written as in
[TestGraphAad.cpp](../Testing/Cxx/TestGraphAad.cpp), copies every contribution
for every term today. Its time therefore grows with the square of the number of
terms.

| Terms | Today | View |
| ---: | ---: | ---: |
| 250 | 1.0 to 1.2 ms | 0.01 ms |
| 1,000 | 16 ms | 0.04 ms |
| 4,000 | 238 to 248 ms | 0.18 ms |

The error above now reads
`node "curve" reads input 0 ("quote EUR/6M") as int, but it holds double`. The
existing tests and the engine compiled without a change.

**Cost.** Work must not keep a reference to an input after it returns. Existing
work keeps making copies until it takes the view.

### 2.3 Evaluate only through the session

**Today (Run).** No call offers everything that a caller may need.

| Call | Input values | Reuses results | Frees results early | Can be cancelled |
| --- | --- | --- | --- | --- |
| `run` | No | No | No | No |
| `run_to` | No | No | Yes | No |
| `run_incremental` | Through its cache | By version stamp | No | No |
| `run_async` | No | No | No | Yes |
| `graph_session::evaluate` | Yes | Yes | No | No |

`run_incremental` can also return a wrong result and report success. After a
dependency changed while node ids and stamps stayed the same, it returned 10
where a full run returned 20. The [main guide](README.md) lists this hazard. A
session does not have it, because it belongs to one frozen graph.

**Proposal.** Make `evaluate()` the only way to run a graph.

- Give it a cancellation token, and an option to keep only the targets.
- Remove `run`, `run_to`, `run_incremental`, `run_async`, `cancel` and the
  version stamps.
- Remove `prune_to_sinks`, which only the tests call.

**Cost.** This removes public API and has not been tried. The engine uses none of
it. XSigma, from which Graph was extracted, was not available for this review.

### 2.4 Let discovery return data

**Today (Run).** A resolver asks for each dependency with a nested call to
`resolve()`, and the builder records the edges as these calls happen.

- The stack bounds the depth. A chain of 365 daily steps exceeds the default
  limit of 100
  ([keyed_graph_builder.h:77](../include/keyed_graph_builder.h#L77)) when it is
  requested from the top. The same chain succeeds when it is requested from the
  bottom.
- Recursion is the reason for the code that tracks keys in progress, remembers
  failures and unwinds
  ([keyed_graph_builder.h:358](../include/keyed_graph_builder.h#L358)).
- A resolver that falls back to another key keeps the inputs of its first
  attempt. After trying A1 and A2 and then using C, input 0 was A1.
- With `resolve_with_discovery()`, listing a key twice gives two inputs if one
  pass returns both, and one input if two passes do.
- A second resolver for a key that has a node is ignored without a warning.

The engine already works around this style. Each of its rules computes the list of
keys it needs and then requests them in a loop. It keeps its own record of the
missing keys, and wraps its keys because the builder takes no hash function.

**Proposal.** A rule returns what a key needs, and one loop does the walking.

```cpp
template <class Key> struct recipe
{
    std::string      name_;
    std::vector<Key> needs_;  // the inputs of the work, in this order
    node_work        work_;   // without work and needs, the key is an input
};

// rule(key) returns std::optional<recipe<Key>>, empty if the key has no rule.
auto found = graph::discover<key, key_hash>({target}, rule);
```

The result holds the graph, the node of each key, every key without a rule with a
path that leads to it, and the keys on a cycle if there is one. The rule is
called once per key.

The main guide asks for the same boundary under "Separate topology, discovery and
execution": discovery returns a description, and only the library records edges.
This version needs neither the operation catalog nor the planner proposed there.

**Result (Run).** The prototype has 161 lines of code, against 289 in
`keyed_graph_builder.h`, not counting comments. It discovered a chain of a
million keys in 0.11 s. Moving the engine to it made the engine's source file 75
lines shorter. The engine's 16 tests passed, including those for missing rules
and cycles.

**Cost.** A rule can no longer request a key, see it fail and try another. It must
first check whether the key has a rule, as the engine does for optional
forecasts.

### 2.5 Report every node's outcome

**Today (Run).**

- With two independent failures, timing decides which one is reported, and the
  other is lost. In 2,000 runs, one was reported 1,655 times and the other 345
  times.
- If a run is cancelled after a node failed, the status says only that the run
  was cancelled
  ([graph_executor.cpp:187](../include/graph_executor.cpp#L187)).
- The message is the text of the exception
  ([graph_executor.cpp:408](../include/graph_executor.cpp#L408)). The engine
  passes on only this text, so its error does not name the node.
- A target outside the graph is reported as a failed node
  ([graph_executor.cpp:285](../include/graph_executor.cpp#L285)). After a
  success, `failed_node()` returns 0, which is a valid id.
- Ignoring a status compiles without a warning.

**Proposal.** Return one outcome for each node that failed, was skipped or was
cancelled, in node order and with the original exception. Give an invalid target
a code of its own. Mark the status types `[[nodiscard]]`.

**Cost.** This changes the status type and has not been tried.

### 2.6 How the changes fit together

This is a sketch, and the names are open.

```cpp
auto found = graph::discover<key, key_hash>({price}, rule);

graph::graph_executor executor(options);  // one for the whole process
graph::graph_session  base(found.graph_, executor);
base.set_input(*found.find(quote), 0.021);
base.evaluate({*found.find(price)});

graph::graph_session scenario = base;     // may be evaluated on another thread
scenario.set_input(*found.find(quote), 0.022);
const auto report = scenario.evaluate({*found.find(price)}, {.stop = token});
```

## 3 Smaller findings

| Finding | Basis | Fix |
| --- | --- | --- |
| Headers are installed to `include/Graph`, but the exported target points to `include` ([CMakeLists.txt:197](../include/CMakeLists.txt#L197)). `#include "graph_builder.h"` fails even when Parallel is installed. | Run | Export the right directory, and test a build against an installed copy |
| A node with dependencies but no work builds, then fails at run time with `std::bad_function_call`. | Run | Reject it in `build()` |
| If starting the tasks of a run throws part-way ([graph_executor.cpp:593](../include/graph_executor.cpp#L593)), those already started use variables that no longer exist. | Read | Solved by 2.1 |
| Edges are stored twice ([dependency_graph.h:49](../include/dependency_graph.h#L49)), and `id_range` does not work in a range-based `for`. | Read | Keep the packed arrays and return `std::span` |
| CI has no ThreadSanitizer job. | Read | Add one; the tests already pass under it |
| [README.md](../README.md#L59) shows a Bazel test command, but there is no Bazel test target. | Read | Correct the example |
| The 12 links to rules and skills in [CLAUDE.md](../CLAUDE.md) point to files that do not exist. | Run | Add the files or remove the links |
| Lines 291 to 574 of the [main guide](README.md), almost half of it, describe a redesign that is postponed. | Read | Move them out, or drop them if 2.4 is adopted |

## 4 What to leave alone

- **The scheduling priority.** The longest path to a result is a good order.
- **Session costs that grow with the graph.** An update that affects one node
  takes 6 to 9 µs in a graph of 1,000 nodes and 0.15 to 0.18 ms in one of
  100,000. The engine's graph has 46 nodes.
- **Unchanged results.** Skipping the nodes after a result that did not change
  needs comparable values, and no measurement asks for it yet.
- **Typed handles and stronger node ids.** A session accepts the id of a node from
  another graph and sets the wrong input (Run). Preventing this would complicate
  every call, and the errors of 2.2 cover most mistakes with types.

## 5 Suggested order

1. **2.1 and 2.2**, in either order. They change nothing for callers. 2.1 delivers
   "Run scenarios in parallel" from the
   [next steps](design-and-pricing-integration.md#6-next-steps). Add the
   ThreadSanitizer job first.
2. **2.4**, as a new header beside the old one. Move the engine, then remove
   `keyed_graph_builder`.
3. **2.3 and 2.5** together, because both change what `evaluate()` takes and
   returns.

The fixes in section 3 can happen at any time. Before removing any API, check
what XSigma uses.

## 6 What was checked

| Check | Result |
| --- | --- |
| Unmodified library: Release, ThreadSanitizer, AddressSanitizer with UndefinedBehaviorSanitizer | 77 of 77 tests passed in each, without a report |
| Prototype of 2.1, 2.2 and 2.4: the same three builds | 77 of 77 tests passed in each, without a report |
| Engine on the unmodified library, on the prototype, and with its discovery moved to 2.4 | 16 of 16 tests passed in each |
| Runs nested five levels deep on 1, 2, 4 and 8 threads, prototype of 2.1 | All finished with the right results, without a ThreadSanitizer report |

The engine was Instruments `cf5db68` with Market `bf5b19c`. Timings are medians
from a Release build with Clang 23 on one 14-core Apple silicon Mac. Ranges cover
two to five runs. Compare timings only within this review: a change of one ESTR
quote now takes about 2.5 ms on four threads, against 5.0 to 5.2 ms in
[section 4.4 of the design guide](design-and-pricing-integration.md#44-measured-with-calibrated-curves).

Limits:

- The tests ran only on macOS with Clang. GCC, Linux, Windows, Bazel and
  clang-tidy were not run.
- The prototype shows that the design works. It is not production code.
- The proposals in 2.3 and 2.5 have not been tried.
- Only one consumer was available.
