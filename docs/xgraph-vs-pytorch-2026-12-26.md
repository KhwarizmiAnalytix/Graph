# XGraph compared with PyTorch, 2026-12-26

This note compares the current XGraph library at `ca4ac58` with PyTorch. It
uses the public XGraph API and the guide in [README.md](README.md). PyTorch is
described from its public model: eager execution, autograd, and graph capture
through FX and `torch.compile`. No PyTorch benchmark was run for this note.

XGraph and PyTorch both schedule work on a dependency graph. They do different
jobs. XGraph runs a frozen graph of ordinary C++ functions, keeps results in a
session, and recomputes only what an input change affects. PyTorch computes
tensors, records a reverse-mode graph while the forward pass runs, and trains
models on CPU and GPU.

## Scope

| | XGraph | PyTorch |
| --- | --- | --- |
| Role | C++20 library for dependency graphs of user functions | Tensor library and machine-learning framework |
| Values | `std::any`: any C++ type the node returns | `Tensor` with dtype, shape, device, and stride |
| Graph | Built first, then frozen | Eager ops run at once; autograd records as they run |
| Main direction | Inputs to requested results | Forward values, then gradients back to leaves |
| Reuse | A session keeps results across `evaluate()` calls | Each forward recomputes; the autograd graph is usually discarded after backward |
| Differentiation | None in the library; a backward pass can be written as more nodes | First-class reverse mode, including higher-order gradients |
| Devices | CPU threads; GPU work is scheduled through caller completion hooks | CPU, CUDA, and other backends |
| Kernels | The caller's functions, including device launches the caller writes | ATen / kernels, with fusion under `torch.compile` |

## How a graph is made

XGraph asks the caller to declare the graph before anything is computed.
`xgraph_builder` adds named nodes and `depends_on` edges.
`discover()` walks keys when a step's inputs are known only from the key.
`build()` rejects cycles, unknown ids, and a node that has dependencies but no
work. The result is an immutable `xgraph_dependency_graph` with topological
order and a bottom-level priority per node.

PyTorch eager mode has no such frozen graph. `y = x + 1` runs immediately.
If `x` requires grad, autograd appends a node to a dynamic graph that lives
with the tensors. That graph follows the control flow of this particular
forward pass, so the next batch can record a different graph.

PyTorch can also capture a graph: `torch.fx` traces a module, and
`torch.compile` traces with TorchDynamo and lowers the graph to kernels.
That capture is closer to XGraph's freeze step, but it starts from Python
tensor code and exists to speed the same tensor program. XGraph's freeze step
exists so the same C++ DAG can be analysed once and run many times.

## Execution

Both schedulers keep a count of unfinished inputs per node and a ready queue.
A node runs only after the nodes it reads have finished. That is the part of
XGraph that follows PyTorch's autograd engine.

The two engines then diverge:

- XGraph `evaluate(targets)` walks backward from the targets, marks the nodes
  that are missing, and runs only those. Ready nodes with a longer path to a
  sink run first. The calling thread works, and the other threads come from
  the executor or from `submit`. Several sessions may evaluate on one executor
  at once.
- PyTorch autograd walks the recorded graph from the outputs toward the
  leaves. Priority is mostly the order in which operations were created, not
  the longest remaining path. The backward of one graph is the unit of work.
- PyTorch forward, eager or compiled, runs tensor kernels. Independent CPU
  work can use intra-op and inter-op threads; GPU work uses streams.

XGraph node work is a `std::function` that reads `node_inputs` and returns
`std::any`. `call(f)` lets an ordinary function take input `i` as argument
`i`. An async node returns `async_result`: a value plus an optional
`device_completion`. XGraph waits on that handle before releasing dependents
and does not include CUDA or Metal. The caller launches kernels, records
events, and keeps device transfers explicit. PyTorch ops are tensor kernels
with broadcasting, dtype promotion, and device placement.

## Reuse and incremental work

An `xgraph_session` holds one value slot per node. `set_input()` stores an
input and drops every result computed from the previous value. The next
`evaluate()` computes only what the targets need and the session does not
already have. Copying a session copies pointers, so a second scenario can
share every result it did not change.

PyTorch has no equivalent session. A new forward pass recomputes the tensors.
`retain_graph=True` can keep the autograd graph for another backward, which
is a different kind of reuse: it keeps the recorded tape, not the forward
values of a frozen DAG.

XGraph still recomputes a downstream node even when a recomputed parent
returns an equal value. Two sessions that both miss the same result each
compute it.

## Failure and cancellation

If XGraph node work throws, that node fails and every node that depends on it
is skipped. Independent branches continue. Successful results stay in the
session, so the next `evaluate()` computes only the rest. `outcomes()` lists
every failed, skipped, or cancelled node. A cancel token stops nodes that
have not started; running nodes finish.

A PyTorch forward exception stops that call. An autograd error typically
stops the backward pass. There is no session that keeps the successful
sibling results of a failed graph evaluation.

## Memory

XGraph can keep every session result, or `keep_only_targets` can free a
result after its last consumer in that run has read it. Liveness counts come
from `xgraph_passes::consumer_counts` on the frozen graph.

PyTorch frees tensor storage when the last Python or C++ reference dies.
Autograd may keep saved tensors for the backward pass until that backward
finishes. `torch.compile` and CUDA graphs add their own buffers.

## Differentiation

XGraph computes no gradients. [TestXGraphAad.cpp](../Testing/Cxx/TestXGraphAad.cpp)
builds a reverse pass as ordinary nodes of the same library: adjoints are
sums over consumers, and the test checks them against closed forms, dual
numbers, and central differences.

PyTorch autograd is the product. It records the forward, applies
vector-Jacobian products, and supports nested differentiation. XGraph can
host a hand-written reverse graph; it does not replace autograd.

## Inspection

XGraph exposes names, inputs, dependencies, successors, topological order,
and priority on the frozen graph. `on_node_event` reports start and end of
each node. The example viewer in `Examples/viewer` draws that graph and
replays a recorded run.

PyTorch exposes the autograd graph through tensor `grad_fn` links, FX
`Graph.print_tabular()`, the profiler, and compiler dumps. Those tools see
tensor ops. They do not see an XGraph session.

## When each one fits

Use XGraph when the program already has C++ steps with declared
dependencies, the same DAG is run many times, and a change to one input
should recompute only the affected nodes. Pricing, calibration, and other
scenario loops are the shape of that work.

Use PyTorch when the values are tensors, the program needs gradients, or the
work belongs on a GPU tensor runtime. `torch.compile` is the PyTorch path for
capturing and optimising that tensor program.

XGraph can still sit in front of GPU work: a node launches kernels and
returns a completion handle, and the scheduler treats that handle as the
node's finish. That is a scheduling hook, not a tensor backend.

The two can sit in one process: PyTorch for tensor math, XGraph for the
outer graph of C++ stages. XGraph does not call PyTorch, and PyTorch does
not know about XGraph sessions.

## What this comparison does not claim

- No timing of XGraph against PyTorch was measured here.
- PyTorch's scheduler details vary by version and device; this note uses the
  public engine model, not a specific source revision.
- XGraph's CPU thread pool is not a substitute for PyTorch intra-op kernels
  or CUDA streams.
- GPU scheduling in XGraph is a caller-supplied completion contract. This
  note does not claim a CUDA or Metal implementation inside the library.
