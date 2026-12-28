# XGraph guide

XGraph computes a graph of dependent steps: it finds what a result needs, runs
independent steps in parallel and recomputes only what a change affects.

It has three parts, each usable without the ones after it:

| Step | What you use | Header |
| --- | --- | --- |
| Describe the graph | `xgraph_builder`, or `discover()` with a rule | [xgraph_builder.h](../include/xgraph_builder.h), [xgraph_discovery.h](../include/xgraph_discovery.h) |
| Choose the threads | `xgraph_executor` | [xgraph_executor.h](../include/xgraph_executor.h) |
| Compute | `xgraph_session` | [xgraph_session.h](../include/xgraph_session.h) |

Work reads its inputs through [`node_inputs`](../include/xgraph_node_inputs.h),
and [`call()`](../include/xgraph_call.h) turns an ordinary function into work.

## Example

```cpp
#include <iostream>
#include <memory>

#include "xgraph_builder.h"
#include "xgraph_call.h"
#include "xgraph_session.h"

double area(const double& width, const double& height) { return width * height; }
double cost(const double& surface, const double& rate) { return surface * rate; }

int main()
{
    xgraph::xgraph_builder builder;
    const auto width  = builder.add_input("width");
    const auto height = builder.add_input("height");
    const auto rate   = builder.add_input("rate");
    const auto wall   = builder.add_node("area", xgraph::call(area));
    const auto total  = builder.add_node("cost", xgraph::call(cost));
    builder.depends_on(wall, width).depends_on(wall, height);
    builder.depends_on(total, wall).depends_on(total, rate);

    std::shared_ptr<xgraph::xgraph_dependency_graph> g;
    if (!builder.build(g).ok())
    {
        return 1;
    }

    xgraph::xgraph_executor executor;
    xgraph::xgraph_session  session(g, executor);
    session.set_input(width, 4.0);
    session.set_input(height, 2.5);
    session.set_input(rate, 12.0);
    if (const auto status = session.evaluate({total}); !status.ok())
    {
        std::cerr << status.message() << '\n';
        return 1;
    }
    std::cout << std::any_cast<double>(*session.result(total)) << '\n';  // 120

    xgraph::xgraph_session other = session;  // shares what is computed
    other.set_input(rate, 15.0);             // drops only the cost
    if (!other.evaluate({total}).ok())
    {
        return 1;
    }
    std::cout << std::any_cast<double>(*other.result(total)) << '\n';  // 150
}
```

## What your functions must guarantee

XGraph cannot check either of these:

1. A function reads nothing but its inputs and data that never changes.
   Otherwise XGraph misses a change and returns an old result.
2. A result can be read from several threads at once.

A library with global settings, or whose `const` calls fill a cache without a
lock, meets neither as it is. Pass the setting as an input and finish the
calculation in the node that creates the object, or use one thread.

## Work and results

`node_work` is `std::function<std::any(const node_inputs&)>`.
`depends_on(node, dependency)` orders execution and adds one input. Inputs
arrive in declaration order, including a dependency declared twice.

- `in[i]` is the `std::any` of input `i`.
- `in.get<T>(i)` is its value, held as a `T` or a `std::shared_ptr<const T>`.
  A wrong type or a missing input throws, naming the node and the input.
- The view and its references are valid only until the work returns.
- Work that takes a `const std::vector<std::any>&` compiles too, and receives a
  copy of every input.

`call(f)` makes input `i` argument `i`. Arguments are taken by value or const
reference. A result that cannot be copied is held once and shared. The function
must not be overloaded or generic.

A function that returns an empty `std::any`, a null pointer or an empty
optional has succeeded. Report a failure by throwing.

## Async GPU nodes

XGraph schedules GPU nodes without becoming a CUDA or Metal library. A node
registered with `add_async_node` may launch kernels, return a device result in
`std::any`, and hand XGraph a `device_completion`. Dependents start only after
that handle is complete. The synchronous `add_node` path is unchanged.

```cpp
class cuda_event_completion : public xgraph::device_completion
{
    // ready(), wait() and, if the backend can notify, on_complete()
};

builder.add_async_node("gemm",
    [](const xgraph::node_inputs& inputs) -> xgraph::async_result
    {
        auto out  = launch_gemm(inputs);
        auto done = std::make_shared<cuda_event_completion>(out.event);
        return {std::move(out.tensor), std::move(done)};
    });
```

A null completion means the node is done when work returns, the same as a CPU
node. After launch, the CPU worker is free to run other ready nodes.
`started` is emitted at launch and `succeeded` only after completion.
After the completion callback, XGraph always calls `wait()` so a failed
device operation cannot be recorded as success. The launching worker finishes
its bookkeeping before the node is marked complete.

The caller guarantees two things XGraph cannot check:

1. Device results are safe to read after completion.
2. Work does not hide host-device copies. Transfers stay explicit in the
   node's work.

