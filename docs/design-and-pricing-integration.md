# Graph design and its use for instruments and markets

This document explains how Graph works, how it compares with PyTorch, and how
the Instruments and Market repositories should use it. The main guide is
[README.md](README.md).

**Graph should build the market and price trades in chunks. It should not hold
one node per trade.** Building curves is worth scheduling and caching. Pricing
one trade from a prepared market usually costs less than running a node.

Sections 1 to 3 describe the current code. Section 4 is a recommendation, tested
with a prototype that is not part of any repository. Section 5 lists fixed
defects and open limits, and section 6 the next steps.

## 1 Design

| Part | Role |
| --- | --- |
| [keyed_graph_builder.h](../include/keyed_graph_builder.h) | Discovers nodes from keys; each key becomes one shared node |
| [graph_builder.h](../include/graph_builder.h) | Takes nodes and ordered edges; checks them and freezes the graph |
| [dependency_graph.h](../include/dependency_graph.h) | The immutable graph: edges, topological order, priorities, versions |
| [graph_executor.h](../include/graph_executor.h) | Runs a graph on its own thread pool; returns results and status |
| [graph_session.h](../include/graph_session.h) | Holds input values and results; recomputes only what a change affects |
| [graph_passes.h](../include/graph_passes.h) | Finds the nodes a result needs and prunes the others |

The properties that matter for pricing are:

- A frozen graph never changes, so it can be run many times.
- A curve used by many trades is one node, computed once per run.
- Inputs reach a node's function in the order they were requested.
- A failed node skips its dependents. Independent branches still run.

## 2 Order of discovery and execution

Discovery goes from the requested result down to its inputs. Execution goes from
the inputs up to the result. `build()` freezes the graph in between.

The example has two trades that share a discount curve. The numbers are node
ids. A node gets its id when discovery finishes it, after all its inputs.

```mermaid
flowchart LR
    Q1["0 quote ESTR"] --> D["1 discount curve"]
    Q2["2 quote EURIBOR"] --> F["3 forecast curve"]
    D --> A["4 PV trade A"]
    F --> A
    D --> B["5 PV trade B"]
```

### 2.1 Discovery

Discovery runs on one thread, depth first. It does no pricing or calibration.

1. Trade A asks for the discount curve, which asks for the ESTR quote. The quote
   becomes node 0 and the curve becomes node 1.
2. Trade A asks for the forecast curve, which asks for the EURIBOR quote. They
   become nodes 2 and 3.
3. Trade A has all its inputs and becomes node 4.
4. Trade B asks for the discount curve. Node 1 exists, so only an edge is added.
   Trade B becomes node 5.

A key requested again while it is still being resolved is a cycle. Discovery
returns `cycle_detected`, and the message lists the keys on the cycle.

A key that fails is remembered until the outermost request ends, so its other
consumers get the same answer at once. More than 100 nested keys fail with
`depth_limit_exceeded`; `with_max_depth()` changes the limit. A higher limit
needs a larger stack.

`resolve_with_discovery()` splits the work into two functions. `discover_fn` is
called until it returns no new dependency for the key. `build_fn` then supplies
the node's function, which is stored and not run.

### 2.2 Build

`build()` checks references and cycles. It then gives each node a priority: the
number of nodes on its longest path to a final result. In the example the quotes
have priority 3, the curves 2 and the PVs 1.

### 2.3 Execution

1. Each node counts the inputs it is waiting for. Nodes waiting for none enter
   the ready queue.
2. A free worker takes the ready node with the highest priority and runs it.
3. When a node finishes, the count of each dependent drops by one. A dependent
   that reaches zero enters the queue.
4. The run ends when every scheduled node has finished, failed or been skipped.

These are not fixed stages. Trade B can start while the forecast curve is still
being computed. The only guarantee is that a node runs after all its inputs.

| Call | What it computes |
| --- | --- |
| `run` | Every node |
| `run_to` | The requested results and what they depend on |
| `run_incremental` | Changed nodes and everything downstream; other results come from the cache |
| `graph_session::evaluate` | The requested results, and only what they need that is missing |

### 2.4 Changing a quote

In a session, a quote is an input node: it has no function, and the session
holds its value.

```cpp
graph_session base(g, executor);
base.set_input(estr_quote, 0.021);
base.set_input(euribor_quote, 0.025);
base.evaluate({pv_a, pv_b});

graph_session bumped = base;             // a scenario
bumped.set_input(euribor_quote, 0.026);  // drops nodes 3 and 4
bumped.evaluate({pv_a, pv_b});           // computes nodes 3 and 4
```

Copying a session copies pointers, not results. The base and the scenario share
the discount curve and the PV of trade B. The graph is not rebuilt.

Discovery is repeated only when the structure changes, for example for a new
trade, another curve setup or a new valuation date.

