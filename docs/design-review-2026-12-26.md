# XGraph design review, 2026-12-26

This review judges the library at commit `b6e2e9b` against one goal: it is a
standalone library that any C++ project can use, and XSigma is only one of its
consumers. The library was still called Graph at that commit. The review uses
its new name, XGraph, and its links to lines of code lead to that commit. It
replaces the version published earlier the same day (`b85f5b5`), which did not
assume this goal.

The owner has since made three decisions, and the code follows them:

- **Name.** The library and its package are called XGraph, and the namespace is
  `xgraph` ([1.5](#15-the-name-and-the-licence)). The repository takes the same
  name.
- **Parallel.** The one part of Parallel that XGraph uses, its task queue, is
  compiled into XGraph. Users of XGraph need no second library
  ([1.2](#12-make-xgraph-usable-from-outside)).
- **Layout.** Public headers are in `include/` and sources in `src/`.

The other changes below were proposals. What has been done since is listed under
Progress.

**The code and the package are now close to the goal, but the API is not.** The
library contains no financial type, accepts any key type and asks nobody to
inherit from its classes. Other projects can use an installed copy, which was
impossible at `b6e2e9b`. But the API is built around the wrong class, and
scenarios that share an executor hardly run in parallel.

| Change | What it brings | Tried | Effect on callers |
| --- | --- | --- | --- |
| [1.2 Make XGraph usable from outside](#12-make-xgraph-usable-from-outside) | Other projects can install or embed XGraph | Largely done | New names |
| [2.1 One ready queue per executor](#21-one-ready-queue-per-executor) | 30 scenarios in 6.5 ms instead of 36 to 40 ms; threads from any library | Yes | None |
| [2.2 Pass inputs by reference](#22-pass-inputs-by-reference) | Ordinary functions as nodes; no copies; clear type errors | Yes | None |
| [2.3 Evaluate only through the session](#23-evaluate-only-through-the-session) | Inputs, reuse and cancellation in one call | No | Removes API |
| [2.4 Let discovery return data](#24-let-discovery-return-data) | No depth limit; every missing key, with its path | Yes | New API, then removes the old one |
| [2.5 Report every node's outcome](#25-report-every-nodes-outcome) | No lost failures; callbacks that suit logging and profiling | No | Changes the status type and the callbacks |

Each finding says how it was established. **Run** means that a test program
showed it. **Read** means that it comes from reading the code. Section 6 lists
the checks and their limits. Apart from the two build tests of 1.2, the test
programs and the prototype are not part of any repository.

## Progress on 2026-12-26

The text below this section describes the library before this work.

| Item | State |
| --- | --- |
| 1.2 Make XGraph usable from outside | Done. The installed and embedded tests passed in CI on Linux, macOS and Windows at `b9968fd`. A C++-only host can embed XGraph. Unused finders and tools removed, helpers renamed to `xgraph_` |
| 1.3 Keep pricing and XSigma out of the repository | The guide is rewritten and the pricing design moved to `docs/pricing-on-xgraph.md` in Instruments, where it is not yet committed. This review still discusses both |
| 2.1 One ready queue per executor | Done |
| 2.2 Pass inputs by reference | Done |
| 2.3 Evaluate only through the session | Done. The four `run` calls, `cancel()`, the version stamps and `prune_to_sinks` are removed |
| 2.4 Let discovery return data | Done as `xgraph_discovery.h`. `xgraph_keyed_builder` is removed |
| 2.5 Report every node's outcome | Done. `on_node_event` replaces the old callbacks |
| 3 Smaller findings | Done, except the one below |
| 1.5 Name | Done in the code. The GitHub repository is still called `Graph` |
| 1.5 Licence | Open, for the owner |

In CI at `b9968fd`, no job that ran had a failing step. The workflows are still
marked as failed, because GitHub found no runner for four macOS jobs, which were
cancelled before they started. The lint job was skipped.

The links in `CLAUDE.md` to missing rules and skills are removed. One finding of
section 3 remains: the lint policy checks belong to the lint tool's own
repository.

Before the API removals, the public XSigma repository was checked at `89848c5`.
It has its own graph library and does not use this one. Private repositories
were not checked. The engine in Instruments has moved to the new interfaces.

After the removals, the 58 remaining C++ tests pass in shared, static,
ThreadSanitizer and UndefinedBehaviorSanitizer with AddressSanitizer builds, and
the 23 Python tests pass. The engine's 17 tests pass against a source tree and an
installed copy, also under both sanitizer builds.

The scheduler was compared with `d50bfb2` in a Release build on one 14-core
Apple silicon Mac, in µs per node that does nothing (two runs):

| Case | Before | After |
| --- | ---: | ---: |
| Chain of 1,000 nodes, 14 threads | 7.4 to 8.6 | 0.076 |
| One-node run, 14 threads | 45 to 49 | 0.30 to 0.31 |
| 1,000 independent nodes, 4 threads | 0.35 to 0.37 | 0.22 |

The 30-scenario timing of 2.1 was not repeated.

## 1 The goal

### 1.1 Where XGraph stands

"Today" includes the three decisions.

| Principle | Today | See |
| --- | --- | --- |
| No financial types | Yes, in the code. Header comments, four of the seven test files and most of the documentation use pricing examples | 1.3 |
| Needs only the C++ standard library | Yes. The task queue taken from Parallel is compiled in | 1.2 |
| Can be installed or embedded anywhere | Installed, yes. Embedded, only in a project that also enables C | 1.2 |
| Can use the threads of another library | No | 2.1 |
| Calls ordinary functions | No. Work must read and return `std::any` | 2.2 |
| Accepts any result type | Only types that can be copied | 2.2 |
| Accepts any key type | Yes, but without a choice of hash or equality | 2.4 |
| Needs no inheritance from its classes | Yes | |
| Shares frozen graphs safely | Yes | |
| Keeps changing state in sessions only | Not with `run_incremental`, which uses a cache | 2.3 |
| Supports logging and profiling through callbacks | In part. A callback learns neither the outcome nor the run | 2.5 |
| Lets each layer be used without those above it | Yes. No header includes one of a higher layer | 4 |

These parts are right and should stay:

- **The frozen graph.** It never changes, so runs and scenarios can share it.
- **One node per key.** A result that many others use is computed once.
- **Sessions.** A scenario is a copy that shares every result it does not
  change. In a graph of 1,000 nodes, a copy takes 1.5 µs.
- **The tests.** They compare sessions with a full recomputation on random
  graphs. All 77 pass, also under ThreadSanitizer and under AddressSanitizer
  with UndefinedBehaviorSanitizer. The tests for automatic differentiation use
  only the public interface. Differentiation is therefore already a layer on top
  of XGraph, as it should be.

### 1.2 Make XGraph usable from outside

**Done (Run).** At `b6e2e9b`, no outside project could use an installed copy as
it was:

- The copy required a package named Parallel
  ([GraphConfig.cmake.in:13](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/Cmake/GraphConfig.cmake.in#L13)).
  The task queue is now compiled into XGraph under a name of its own, so a
  program can also link Parallel itself.
- Even with that package, `#include "xgraph_builder.h"` failed. The headers went
  to `include/Graph`, but the exported target pointed to `include`
  ([CMakeLists.txt:197](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/CMakeLists.txt#L197)).
  Both now use `include/XGraph`.

The installed headers include only the standard library, and each compiles
alone. Two tests in `Testing/CMake` cover the result.
`test_installed_package.py` installs XGraph and builds an outside project
against it. `test_embedded_build.py` embeds XGraph in a host project, also next
to Parallel. Both pass on macOS with XGraph as a shared and as a static library.

**Still open (Run).**

- CI runs neither of these tests.
- A project that enables only C++ cannot embed XGraph with `add_subdirectory`. A
  check compiles C code to find two Unix headers that XGraph does not use, and
  stops with "XSigma: Required Unix headers not found"
  ([checks.cmake:322](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/Cmake/flags/checks.cmake#L322)).
- The build files have 5,293 lines, against 2,467 in the library. Among them are
  finders for MKL, SVML, Enzyme and oneTBB that XGraph never calls.
- XGraph defines 34 CMake functions and macros. Logging, from the same family,
  defines 28 of the same names, 8 of them with different code. If a build embeds
  both, the last definition wins.

**Proposal.**

1. Run both tests in CI on Linux, macOS and Windows.
2. Remove the checks, finders and options that XGraph does not use. Rename the
   remaining `xsigma_` helpers to `xgraph_`.

**Cost.** Consumers change the names once. In the pricing engine of Instruments,
the only consumer found, this takes about 50 lines. Headers are included without
a folder name, so a header of another library with the same name, such as
`xgraph_types.h`, is used instead if its path comes first.

### 1.3 Keep pricing and XSigma out of the repository

- Move the pricing design guide (now in Instruments) to the
  pricing engine's repository, together with the part of the [main
  guide](README.md) from "Portfolio pricing direction" to the validation record.
  That part describes a postponed redesign, and can be dropped if 2.4 is
  adopted.
- Use neutral examples in the header comments and in the main guide.
- Correct the [README](../README.md). It introduces XGraph as "extracted from
  XSigma", and mentions GPU toolchains and numerical backends, which XGraph does
  not use.

The README could begin like this:

> XGraph is a standalone C++20 computational graph library for dependency
> discovery, parallel execution, incremental evaluation and reusable
> computational sessions. Existing functions become steps of a computation
> without being changed, if they read only their inputs and their results can be
> read from several threads at once.

### 1.4 What a consumer must guarantee

XGraph can call existing functions unchanged only under two conditions. It
cannot check either of them, so the documentation must state both:

1. A function reads nothing but its inputs. Otherwise XGraph misses a change and
   returns an old result.
2. A result can be read from several threads at once.

Some large libraries meet neither. In QuantLib 1.41 (Read), the evaluation date
is a global setting. A lazy object, such as a bootstrapped curve, is calculated
by the first `const` call that needs it, and that call [changes the object
without a
lock](https://github.com/lballabio/QuantLib/blob/v1.41/ql/patterns/lazyobject.hpp).
Two nodes that read such a curve could therefore see it half calculated. An
adapter would have to pass the date as an input and calculate each curve in the
node that creates it, or run on one thread.

Running on one thread needs 2.1. Today, even an executor with one thread runs
the work on a thread of its own, so the work does not see settings that a
library keeps per thread. In the prototype, one thread means the calling thread
(Run).

This review did not try XGraph with QuantLib, Open Source Risk Engine or a
machine learning framework. The documentation should call a library supported
only when a test uses it.

### 1.5 The name and the licence

**Name: decided.** The old name, `graph`, collided with other code (Run). A
project with a global type called `graph` could not include the headers. After
`using namespace oneapi::tbb::flow`, the name was ambiguous. With `xgraph`, both
programs compile. The names of the classes and headers did not change.

**Licence: open.** Commercial use needs a [signed licence](../LICENSE). A bank,
or a library that banks use, therefore needs one before it can adopt XGraph.
Decide whether that fits the goal. The licence gets harder to change with each
consumer.

## 2 Recommended changes

The API is built around the wrong class. A consumer needs `xgraph_session`, which
holds inputs and results. Yet 60% of the library's lines serve the run modes of
`xgraph_executor` and recursive key resolution.

### 2.1 One ready queue per executor

**Today (Run).** Each run starts one long task per thread
([xgraph_executor.cpp:593](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L593)),
and the calling thread sleeps until the run ends
([xgraph_executor.cpp:622](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L622)).
The tasks keep their threads even when the run has nothing ready. As a result:

- Concurrent runs on one executor mostly take turns, although their nodes are
  independent. The header forbids such runs
  ([xgraph_executor.h:79](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.h#L79)).
  In the tests they gave correct results and no ThreadSanitizer report, but they
  saved little time.
- A run started inside a node waits for threads that the outer run holds, and
  hangs.
- Each finished node wakes every thread
  ([xgraph_executor.cpp:424](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L424)),
  so small nodes get slower as threads are added.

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

**Where the threads come from.** By default, they come from the embedded task
queue. One option lets the executor borrow the threads of another library
instead:

```cpp
// An option of the executor: runs a callable on another thread, now or later.
std::function<void(std::function<void()>)> submit;

options.submit = [&](auto f) { arena.enqueue(std::move(f)); };  // oneTBB
options.submit = [&](auto f) { queue.push(std::move(f)); };     // the caller's own Parallel queue
```

This function replaces a class for each backend. A run ends even if the other
library never runs the callable, because the calling thread does the work. The
sequential mode needs no backend either: with one thread, everything runs on the
calling thread.

**Result (Run).** The engine priced 2,000 swaps on two curves, each calibrated
to 15 quotes. Each of the 30 scenarios changed one quote. Every price matched a
single-threaded reference.

| 30 scenarios | 4 threads, today | 4 threads, prototype | 10 threads, today | 10 threads, prototype |
| --- | ---: | ---: | ---: | ---: |
| Session copies, one after another | 45 to 46 ms | 43 to 45 ms | 46 ms | 42 to 45 ms |
| Session copies on several threads, one executor | 44 to 46 ms | 13 to 14 ms | 36 to 40 ms | **6.4 to 6.6 ms** |
| A single-thread executor and a base session per thread | 19 to 20 ms | 18 to 19 ms | 10 ms | 9.5 to 10 ms |

The second row again, on threads from three sources:

| Threads from | 4 threads | 10 threads |
| --- | ---: | ---: |
| The prototype itself | 12.9 to 13.2 ms | 6.4 to 6.5 ms |
| Parallel's task queue | 13.0 to 13.3 ms | 6.4 to 6.5 ms |
| oneTBB | 13.5 to 14.0 ms | 6.8 to 7.3 ms |

Parallel's queue is as fast as threads that the prototype creates itself, so
XGraph needs no thread code of its own. The option adds about 30 lines. All 77
tests pass on each of the three. With a `submit` that runs the callable at once,
never runs it or throws, only the test that requires several threads fails.

The cost of scheduling a node that does nothing, in µs:

| Threads | 1 | 4 | 14 |
| --- | ---: | ---: | ---: |
| Chain of 1,000 nodes, per node, today | 0.12 to 0.13 | 0.34 to 0.35 | 3.6 to 6.5 |
| The same, prototype | 0.05 to 0.06 | 0.05 to 0.06 | 0.05 to 0.06 |
| Run of a single node, today | 4.3 | 10 | 40 |
| The same, prototype | 0.12 | 0.12 | 0.12 |

The gain is smaller when all nodes are independent: 0.20 µs instead of 0.26 µs
per node on 14 threads.

**Cost.**

- XGraph owns the code that shares threads between runs. It has about 210 lines
  in the prototype, including the threads that the embedded queue would provide.
- Every calling thread computes in addition to the executor's own threads, so
  many concurrent callers can use more threads than the machine has cores.
- A node may run on the calling thread, which then needs enough stack for it.

**Until then.** Give each calling thread a single-thread executor and a base
session of its own, as in the last row of the first table. One base cannot serve
them all, because a copied session keeps its executor
([xgraph_session.h:84](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_session.h#L84)).

### 2.2 Pass inputs by reference

**Today (Run).** Work receives a `std::vector<std::any>`
([xgraph_types.h:22](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_types.h#L22)).
This has four effects:

- The executor copies each input for each consumer
  ([xgraph_executor.cpp:500](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L500)).
  Sixteen consumers of one result make sixteen copies. Returning shared pointers
  avoids this, but every author has to remember it.
- An ordinary function needs a wrapper that unpacks its inputs.
- A result must be copyable, because `std::any` requires it. A factorisation
  that owns its memory through `std::unique_ptr` is refused.
- When work reads an input with the wrong type, the status says only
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

Two additions, 44 lines together, then make ordinary functions usable:

- `xgraph::call(f)` turns a function into work. Input i becomes argument i, and
  the function needs no type of XGraph.
- A shared constant value holds a result once, so the result need not be
  copyable. It could later replace `std::any` in the whole interface.

```cpp
Factorisation factorise(const Matrix& matrix);  // knows nothing about XGraph

xgraph::node_work work = xgraph::call(factorise);  // input 0 is the matrix
```

**Result (Run).** The backward pass of a sum, written as in
[TestXGraphAad.cpp](../Testing/Cxx/TestXGraphAad.cpp), copies every contribution
for every term today. Its time therefore grows with the square of the number of
terms.

| Terms | Today | View |
| ---: | ---: | ---: |
| 250 | 1.0 to 1.2 ms | 0.01 ms |
| 1,000 | 16 ms | 0.04 ms |
| 4,000 | 238 to 248 ms | 0.18 ms |

Two sets of ordinary functions ran as nodes, one for linear algebra and one for
pricing. No matrix was copied, two sessions shared a factorisation that cannot
be copied, and the price equalled that of direct calls. A type error now reads
`node "curve" reads input 0 ("quote EUR/6M") as int, but it holds double`. The
existing tests and the engine compiled without a change.

**Cost.** Work must not keep a reference to an input after it returns. Existing
work keeps making copies until it takes the view. A function that takes a
non-const reference is rejected by the compiler, because nodes share their
inputs.

### 2.3 Evaluate only through the session

**Today (Run).** No call offers everything that a caller may need.

| Call | Input values | Reuses results | Frees results early | Can be cancelled |
| --- | --- | --- | --- | --- |
| `run` | No | No | No | No |
| `run_to` | No | No | Yes | No |
| `run_incremental` | Through its cache | By version stamp | No | No |
| `run_async` | No | No | No | Yes |
| `xgraph_session::evaluate` | Yes | Yes | No | No |

`run_incremental` can also return a wrong result and report success. After a
dependency changed while node ids and stamps stayed the same, it returned 10
where a full run returned 20. The [main guide](README.md) lists this hazard. A
session does not have it, because it belongs to one frozen graph.

**Proposal.** Make `evaluate()` the only way to run a graph.

- First give it a cancellation token, and an option to keep only the targets.
- Then remove `run`, `run_to`, `run_incremental`, `run_async`, `cancel` and the
  version stamps.
- Remove `prune_to_sinks`, which only the tests call.

**Cost.** This removes public API and has not been tried. The pricing engine in
Instruments, the only consumer found, uses none of it. But one consumer does not
speak for a general library, so `evaluate()` must cover every use in the table
before the other calls go. The best time is before a second consumer arrives.

### 2.4 Let discovery return data

**Today (Run).** A resolver asks for each dependency with a nested call to
`resolve()`, and the builder records the edges as these calls happen.

- The stack bounds the depth. A chain of 365 daily steps exceeds the default
  limit of 100
  ([xgraph_keyed_builder.h:77](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_keyed_builder.h#L77))
  when it is requested from the top. The same chain succeeds when it is
  requested from the bottom.
- Recursion is the reason for the code that tracks keys in progress, remembers
  failures and unwinds
  ([xgraph_keyed_builder.h:358](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_keyed_builder.h#L358)).
- A resolver that falls back to another key keeps the inputs of its first
  attempt. After trying A1 and A2 and then using C, input 0 was A1.
- With `resolve_with_discovery()`, listing a key twice gives two inputs if one
  pass returns both, and one input if two passes do.
- A second resolver for a key that has a node is ignored without a warning.

The engine already works around this style. Each of its rules computes the list
of keys it needs and then requests them in a loop. It keeps its own record of
the missing keys, and wraps its keys because the builder takes no hash function.

**Proposal.** A rule returns what a key needs, and one loop does the walking.

```cpp
template <class Key> struct recipe
{
    std::string      name_;
    std::vector<Key> needs_;  // the inputs of the work, in this order
    node_work        work_;   // without work and needs, the key is an input
};

// rule(key) returns std::optional<recipe<Key>>, empty if the key has no rule.
template <class Key, class Hash = std::hash<Key>, class Equal = std::equal_to<Key>, class Rule>
discovered<Key, Hash, Equal> discover(const std::vector<Key>& targets, const Rule& rule);
```

The result holds the graph, the node of each key, every key without a rule with
a path that leads to it, and the keys on a cycle if there is one. The rule is
called once per key. Discovery is a function and not a class, because nothing
has to be kept between two calls.

The consumer defines its keys and what they mean. XGraph only compares and
hashes them.

**Result (Run).** The prototype has 161 lines of code, against 289 in
`xgraph_keyed_builder.h`, not counting comments. It discovered a chain of a
million keys in 0.11 s. Moving the engine to it made the engine's source file 75
lines shorter. The engine's 16 tests passed, including those for missing rules
and cycles.

**Cost.** A rule can no longer request a key, see it fail and try another. It
must first check whether the key has a rule, as the engine does for optional
forecasts.

### 2.5 Report every node's outcome

**Today (Run).**

- With two independent failures, timing decides which one is reported, and the
  other is lost. In 2,000 runs, one was reported 1,655 times and the other 345
  times.
- If a run is cancelled after a node failed, the status says only that the run
  was cancelled
  ([xgraph_executor.cpp:187](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L187)).
- The message is the text of the exception
  ([xgraph_executor.cpp:408](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L408)).
  The engine passes on only this text, so its error does not name the node.
- A target outside the graph is reported as a failed node
  ([xgraph_executor.cpp:285](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L285)).
  After a success, `failed_node()` returns 0, which is a valid id.
- `on_node_end` is also called for a node that failed, and does not say so. The
  callbacks receive the node's id and name only
  ([xgraph_executor.h:46](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.h#L46)),
  so when sessions share an executor, a log cannot tell which one a node ran
  for.
- Ignoring a status compiles without a warning.

**Proposal.**

- Return one outcome for each node that failed, was skipped or was cancelled, in
  node order and with the original exception.
- Give the callbacks the outcome and an identifier of the run. Logging and
  profiling then need nothing else from XGraph, and XGraph needs to know
  neither.
- Give an invalid target a code of its own, and mark the status types
  `[[nodiscard]]`.

**Cost.** This changes the status type and the callbacks. It has not been tried.

### 2.6 How the changes fit together

This is a sketch, and the names are open. An outside project ran the same
program on an installed prototype, without the stop token and the report.

```cpp
enum class part { matrix, factors, rhs, solution };
using step = xgraph::recipe<part>;

auto rule = [](part p) -> std::optional<step>
{
    switch (p)
    {
    case part::matrix:   return step{"matrix", {}, xgraph::call(load_matrix)};
    case part::factors:  return step{"factors", {part::matrix}, xgraph::call(factorise)};
    case part::rhs:      return step{"rhs", {}, {}};  // an input
    case part::solution: return step{"solution", {part::factors, part::rhs}, xgraph::call(solve)};
    }
    return std::nullopt;
};

const auto found    = xgraph::discover<part>({part::solution}, rule);
const auto rhs      = *found.find(part::rhs);
const auto solution = *found.find(part::solution);

xgraph::xgraph_executor executor(options);  // one for the whole process
xgraph::xgraph_session  first(found.graph_, executor);
first.set_input(rhs, b1);
first.evaluate({solution});

xgraph::xgraph_session second = first;      // shares the matrix and its factors
second.set_input(rhs, b2);                 // may be evaluated on another thread
const auto report = second.evaluate({solution}, {.stop = token});
```

## 3 Smaller findings

| Finding | Basis | Fix |
| --- | --- | --- |
| A node with dependencies but no work builds, then fails at run time with `std::bad_function_call`. | Run | Reject it in `build()` |
| If starting the tasks of a run throws part-way ([xgraph_executor.cpp:593](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_executor.cpp#L593)), those already started use variables that no longer exist. | Read | Solved by 2.1 |
| Edges are stored twice ([xgraph_dependency_graph.h:49](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/include/xgraph_dependency_graph.h#L49)), and `id_range` does not work in a range-based `for`. | Read | Keep the packed arrays and return `std::span` |
| The build prefers an installed googletest to the pinned submodule ([CMakeLists.txt:17](https://github.com/KhwarizmiAnalytix/XGraph/blob/b6e2e9b/ThirdParty/CMakeLists.txt#L17)). With GCC and Homebrew's copy, the tests do not link. | Run | Use the submodule by default |
| CI has no ThreadSanitizer job. | Read | Add one; the tests already pass under it |
| [README.md](../README.md) shows a Bazel test command, but there is no Bazel test target. | Read | Correct the example |
| The 12 links to rules and skills in [CLAUDE.md](../CLAUDE.md) point to files that do not exist. | Run | Add the files or remove the links |
| Three checks of the lint policy read only `include/`, so they miss the sources in `src/`: copyright lines, includes of third-party folders and direct logging calls. A check by hand found nothing. | Read | Add `src/` to the policy in lint-tool, which owns the file |

## 4 What not to add, and what to leave alone

Not to add:

- **Five modules with 16 headers.** The layers behind them are right: build,
  discover, execute, evaluate and report. Today's seven headers already respect
  them, and 2,467 lines do not need five directories. Split a header when it
  grows.
- **Classes for backends, execution plans, result stores and retention
  policies.** `submit` covers the backends. The frozen graph is the plan, the
  session is the store, and early release is one option of `evaluate()`.
- **Differentiation, serialization and language bindings.** They can be built on
  the public interface. XGraph contains none of them today.
- **Skipping unchanged results.** A general incremental library may need to stop
  where a recomputed result equals the old one. This takes a comparison for each
  node. Add it when a consumer has measured the need.

To leave alone:

- **The scheduling priority.** The longest path to a result is a good order.
- **Session costs that grow with the graph.** An update that affects one node
  takes 6 to 9 µs in a graph of 1,000 nodes and 0.15 to 0.18 ms in one of
  100,000. The engine's graph has 46 nodes.
- **Typed handles and stronger node ids.** A session accepts the id of a node
  from another graph and sets the wrong input (Run). Preventing this would
  complicate every call, and the errors of 2.2 cover most mistakes with types.

## 5 Suggested order

1. Decide the licence (1.5).
2. Add the CI jobs: ThreadSanitizer, and the two tests of 1.2.
3. Do 2.1, and the rest of 1.2. This also delivers "Run scenarios in parallel"
   from the next steps (now in Instruments).
4. Do 2.2.
5. Do 2.4 as a new header beside the old one. Move the engine, then remove
   `xgraph_keyed_builder`.
6. Do 2.3 and 2.5 together, because both change what `evaluate()` takes and
   returns.

The documentation changes (1.3) and the fixes in section 3 can happen at any
time. Before removing any API, check what XSigma uses. It was not available for
this review.

The goal is reached when the outside project passes in CI on Linux, macOS and
Windows against an installed XGraph, without a second library.

## 6 What was checked

Before the decisions, at `b6e2e9b`:

| Check | Result |
| --- | --- |
| Unmodified library: Release, ThreadSanitizer, AddressSanitizer with UndefinedBehaviorSanitizer | 77 of 77 tests passed in each, without a report |
| Prototype of 2.1, 2.2 and 2.4: the same three builds | 77 of 77 tests passed in each, without a report |
| Prototype with `submit`, on its own threads and on those of Parallel: Release and ThreadSanitizer | 77 of 77 tests passed in each, without a report |
| The same on threads of oneTBB: Release only | 77 of 77 tests passed |
| Engine on the unmodified library, on the prototype, with its discovery moved to 2.4, and on each source of threads | 16 of 16 tests passed in each |
| Runs nested five levels deep on 1, 2, 4 and 8 threads, prototype of 2.1 | All finished with the right results, without a ThreadSanitizer report |
| Outside project against an installed prototype, shared and static | Built and gave the right results |

After the decisions:

| Check | Result |
| --- | --- |
| Release, shared and static; ThreadSanitizer; AddressSanitizer with UndefinedBehaviorSanitizer; Release with GCC 16 | 77 of 77 tests passed in each, without a report |
| Both tests of 1.2, shared and static | Passed |
| Bazel: library, package and an outside program, static and shared | Built, and the program ran |
| clang-tidy and the repository's other linters, on every changed file | No finding |
| Engine, in a copy moved to the new names, against the source tree and against an installed copy | 16 of 16 tests passed in each |
| Executor benchmark on up to 4 threads, old and new build in alternating order | No difference beyond the noise |

The engine was Instruments `cf5db68` with Market `bf5b19c`. Timings are medians
from a Release build with Clang 23 on one 14-core Apple silicon Mac. Ranges
cover two to seven runs. Compare timings only within this review: a change of
one ESTR quote now takes about 2.5 ms on four threads, against 5.0 to 5.2 ms in
section 4.4 of the design
guide (now in Instruments).

Limits:

- Everything ran on one Mac. Linux and Windows were not tested.
- The engine was not timed again after the decisions.
- The prototype shows that the design works. It is not production code, and it
  was built with Clang only.
- The proposals in 2.3 and 2.5, and those of 1.2, have not been tried.
- Only one consumer was available, and it is a pricing engine.
