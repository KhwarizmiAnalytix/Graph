// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <functional>
#include <memory>

#include "common/xgraph_export.h"
#include "xgraph_node_inputs.h"

namespace xgraph
{

/**
 * @brief Handle for device work that a node launched and has not finished.
 *
 * XGraph never talks to CUDA, Metal or any other device API. The caller
 * implements this type with an event, a command-buffer callback or any other
 * completion the backend provides. After `wait()` returns, or after
 * `on_complete` has invoked its callback, the node's device result must be
 * safe to read. Work must not hide host-device copies: transfers stay in the
 * caller's node.
 *
 * `ready()` and `wait()` may be called from the executor threads. `wait()`
 * reports failure by throwing. After `ready()` is true, `wait()` must still
 * report the outcome: success by returning, failure by throwing. `wait()` may
 * be called more than once and must report the same outcome each time. The
 * default `on_complete` waits, then invokes the callback; a backend that can
 * notify without blocking should override it. If `on_complete` throws, XGraph
 * still calls `wait()` so a registration error cannot hide a device failure.
 */
class XGRAPH_VISIBILITY device_completion
{
public:
    XGRAPH_API virtual ~device_completion();

    /// True when the device work has finished, successfully or not.
    XGRAPH_API virtual bool ready() const = 0;

    /// Blocks until the device work has finished. Throws on failure.
    XGRAPH_API virtual void wait() = 0;

    /**
     * @brief Invokes `cb` when the device work finishes.
     *
     * The default implementation calls `wait()` and then `cb`. Override this
     * to register a backend callback so a waiter thread need not block. `cb`
     * may run on a backend thread. `cb` is invoked at most once by XGraph.
     */
    XGRAPH_API virtual void on_complete(std::function<void()> cb);
};

/// Value and optional completion returned by an async node.
struct async_result
{
    std::any                           value;
    std::shared_ptr<device_completion> done;  ///< null means the node is already complete
};

/**
 * @brief Work of a node that may launch device kernels.
 *
 * Returns the node's value and, when the kernels are still running, a
 * completion handle. A null `done` means the node is finished when the
 * function returns, the same as synchronous `node_work`.
 */
using async_node_work = std::function<async_result(const node_inputs& inputs)>;

}  // namespace xgraph
