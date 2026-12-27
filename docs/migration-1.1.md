# Migrating to XGraph 1.1

XGraph 1.1 keeps the 1.0 session, discovery and executor interfaces. Existing
`node_id` calls continue to work. The additions below are optional.

## Asynchronous completion

After a completion callback, XGraph always calls `device_completion::wait()`.
`wait()` must report failure by throwing even when `ready()` is already true,
and it must be safe to call more than once.

An async node is finished only after both:

- the launching worker has finished its bookkeeping;
- the device operation has completed.

`on_node_event` for async completion now runs outside the scheduler lock.

## Sessions

- `set_inputs(updates)` writes several inputs, then invalidates once.
- `handle(id)` returns a `node_handle` for this graph.
- `set_input(node_handle, value)` rejects a handle from another graph.
- `evaluate(executor, targets)` runs on the executor supplied for that call.

The constructing executor must still outlive the session unless every
`evaluate` uses the overload that takes an executor.

## Discovery

A `recipe` may set `async_work_` instead of `work_`. Setting both is rejected.

## Executor options

- `concurrency_budget` shares a helper-thread cap across executors. Calling
  threads still participate. The budget is not a cap on every thread that
  runs a node.
- `max_inflight_async` bounds launched async nodes that have not finished.
  `0` means no limit. The slot is reserved before launch.

Completion waiters run on a waiter thread, not on the CPU helper pool.

## Trace format

The viewer trace `version` is now `2`. Readers of version 1 can still use
`graph`, `session` and `run`. Version 2 adds `runs` and per-node
`durations_us`. `to_chrome_trace()` writes a Chrome Trace / Perfetto array.

## Licence

Noncommercial use remains under PolyForm-Noncommercial-1.0.0. Commercial use
requires a commercial licence from XSigma. See [LICENSE](../LICENSE).