## 3 Comparison with PyTorch

The scheduler follows PyTorch's autograd engine. Freezing a graph and pruning it
resembles `torch.fx`. Graph is a general task graph and computes no gradients.

| Graph | PyTorch equivalent |
| --- | --- |
| Input counters and a ready queue | The same mechanism in the autograd engine |
| `resolve()` records an edge when a dependency is requested | Autograd records edges as operations are called |
| `run_to` | `backward(inputs=...)` and `autograd.grad` |
| `prune_to_sinks` on a frozen graph | Dead-code elimination in `torch.fx` |

| Difference | Graph | PyTorch autograd |
| --- | --- | --- |
| When the graph is recorded | Before any computation | During the forward pass, while values are computed |
| What execution does | Computes values, from inputs to result | Computes gradients, from the result back to the inputs |
| Lifetime | Kept and run many times | Rebuilt in each forward pass |
| Priority | Longest path to a final result | Mostly the most recently created operation first |
| Several values reaching a node | Separate, ordered inputs | Gradients for the same input are summed |
| Reuse between runs | `graph_session`, `run_incremental` | None |
| After an error | Independent branches continue | The backward pass stops |
| Running a graph inside a node | Hangs on the same executor | Supported |

Because everything is discovered before anything is computed, the overall model
is closer to Dask or TensorFlow 1. This suits prices and scenarios, where the
structure stays fixed while quotes change. Sensitivities need a backward pass,
which section 4.6 describes.

## 4 Instruments and markets on Graph

### 4.1 What already exists

Instruments already has a pricing pipeline:

```text
swap_pricer -> accumulate -> request_set -> precompute -> price
```

`request_set` already shares equal payment dates and observations between
trades, so Graph does not need to repeat that work. Its `requirements()` lists
the market keys a portfolio needs. `market_environment` holds the curve behind
each key, but the caller must build every curve. Building them from their
dependencies is the planned R2 step, `market_builder::discover`. That is the
step Graph fits, and what the optional engine target in Instruments
(`engine/`) does.

### 4.2 Mapping

```mermaid
flowchart LR
    Q[Quotes and fixings] --> C[Curves]
    C --> E[market_environment]
    E --> P[precomputed]
    P --> T[Groups of trades]
    T --> S[Prices]
```

| Concept | Role in the graph |
| --- | --- |
| Quote, fixing series | Input node, set through the session |
| `discount_key`, `forecast_key` | One node per key, returning a `shared_ptr` to a const curve |
| Curves solved together | One calibration node, and one small node to extract each curve |
| Calibration instruments | Fixed data held by the calibration node; only their quotes are inputs |
| `market_environment` | One node that collects the curves |
| `precomputed` | One node that evaluates the whole `request_set` |
| Trades | No node of their own; their requirements decide which keys are built |
| Pricing | One node per group of trades, and one that joins the results |

Results should be shared pointers to immutable objects. The executor copies each
input, and copying a pointer is cheap.

A requirement whose `required_` flag is false is a fallback. The adapter adds an
edge for it only when the market has a rule for that forecast.

### 4.3 Why trades are not nodes

A node costs 0.25 to 3.6 µs before it does any work, and more threads made small
nodes slower. An Instruments benchmark reports 0.05 to 0.44 µs for one PV from
cache, depending on the swap.

An early prototype priced a book of 2,000 swaps after one quote change:

| Approach | Median time |
| --- | ---: |
| Graph, 100 trades per node | 116 µs |
| Plain loop, one thread, full repricing | 198 µs |
| Graph, one trade per node | 1,960 µs |

With 100 trades per node the total differed from `portfolio::price` by 3e-8 on a
PV of 29.4 million. With one trade per node it was identical. Changing a EURIBOR
quote rebuilt 2 of the 4 curves.

The prototype used simple formula curves and 10 distinct swaps, and it predates
the fixes in section 5.1. It only shows how to size the nodes. The engine prices
256 trades per node by default.

### 4.4 Measured with calibrated curves

The engine was measured on 2,000 different EUR swaps of 1 to 29 years. Each of
the two curves was calibrated to 15 swap quotes, from 1 to 30 years. "Direct"
calls the same calibration and `portfolio::price` on one thread, without a graph.

| Work | Direct | Session, 1 thread | Session, 4 threads |
| --- | ---: | ---: | ---: |
| One EURIBOR quote changes | 5.5 to 5.9 ms | 1.9 to 2.1 ms | 1.5 to 1.6 ms |
| One ESTR quote changes | 5.5 to 5.9 ms | 5.4 to 5.9 ms | 5.0 to 5.2 ms |
| 30 scenarios, one quote each | 157 to 178 ms | 108 to 120 ms | 96 to 100 ms |

Prices were identical to the direct ones in every scenario.

