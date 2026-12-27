// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "xgraph_trace.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>
#include <utility>

namespace xgraph
{
namespace
{

std::int64_t now_us()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

const char* state_name(xgraph_node_state state)
{
    switch (state)
    {
    case xgraph_node_state::started:
        return "started";
    case xgraph_node_state::succeeded:
        return "succeeded";
    case xgraph_node_state::failed:
        return "failed";
    case xgraph_node_state::skipped:
        return "skipped";
    case xgraph_node_state::cancelled:
        return "cancelled";
    }
    return "unknown";
}

const char* status_name(xgraph_execution_status_code code)
{
    switch (code)
    {
    case xgraph_execution_status_code::ok:
        return "ok";
    case xgraph_execution_status_code::node_failed:
        return "node_failed";
    case xgraph_execution_status_code::cancelled:
        return "cancelled";
    case xgraph_execution_status_code::invalid_target:
        return "invalid_target";
    }
    return "unknown";
}

std::string json_escape(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char ch : text)
    {
        switch (ch)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (ch < 0x20)
            {
                const char* hex = "0123456789abcdef";
                out += "\\u00";
                const unsigned code = ch;
                out += hex[code >> 4U];
                out += hex[code & 0x0fU];
            }
            else
            {
                out += static_cast<char>(ch);
            }
            break;
        }
    }
    return out;
}

class json_writer
{
public:
    explicit json_writer(bool pretty) : pretty_(pretty) {}

    void begin_object()
    {
        separate();
        out_ << '{';
        ++depth_;
        first_.push_back(true);
    }

    void end_object()
    {
        --depth_;
        newline();
        out_ << '}';
        first_.pop_back();
    }

    void begin_array()
    {
        separate();
        out_ << '[';
        ++depth_;
        first_.push_back(true);
    }

    void end_array()
    {
        --depth_;
        newline();
        out_ << ']';
        first_.pop_back();
    }

    void key(const char* name)
    {
        separate();
        out_ << '"' << name << '"';
        out_ << (pretty_ ? ": " : ":");
        skip_separate_ = true;
    }

    void string(const std::string& value)
    {
        separate();
        out_ << '"' << json_escape(value) << '"';
    }

    void number(std::int64_t value)
    {
        separate();
        out_ << value;
    }

    void number_u(std::uint64_t value)
    {
        separate();
        out_ << value;
    }

    void boolean(bool value)
    {
        separate();
        out_ << (value ? "true" : "false");
    }

    void null()
    {
        separate();
        out_ << "null";
    }

    std::string str() const { return out_.str(); }

private:
    void separate()
    {
        if (skip_separate_)
        {
            skip_separate_ = false;
            return;
        }
        if (first_.empty())
        {
            return;
        }
        if (!first_.back())
        {
            out_ << ',';
        }
        first_.back() = false;
        newline();
    }

    void newline()
    {
        if (!pretty_)
        {
            return;
        }
        out_ << '\n';
        for (int i = 0; i < depth_; ++i)
        {
            out_ << "  ";
        }
    }

    bool               pretty_;
    int                depth_         = 0;
    bool               skip_separate_ = false;
    std::ostringstream out_;
    std::vector<char>  first_;
};

void write_ids(json_writer& json, const std::vector<node_id>& ids)
{
    json.begin_array();
    for (const node_id id : ids)
    {
        json.number_u(id);
    }
    json.end_array();
}

}  // namespace

void xgraph_trace::clear()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    graph_ = nullptr;
    nodes_.clear();
    topological_order_.clear();
    inputs_.clear();
    sinks_.clear();
    edge_count_   = 0;
    longest_path_ = 0;
    run_          = captured_run{};
    previous_runs_.clear();
    have_t0_ = false;
    t0_us_   = 0;
}

void xgraph_trace::capture_graph(const xgraph_dependency_graph& graph)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    graph_ = &graph;
    nodes_.clear();
    topological_order_ = graph.topological_order();
    inputs_.clear();
    sinks_.clear();
    edge_count_   = 0;
    longest_path_ = 0;
    nodes_.resize(graph.node_count());
    for (node_id id = 0; id < graph.node_count(); ++id)
    {
        captured_node& node = nodes_[id];
        node.id_            = id;
        node.name_          = graph.node_at(id).name_;
        node.input_         = graph.is_input(id);
        node.priority_      = graph.priority(id);
        longest_path_       = std::max(longest_path_, node.priority_);
        const auto deps     = graph.dependency_range(id);
        const auto succs    = graph.successor_range(id);
        node.dependencies_.assign(deps.begin(), deps.end());
        node.successors_.assign(succs.begin(), succs.end());
        edge_count_ += node.dependencies_.size();
        if (node.input_)
        {
            inputs_.push_back(id);
        }
        if (node.successors_.empty())
        {
            sinks_.push_back(id);
        }
    }
}