XGraph never copies device memory to the host and never includes CUDA or Metal
headers. CPU-only builds stay the default. Sessions still store `std::any`;
device objects remain the caller's types. `keep_only_targets` still frees a
result after its last consumer has read it: async work must finish reading its
inputs before it returns.

## Building a graph

`build(out)` checks references, rejects cycles and rejects a node that has
dependencies but no work. It leaves `out` untouched on failure. It copies names
and callables, so later changes to the builder do not reach an existing graph.
What a callable captures by reference or pointer is not frozen.

A node without work and dependencies is an input: `add_input()`.

`discover<Key>(targets, rule)` builds a graph when the inputs of a step are
known only from its key. `rule(key)` returns a `std::optional<recipe<Key>>`: a
name, the keys it needs in input order, and the work.

```cpp
std::optional<xgraph::recipe<int>> chain(const int n)
{
    if (n == 0)
    {
        return xgraph::recipe<int>{"0", {}, {}};  // an input
    }
    return xgraph::recipe<int>{std::to_string(n),
        {n - 1},
        xgraph::call([](const int& previous) { return previous + 1; })};
}

const auto found = xgraph::discover<int>({1000}, chain);
```

A recipe may set `async_work_` instead of `work_`. Setting both is rejected.
The rule is called once per key, so a key that many others need is one node.
The result holds the frozen graph and `find(key)`. If there is no graph, it
holds every key without a rule with a path to it, or the keys on one cycle. The
walk uses no recursion, so depth is bounded only by memory. A rule cannot ask
for a key and try another when that fails; it decides from its own data.

## Evaluating

A session holds the values of one graph. `set_input()` sets an input and drops
every result computed from it. `set_inputs()` applies several inputs and then
invalidates once. `set_input(node_handle, value)` rejects a handle from another
graph. `evaluate(targets)` computes what the targets need and the session does
not have. `evaluate(executor, targets)` runs on another executor.
`result(id)` returns a value, or null.

Copying a session copies pointers, not results. One session is not thread-safe,
but copies may be evaluated on different threads at once. Setting an input to
the value it already has still counts as a change.

`evaluate(targets, options)` takes:

| Option | Effect |
| --- | --- |
| `stop` | Call `stop.cancel()` from any thread: nodes not yet started are skipped, running ones finish |
| `keep_only_targets` | Every other result computed by the call is freed after its last reader |
| `run_id` | Identifies the run in events; 0 assigns a number |

### Failures

An exception fails its node and skips what depends on it; independent branches
finish. Successful results are kept, so the next call computes only the rest. An
input without a value fails like any other node.

| `status.code()` | Meaning |
| --- | --- |
| `ok` | Every node needed has a value |
| `node_failed` | `failed_node()` and `message()` describe the failed node with the lowest id |
| `cancelled` | `stop` was requested |
| `invalid_target` | A target is outside the graph; nothing ran |

`status.outcomes()` lists every node that failed, was skipped or was cancelled,
in node order, with the original exception.

## Threads

The thread that evaluates works too, so `number_of_threads` counts that thread:
with 1, everything runs on the caller. 0 selects the hardware concurrency. The
executor owns the other threads, taken from the task queue compiled into XGraph.
`submit` borrows another library's threads instead:

```cpp
xgraph::xgraph_executor_options options;
options.submit = [&](std::function<void()> f) { arena.enqueue(std::move(f)); };
```

A run finishes even if `submit` never runs what it is given.

`concurrency_budget` shares a helper-thread cap across executors. Calling
threads still participate, so a nested evaluation can always advance. The
budget is not a cap on every thread that runs a node.
`max_inflight_async` bounds launched async nodes that have not finished;
`0` means no limit. The slot is reserved before launch. Completion waiters
run on a waiter thread, not on the CPU helper pool.

A node waits only for its inputs. Each run starts with the nodes that have none,
and a finished node releases those that waited for it. An async node is finished
only after its completion handle is done, so a CPU worker can leave after launch
and run other ready nodes. Among ready nodes, one on a longer path to a result
goes first. Free threads take turns between runs.

Evaluations on one executor may start from several threads at once, and from
inside a node. Every caller computes in addition to the executor's own threads,
so many callers can use more threads than the machine has cores. A node may run
on the calling thread, which needs enough stack for it.

`options.on_node_event` receives each node's start and end with the run's
identifier. A skipped or cancelled node gets one event. The hook is called from
several threads at once, and what it throws is ignored.

## Parallel workers and ParallelCommunicator