- **The gain comes from reuse, not from threads.** A EURIBOR quote keeps the ESTR
  curve. An ESTR quote changes everything, so there is nothing to reuse.
- **The work is mostly a chain.** Calibrating ESTR takes 3.5 ms, calibrating
  EURIBOR 0.3 ms, `precompute` 1.0 ms, and pricing all trades 0.6 to 0.8 ms. Only
  the last is split between threads.
- **ESTR calibration is slow because of the pricer, not the solver.** The solver
  needs 5 or 6 evaluations per quote. One par rate takes 84 µs for a 30-year
  ESTR swap and 2.9 µs for a 1-year one.
- **Finding the structure is cheap:** 0.03 ms for this book.

The ranges cover the medians of four runs on one 14-core Apple silicon Mac, in a
Release build.

### 4.5 Ownership

| Repository | Owns |
| --- | --- |
| Graph | Discovery, scheduling and caching; no financial types |
| Market | Curves, fixings and their adjoints; no dependency on Graph |
| Instruments core | Pricers, requests and `precompute`; no dependency on Graph |
| Instruments, optional engine target | Curve calibration, and the adapter that finds and builds the market on Graph |

`keyed_graph_builder` stores keys in hash maps. The engine wraps the market keys
in a type of its own with a `std::hash`, so Instruments core needs no change.

### 4.6 Rules for the adapter

- **Missing inputs.** Try every dependency before returning a failure, so that
  one pass finds all the missing quotes. Each missing key is resolved once per
  request. Before failed keys were remembered, this rule took exponential time:
  25 levels with one missing quote needed 392,835 calls, and now need 27.
- **Fixings.** A spot-starting EURIBOR swap fixes on the valuation date. Its curve
  therefore depends on the fixing series, even before the fixing is published.
- **Valuation date.** Use one graph per date, because requirements depend on it.
- **Scenarios.** Copy the session when a scenario changes input values. Put the
  scenario in the key only if it changes the structure, and then only for the
  nodes it affects.
- **Pure functions.** A session reuses a result until one of its inputs is set
  again. A node must therefore read nothing but its inputs and fixed data.
- **Calibration.** Keep solver iterations inside one node. Do not run a graph on
  the same executor from inside a node.
- **Sensitivities.** Keep the backward pass in Instruments. It visits the nodes
  in reverse order and sums the sensitivities that reach each curve. Market
  provides `df_aad`, `rate_aad` and `finalize_aad`. Going from curve parameters
  back to quotes also needs the Jacobian of each calibration node.
  [TestGraphAad.cpp](../Testing/Cxx/TestGraphAad.cpp) shows the pattern without
  any pricing type: the backward pass is ordinary nodes in the same graph, and a
  solver node is differentiated at its solution.

## 5 State of Graph

### 5.1 Defects found and fixed

Each fix has a regression test that failed before it.

| Defect | Behavior now |
| --- | --- |
| The first run of a new executor could use one worker | It uses the requested number of threads |
| Discovery dropped the edge to a dependency that another consumer had resolved | Every consumer gets its edge |
| A resolver that threw left its key in progress, and a retry reported a cycle | The key can be resolved again |
| An exception while copying an input or a cached result ended the process | The node fails and its dependents are skipped |
| `add_subdirectory(Graph)` failed to configure | A host project can embed Graph |
| A key whose hash threw while a resolution ended stopped the process | The exception reaches the caller of `resolve()` |

The second fix changed `is_resolved()`. While a key is being resolved, it now
means "already a dependency of this key". Outside a resolution it still means
"this key has a node".

### 5.2 Open limits

- Running a graph from inside a node, on the same executor, hangs.
- A node whose new result equals its old one still recomputes everything
  downstream.
- Setting an input to its current value also counts as a change.
- A session evaluates one request at a time. Scenarios run one after the other
  on an executor.
- Versions are frozen into the graph, so `run_incremental` needs another build to
  publish a new one. A session does not use versions.
- `find_package(Graph)` fails unless Parallel is installed separately. The
  exported target does not link Parallel, although `graph_executor.h` includes
  `parallel.h`.

## 6 Next steps

The first slice exists in Instruments: ESTR quotes, a calibrated discount curve, a
EURIBOR 6M curve and swaps, compared with direct calls. The measurements above
suggest this order:

1. **Speed up long overnight swaps in the pricer.** This helps every price and
   makes up most of the calibration time.
2. **Split `precompute` by market key**, so that a EURIBOR quote does not read
   the discount curve again.
3. **Run scenarios in parallel.** They are independent, unlike the steps of one
   valuation.
4. **Return the Jacobian from calibration**, for sensitivities to quotes.

The engine only builds against a Graph checkout. An installed Graph needs the
packaging gap in section 5.2 closed first.

The operation catalog, planner and binding tables proposed in
[README.md](README.md) are postponed. The session covers the immediate need with
much less code.