void xgraph_trace::capture_session(const xgraph_session& session, const xgraph_value_printer& print)
{
    if (graph_ == nullptr)
    {
        capture_graph(session.graph());
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    for (captured_node& node : nodes_)
    {
        const std::any* value = session.result(node.id_);
        node.has_value_       = value != nullptr;
        node.value_.clear();
        if (value != nullptr && print)
        {
            node.value_ = print(node.id_, *value);
        }
    }
}

void xgraph_trace::begin_run(std::uint64_t run_id, std::vector<node_id> targets)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!run_.events_.empty() || !run_.status_.empty())
    {
        previous_runs_.push_back(run_);
    }
    run_          = captured_run{};
    run_.run_id_  = run_id;
    run_.targets_ = std::move(targets);
    have_t0_      = false;
    t0_us_        = 0;
}

std::function<void(const xgraph_node_event&)> xgraph_trace::recorder()
{
    return [this](const xgraph_node_event& event)
    {
        captured_event recorded;
        recorded.run_id_ = event.run_id_;
        recorded.node_   = event.node_;
        recorded.name_   = event.name_;
        recorded.state_  = event.state_;
        if (event.error_)
        {
            try
            {
                std::rethrow_exception(event.error_);
            }
            catch (const std::exception& error)
            {
                recorded.message_ = error.what();
            }
            catch (...)
            {
                recorded.message_ = "non-standard exception";
            }
        }
        const std::int64_t                stamp = now_us();
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!have_t0_)
        {
            t0_us_   = stamp;
            have_t0_ = true;
        }
        recorded.t_us_ = stamp - t0_us_;
        if (run_.run_id_ == 0)
        {
            run_.run_id_ = event.run_id_;
        }
        run_.events_.push_back(std::move(recorded));
    };
}

void xgraph_trace::end_run(const xgraph_execution_status& status)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    run_.status_   = status_name(status.code());
    run_.message_  = status.message();
    run_.outcomes_ = status.outcomes();
    if (status.code() == xgraph_execution_status_code::node_failed)
    {
        run_.has_failed_node_ = true;
        run_.failed_node_     = status.failed_node();
    }
    run_.duration_us_.assign(nodes_.size(), -1);
    std::vector<std::int64_t> started(nodes_.size(), -1);
    for (const captured_event& event : run_.events_)
    {
        if (event.node_ >= nodes_.size())
        {
            continue;
        }
        if (event.state_ == xgraph_node_state::started)
        {
            started[event.node_] = event.t_us_;
        }
        else if (started[event.node_] >= 0)
        {
            run_.duration_us_[event.node_] = event.t_us_ - started[event.node_];
        }
    }
}

