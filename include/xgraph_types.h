// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "xgraph_node_inputs.h"

namespace xgraph
{

/// Dense, sequentially-assigned identifier for a node within one xgraph_builder.
using node_id = std::size_t;

/// Identity of one frozen graph. Assigned when xgraph_builder::build() succeeds.
using graph_id = std::uint64_t;

/**
 * @brief A node together with the graph that owns it.
 *
 * node_id values are local to a graph. Passing a handle into a session checks
 * that the graph matches, so an id from another graph cannot silently name a
 * different node. The scheduler still uses compact node_id values internally.
 */
struct node_handle
{
    graph_id graph_ = 0;
    node_id  node_  = 0;
};

/**
 * @brief A node's unit of work.
 *
 * Reads its dependencies' results, in the order they were declared via
 * xgraph_builder::depends_on, and returns this node's own (type-erased)
 * result. Work that takes a `const std::vector<std::any>&` receives a copy of
 * the inputs; work that takes `const node_inputs&` reads them in place. See
 * also xgraph::call() in xgraph_call.h. A node without dependencies and with
 * no work at all (nullptr) is an input: see xgraph_builder::add_input.
 *
 * XGraph relies on two things it cannot check: work reads nothing but its
 * inputs, and a result can be read from several threads at once.
 */
using node_work = std::function<std::any(const node_inputs& inputs)>;

/// Outcome of xgraph_builder::build().
enum class xgraph_build_status_code : std::uint8_t
{
    ok,
    cycle_detected,
    unknown_node_reference,
    missing_work
};

/**
 * @brief Result of xgraph_builder::build().
 *
 * A small status/result type in place of exceptions.
 */
class [[nodiscard]] xgraph_status
{
public:
    static xgraph_status success() { return xgraph_status(xgraph_build_status_code::ok, {}); }

    static xgraph_status failure(xgraph_build_status_code code, std::string message)
    {
        return xgraph_status(code, std::move(message));
    }

    bool                     ok() const { return code_ == xgraph_build_status_code::ok; }
    xgraph_build_status_code code() const { return code_; }
    const std::string&       message() const { return message_; }

    explicit operator bool() const { return ok(); }

private:
    xgraph_status(xgraph_build_status_code code, std::string message)
        : code_(code), message_(std::move(message))
    {
    }

    xgraph_build_status_code code_;
    std::string              message_;
};

/// Outcome of xgraph_session::evaluate().
enum class xgraph_execution_status_code : std::uint8_t
{
    ok,
    node_failed,
    cancelled,
    invalid_target
};

/// What happened to a node. `started` appears only in events.
enum class xgraph_node_state : std::uint8_t
{
    started,
    succeeded,
    failed,
    skipped,
    cancelled
};

/// A node that did not produce a result.
struct xgraph_node_outcome
{
    node_id            node_  = 0;
    xgraph_node_state  state_ = xgraph_node_state::failed;  ///< failed, skipped or cancelled
    std::exception_ptr error_;    ///< what the work threw; null unless failed
    std::string        message_;  ///< the text of error_; empty unless failed
};

/// Passed to xgraph_executor_options::on_node_event.
struct xgraph_node_event
{
    std::uint64_t      run_id_;
    node_id            node_;
    const std::string& name_;
    xgraph_node_state  state_;
    std::exception_ptr error_;  ///< null unless failed
};

/**
 * @brief Requests that a run stop early. Copies share the request.
 *
 * Nodes not yet started are skipped; running nodes finish.
 */
class xgraph_cancel_token
{
public:
    void cancel() const { flag_->store(true, std::memory_order_release); }
    bool cancelled() const { return flag_->load(std::memory_order_acquire); }

private:
    std::shared_ptr<std::atomic<bool>> flag_ = std::make_shared<std::atomic<bool>>(false);
};

/**
 * @brief Result of xgraph_session::evaluate().
 *
 * Exceptions thrown by node work do not escape the executor. outcomes() lists
 * every node that failed, was skipped or was cancelled, in node order;
 * failed_node() and message() describe the failed node with the lowest id. A
 * node that depends, directly or transitively, on a failed node is skipped.
 */
class [[nodiscard]] xgraph_execution_status
{
public:
    static xgraph_execution_status success()
    {
        return xgraph_execution_status(xgraph_execution_status_code::ok, 0, {});
    }

    static xgraph_execution_status failure(node_id failed_node, std::string message)
    {
        return xgraph_execution_status(
            xgraph_execution_status_code::node_failed, failed_node, std::move(message));
    }

    static xgraph_execution_status cancelled(std::string message)
    {
        return xgraph_execution_status(
            xgraph_execution_status_code::cancelled, 0, std::move(message));
    }

    /// A requested node is outside the graph, so nothing ran.
    static xgraph_execution_status invalid_target(node_id target, std::string message)
    {
        return xgraph_execution_status(
            xgraph_execution_status_code::invalid_target, target, std::move(message));
    }

    xgraph_execution_status&& with_outcomes(std::vector<xgraph_node_outcome> outcomes) &&
    {
        outcomes_ = std::move(outcomes);
        return std::move(*this);
    }

    bool                         ok() const { return code_ == xgraph_execution_status_code::ok; }
    xgraph_execution_status_code code() const { return code_; }
    node_id                      failed_node() const { return failed_node_; }
    const std::string&           message() const { return message_; }
    const std::vector<xgraph_node_outcome>& outcomes() const { return outcomes_; }

    explicit operator bool() const { return ok(); }

private:
    xgraph_execution_status(
        xgraph_execution_status_code code, node_id failed_node, std::string message)
        : code_(code), failed_node_(failed_node), message_(std::move(message))
    {
    }

    xgraph_execution_status_code     code_;
    node_id                          failed_node_;
    std::string                      message_;
    std::vector<xgraph_node_outcome> outcomes_;
};

}  // namespace xgraph