[Parallel](https://github.com/KhwarizmiAnalytix/Parallel) runs independent work
on threads inside one process. [ParallelCommunicator](https://github.com/KhwarizmiAnalytix/ParallelCommunicator)
moves typed buffers between processes, including NCCL and RCCL device
collectives. Combined, they give hybrid parallelism: each rank owns a slice of
the problem, local workers compute that slice, and the communicator exchanges
only what other ranks need.

Give each process fewer threads than cores, so `ranks × threads` stays near the
core count. Inside a rank, use `parallel_tools::parallel_for` or
`parallel_reduce` for bulk CPU work, or `threaded_callback_queue` when tasks
have their own dependencies. Across ranks, use `send` / `receive` or a
collective such as `all_reduce`. Keep one `runtime` per process and talk
through `world()`.

Post the non-blocking form (`iall_reduce`, `isend`, `ireceive`, and the rest),
then let workers compute on data that does not depend on that transfer. The
`request` stays pending until `test()` or `wait()`. Buffers must stay alive
until `wait()` returns.

ParallelCommunicator's public headers do not state that `communicator` may be
called from many threads at once. MPI is typically initialized with `MPI_Init`,
which does not promise `MPI_THREAD_MULTIPLE`. A practical pattern is: one
progress thread, or the rank's main thread, posts and completes communicator
operations; Parallel workers only touch local memory. After `request::wait()`
succeeds, the received buffers are ordinary local data and can be processed in
parallel.

On GPU ranks, keep the collective on the device. NCCL and RCCL accept only
`memory_space::CUDA` or `memory_space::HIP` buffers. Launch the kernel, then
`iall_reduce` on that device buffer, and treat completion as the end of that
step. Host workers can prepare the next batch while the device collective runs.

In XGraph:

- `xgraph_executor_options::submit` can hand ready nodes to a Parallel
  `threaded_callback_queue`, so graph scheduling and the process thread pool
  share workers.
- A communication node can start `iall_reduce`, or a device kernel plus NCCL,
  and return a `device_completion` whose `ready()` calls `request::test()` and
  whose `wait()` calls `request::wait()`. Dependents start only after that
  handle completes, and the CPU worker is free after launch.

XGraph does not link ParallelCommunicator. The communicator, the buffers and
the completion wrapper stay in the caller's program. No timing of this hybrid
layout was measured here.

## Compared with PyTorch

The scheduler follows PyTorch's autograd engine: a count of unfinished inputs
per node and a ready queue. GPU nodes use the same rule: a dependent starts
only after the predecessor's completion handle is done.

| XGraph | PyTorch autograd |
| --- | --- |
| The graph is complete before anything is computed | Recorded while values are computed |
| Computes from inputs to results | Computes gradients from the result back |
| A graph is kept and run many times | Rebuilt in each forward pass |
| Priority is the longest path to a result | Mostly the most recently created operation |
| Independent branches continue after an error | The backward pass stops |

XGraph computes no gradients. A backward pass can be written as ordinary nodes
of the same graph, as [TestXGraphAad.cpp](../Testing/Cxx/TestXGraphAad.cpp)
does.

## Graph viewer

The example in `Examples/viewer` draws a graph as node dependencies, records
execution events and opens a local page with a details panel. It uses only the
public API. Build the example, then start the page:

```bash
python3 Scripts/setup.py config.build --examples on --build-dir build
python3 Examples/viewer/serve.py --binary build/bin/xgraph_viewer
```

The page can switch among the sample graphs, set inputs, evaluate and replay a
run. Click a node to see its dependencies, successors, priority, value and
timings. Closing the page stops the local server and returns the command.

Any program can dump the same JSON for the viewer:

```cpp
xgraph_trace trace;
trace.capture_graph(*graph);
xgraph_executor_options options;
options.on_node_event = trace.recorder();
xgraph_executor executor(options);
xgraph_session  session(graph, executor);
trace.begin_run(1, {result});
trace.end_run(session.evaluate({result}, {.run_id = 1}));
trace.capture_session(session);
trace.write("run.json");
```

```bash
python3 Examples/viewer/serve.py --trace run.json
```

`xgraph_trace` lives in `Examples/viewer`, not in the installed library.
Trace format version 2 keeps one current `run` and also lists `runs`.
`to_chrome_trace()` writes Chrome Trace events. See
[migration-1.1.md](migration-1.1.md).

## Building and testing

```bash
cd Scripts
python3 setup.py config.build.test.ninja.clang.release
```

`python3 setup.py --help` lists the options; build switches use the `XGRAPH_`
prefix. CMake consumers link `XGraph::XGraph`, whether they embed XGraph or
install it. For Bazel the target is `//:XGraph`; there is no Bazel test target.
XGraph requires C++20, and `XGRAPH_CXX_STANDARD` accepts 20 or 23.

Tests are built by default and benchmarks are not: the `benchmark` token enables
`benchmark_xgraph_graphexecutor`. `Testing/CMake` checks an installed and an
embedded XGraph.

## Limits

- A node whose new result equals its old one still recomputes everything
  downstream.
- Sessions that miss the same result each compute it.
- Running out of memory while a failure is recorded ends the process.
- Node ids and edge counts are stored in 32 bits and are not checked against
  that bound.
- `set_input(node_id)` still accepts an in-range id from another graph.
  `set_input(node_handle)` rejects a handle whose graph id does not match.