std::string xgraph_trace::to_json(bool pretty) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    json_writer                       json(pretty);
    json.begin_object();
    json.key("format");
    json.string("xgraph-trace");
    json.key("version");
    json.number(2);

    json.key("graph");
    json.begin_object();
    json.key("node_count");
    json.number_u(nodes_.size());
    json.key("edge_count");
    json.number_u(edge_count_);
    json.key("longest_path");
    json.number_u(longest_path_);
    json.key("topological_order");
    write_ids(json, topological_order_);
    json.key("inputs");
    write_ids(json, inputs_);
    json.key("sinks");
    write_ids(json, sinks_);
    json.key("nodes");
    json.begin_array();
    for (const captured_node& node : nodes_)
    {
        json.begin_object();
        json.key("id");
        json.number_u(node.id_);
        json.key("name");
        json.string(node.name_);
        json.key("kind");
        json.string(node.input_ ? "input" : "computed");
        json.key("priority");
        json.number_u(node.priority_);
        json.key("dependencies");
        write_ids(json, node.dependencies_);
        json.key("successors");
        write_ids(json, node.successors_);
        json.end_object();
    }
    json.end_array();
    json.end_object();

    json.key("session");
    json.begin_object();
    json.key("nodes");
    json.begin_array();
    for (const captured_node& node : nodes_)
    {
        json.begin_object();
        json.key("id");
        json.number_u(node.id_);
        json.key("has_value");
        json.boolean(node.has_value_);
        json.key("value");
        if (node.has_value_ && !node.value_.empty())
        {
            json.string(node.value_);
        }
        else
        {
            json.null();
        }
        json.end_object();
    }
    json.end_array();
    json.end_object();

    json.key("run");
    json.begin_object();
    json.key("run_id");
    json.number_u(run_.run_id_);
    json.key("targets");
    write_ids(json, run_.targets_);
    json.key("status");
    json.string(run_.status_.empty() ? "idle" : run_.status_);
    json.key("message");
    json.string(run_.message_);
    json.key("failed_node");
    if (run_.has_failed_node_)
    {
        json.number_u(run_.failed_node_);
    }
    else
    {
        json.null();
    }
    json.key("events");
    json.begin_array();
    for (const captured_event& event : run_.events_)
    {
        json.begin_object();
        json.key("t_us");
        json.number(event.t_us_);
        json.key("run_id");
        json.number_u(event.run_id_);
        json.key("node");
        json.number_u(event.node_);
        json.key("name");
        json.string(event.name_);
        json.key("state");
        json.string(state_name(event.state_));
        json.key("message");
        json.string(event.message_);
        json.end_object();
    }
    json.end_array();
    json.key("outcomes");
    json.begin_array();
    for (const xgraph_node_outcome& outcome : run_.outcomes_)
    {
        json.begin_object();
        json.key("node");
        json.number_u(outcome.node_);
        json.key("state");
        json.string(state_name(outcome.state_));
        json.key("message");
        json.string(outcome.message_);
        json.end_object();
    }
    json.end_array();
    json.key("durations_us");
    json.begin_array();
    for (const std::int64_t duration : run_.duration_us_)
    {
        json.number(duration);
    }
    json.end_array();
    json.end_object();

    json.key("runs");
    json.begin_array();
    for (const captured_run& previous : previous_runs_)
    {
        json.begin_object();
        json.key("run_id");
        json.number_u(previous.run_id_);
        json.key("status");
        json.string(previous.status_.empty() ? "idle" : previous.status_);
        json.key("message");
        json.string(previous.message_);
        json.end_object();
    }
    json.begin_object();
    json.key("run_id");
    json.number_u(run_.run_id_);
    json.key("status");
    json.string(run_.status_.empty() ? "idle" : run_.status_);
    json.key("message");
    json.string(run_.message_);
    json.end_object();
    json.end_array();

    json.end_object();
    std::string text = json.str();
    if (pretty)
    {
        text += '\n';
    }
    return text;
}

std::string xgraph_trace::to_chrome_trace(bool pretty) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    json_writer                       json(pretty);
    json.begin_array();
    const auto write_run = [&](const captured_run& run)
    {
        std::vector<std::int64_t> started(nodes_.size(), -1);
        for (const captured_event& event : run.events_)
        {
            if (event.node_ >= nodes_.size())
            {
                continue;
            }
            if (event.state_ == xgraph_node_state::started)
            {
                started[event.node_] = event.t_us_;
                continue;
            }
            if (started[event.node_] < 0)
            {
                continue;
            }
            json.begin_object();
            json.key("name");
            json.string(event.name_);
            json.key("ph");
            json.string("X");
            json.key("ts");
            json.number(started[event.node_]);
            json.key("dur");
            json.number(event.t_us_ - started[event.node_]);
            json.key("pid");
            json.number_u(run.run_id_);
            json.key("tid");
            json.number_u(event.node_);
            json.end_object();
        }
    };
    for (const captured_run& previous : previous_runs_)
    {
        write_run(previous);
    }
    write_run(run_);
    json.end_array();
    std::string text = json.str();
    if (pretty)
    {
        text += '\n';
    }
    return text;
}

bool xgraph_trace::write(const std::string& path, bool pretty) const
{
    std::ofstream out(path);
    if (!out)
    {
        return false;
    }
    out << to_json(pretty);
    return static_cast<bool>(out);
}

}  // namespace xgraph
