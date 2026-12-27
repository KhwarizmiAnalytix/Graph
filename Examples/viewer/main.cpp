// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <algorithm>
#include <any>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xgraph_builder.h"
#include "xgraph_call.h"
#include "xgraph_discovery.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"
#include "xgraph_trace.h"

using namespace xgraph;

namespace
{

struct json_value
{
    enum class kind : std::uint8_t
    {
        null,
        boolean,
        number,
        string,
        array,
        object
    };

    // Defined after json_value is complete. std::pair requires complete
    // element types, and libstdc++ instantiates the destructor while this
    // struct is still incomplete.
    struct member;

    kind                    type_    = kind::null;
    bool                    boolean_ = false;
    double                  number_  = 0.0;
    std::string             string_;
    std::vector<json_value> array_;
    std::vector<member>     object_;

    const json_value* field(const std::string& name) const;
};

struct json_value::member
{
    std::string first;
    json_value  second;
};

const json_value* json_value::field(const std::string& name) const
{
    for (const auto& entry : object_)
    {
        if (entry.first == name)
        {
            return &entry.second;
        }
    }
    return nullptr;
}

class json_parser
{
public:
    explicit json_parser(const std::string& text) : text_(text) {}

    json_value parse()
    {
        skip();
        json_value value = parse_value();
        skip();
        if (pos_ != text_.size())
        {
            throw std::runtime_error("trailing JSON input");
        }
        return value;
    }

private:
    void skip()
    {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_])))
        {
            ++pos_;
        }
    }

    char peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }

    char take()
    {
        if (pos_ >= text_.size())
        {
            throw std::runtime_error("unexpected end of JSON");
        }
        return text_[pos_++];
    }

    json_value parse_value()
    {
        skip();
        const char ch = peek();
        if (ch == '{')
        {
            return parse_object();
        }
        if (ch == '[')
        {
            return parse_array();
        }
        if (ch == '"')
        {
            json_value value;
            value.type_   = json_value::kind::string;
            value.string_ = parse_string();
            return value;
        }
        if (ch == 't' || ch == 'f')
        {
            return parse_bool();
        }
        if (ch == 'n')
        {
            expect("null");
            return {};
        }
        return parse_number();
    }

    json_value parse_object()
    {
        json_value value;
        value.type_ = json_value::kind::object;
        take();
        skip();
        if (peek() == '}')
        {
            take();
            return value;
        }
        while (true)
        {
            skip();
            const std::string key = parse_string();
            skip();
            if (take() != ':')
            {
                throw std::runtime_error("expected ':' in JSON object");
            }
            value.object_.emplace_back(key, parse_value());
            skip();
            const char ch = take();
            if (ch == '}')
            {
                return value;
            }
            if (ch != ',')
            {
                throw std::runtime_error("expected ',' in JSON object");
            }
        }
    }

    json_value parse_array()
    {
        json_value value;
        value.type_ = json_value::kind::array;
        take();
        skip();
        if (peek() == ']')
        {
            take();
            return value;
        }
        while (true)
        {
            value.array_.push_back(parse_value());
            skip();
            const char ch = take();
            if (ch == ']')
            {
                return value;
            }
            if (ch != ',')
            {
                throw std::runtime_error("expected ',' in JSON array");
            }
        }
    }

    std::string parse_string()
    {
        if (take() != '"')
        {
            throw std::runtime_error("expected JSON string");
        }
        std::string out;
        while (true)
        {
            const char ch = take();
            if (ch == '"')
            {
                return out;
            }
            if (ch == '\\')
            {
                const char esc = take();
                switch (esc)
                {
                case '"':
                case '\\':
                case '/':
                    out += esc;
                    break;
                case 'b':
                    out += '\b';
                    break;
                case 'f':
                    out += '\f';
                    break;
                case 'n':
                    out += '\n';
                    break;
                case 'r':
                    out += '\r';
                    break;
                case 't':
                    out += '\t';
                    break;
                default:
                    throw std::runtime_error("unsupported JSON escape");
                }
            }
            else
            {
                out += ch;
            }
        }
    }

    json_value parse_bool()
    {
        json_value value;
        value.type_ = json_value::kind::boolean;
        if (peek() == 't')
        {
            expect("true");
            value.boolean_ = true;
        }
        else
        {
            expect("false");
            value.boolean_ = false;
        }
        return value;
    }

    json_value parse_number()
    {
        const std::size_t start = pos_;
        if (peek() == '-')
        {
            take();
        }
        while (std::isdigit(static_cast<unsigned char>(peek())))
        {
            take();
        }
        if (peek() == '.')
        {
            take();
            while (std::isdigit(static_cast<unsigned char>(peek())))
            {
                take();
            }
        }
        if (peek() == 'e' || peek() == 'E')
        {
            take();
            if (peek() == '+' || peek() == '-')
            {
                take();
            }
            while (std::isdigit(static_cast<unsigned char>(peek())))
            {
                take();
            }
        }
        json_value value;
        value.type_   = json_value::kind::number;
        value.number_ = std::strtod(text_.c_str() + start, nullptr);
        return value;
    }

    void expect(const char* token)
    {
        for (const char* p = token; *p != '\0'; ++p)
        {
            if (take() != *p)
            {
                throw std::runtime_error("invalid JSON token");
            }
        }
    }

    const std::string& text_;
    std::size_t        pos_ = 0;
};

std::string json_escape(const std::string& text)
{
    std::string out;
    for (const char ch : text)
    {
        if (ch == '"' || ch == '\\')
        {
            out += '\\';
        }
        out += ch;
    }
    return out;
}

node_work delayed(node_work work, int slow_ms)
{
    if (slow_ms <= 0)
    {
        return work;
    }
    return [work = std::move(work), slow_ms](const node_inputs& inputs) -> std::any
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms));
        return work(inputs);
    };
}

double area(const double& width, const double& height)
{
    return width * height;
}
double cost(const double& surface, const double& rate)
{
    return surface * rate;
}

struct fx_spot
{
    double rate;
};
struct deposit_quotes
{
    double rate;
    double maturity_years;
};
struct ois_quotes
{
    double fixed_rate;
    int    tenor_count;
};
struct discount_curve
{
    double df_1y;
};
struct ois_curve
{
    double df_1y;
    int    tenor_count;
};
struct pricing_engine
{
    double fx_rate;
    double domestic_df;
    double ois_df;
};
struct portfolio_npv
{
    double value;
};

std::optional<recipe<std::string>> market_rule(
    const std::string& key, int slow_ms, bool fail_deposit)
{
    using step = recipe<std::string>;
    if (key == "fx_spot")
    {
        return step{key,
            {},
            delayed([](const node_inputs&) -> std::any { return fx_spot{1.08}; }, slow_ms)};
    }
    if (key == "usd_deposit")
    {
        node_work work = fail_deposit ? node_work([](const node_inputs&) -> std::any
                                            { throw std::runtime_error("negative deposit rate"); })
                                      : node_work([](const node_inputs&) -> std::any
                                            { return deposit_quotes{0.052, 1.0}; });
        return step{key, {}, delayed(std::move(work), slow_ms)};
    }
    if (key == "ois_quotes")
    {
        return step{key,
            {},
            delayed([](const node_inputs&) -> std::any { return ois_quotes{0.048, 4}; }, slow_ms)};
    }
    if (key == "discount_curve")
    {
        return step{key,
            {"fx_spot", "usd_deposit"},
            delayed(
                call([](const fx_spot& fx, const deposit_quotes& dep)
                    { return discount_curve{std::exp(-dep.rate * dep.maturity_years) * fx.rate}; }),
                slow_ms)};
    }
    if (key == "ois_curve")
    {
        return step{key,
            {"ois_quotes"},
            delayed(call([](const ois_quotes& q)
                        { return ois_curve{std::exp(-q.fixed_rate), q.tenor_count}; }),
                slow_ms)};
    }
    if (key == "swap_pricing_engine")
    {
        return step{key,
            {"fx_spot", "discount_curve", "ois_curve"},
            delayed(call([](const fx_spot& fx, const discount_curve& dom, const ois_curve& ois)
                        { return pricing_engine{fx.rate, dom.df_1y, ois.df_1y}; }),
                slow_ms)};
    }
    if (key == "portfolio_npv")
    {
        return step{key,
            {"swap_pricing_engine"},
            delayed(call([](const pricing_engine& eng)
                        { return portfolio_npv{1'000'000.0 * (eng.domestic_df - eng.ois_df)}; }),
                slow_ms)};
    }
    return std::nullopt;
}

std::string format_double(double value)
{
    std::ostringstream out;
    out.setf(std::ios::fixed);
    out.precision(6);
    out << value;
    std::string text = out.str();
    while (text.size() > 1 && text.back() == '0')
    {
        text.pop_back();
    }
    if (!text.empty() && text.back() == '.')
    {
        text.pop_back();
    }
    return text;
}

class viewer_engine
{
public:
    std::string handle(const json_value& request)
    {
        try
        {
            const json_value* cmd = request.field("cmd");
            if (cmd == nullptr || cmd->type_ != json_value::kind::string)
            {
                return error("missing cmd");
            }
            if (cmd->string_ == "hello")
            {
                return hello();
            }
            if (cmd->string_ == "load")
            {
                return load(request);
            }
            if (cmd->string_ == "set_input")
            {
                return set_input(request);
            }
            if (cmd->string_ == "evaluate")
            {
                return evaluate(request);
            }
            if (cmd->string_ == "state")
            {
                return state();
            }
            return error("unknown cmd");
        }
        catch (const std::exception& ex)
        {
            return error(ex.what());
        }
    }

    bool dump_default(const std::string& graph_id, const std::string& path)
    {
        json_value load_req;
        load_req.type_ = json_value::kind::object;
        json_value graph;
        graph.type_   = json_value::kind::string;
        graph.string_ = graph_id;
        load_req.object_.emplace_back("graph", graph);
        json_value slow;
        slow.type_   = json_value::kind::number;
        slow.number_ = 0;
        load_req.object_.emplace_back("slow_ms", slow);
        const std::string loaded = load(load_req);
        if (loaded.find("\"ok\":true") == std::string::npos)
        {
            return false;
        }
        json_value eval;
        eval.type_ = json_value::kind::object;
        evaluate(eval);
        return trace_.write(path);
    }

private:
    std::string hello() const
    {
        return "{\"ok\":true,\"graphs\":["
               "{\"id\":\"wall\",\"title\":\"Wall area and cost\"},"
               "{\"id\":\"market\",\"title\":\"Market data pricing\"},"
               "{\"id\":\"diamond\",\"title\":\"Diamond with optional failure\"}"
               "]}";
    }

    std::string error(const std::string& message) const
    {
        return std::string("{\"ok\":false,\"error\":\"") + json_escape(message) + "\"}";
    }

    std::string state()
    {
        if (!graph_)
        {
            return error("no graph loaded");
        }
        refresh_session();
        return std::string("{\"ok\":true,\"graph_id\":\"") + json_escape(graph_id_) +
               "\",\"threads\":" + std::to_string(threads_) +
               ",\"slow_ms\":" + std::to_string(slow_ms_) +
               ",\"fail\":" + (fail_ ? "true" : "false") + ",\"trace\":" + trace_.to_json(false) +
               "}";
    }

    int int_field(const json_value& request, const char* name, int fallback) const
    {
        const json_value* field = request.field(name);
        if (field == nullptr || field->type_ != json_value::kind::number)
        {
            return fallback;
        }
        return static_cast<int>(field->number_);
    }

    bool bool_field(const json_value& request, const char* name, bool fallback) const
    {
        const json_value* field = request.field(name);
        if (field == nullptr || field->type_ != json_value::kind::boolean)
        {
            return fallback;
        }
        return field->boolean_;
    }

    std::string load(const json_value& request)
    {
        const json_value* graph = request.field("graph");
        if (graph == nullptr || graph->type_ != json_value::kind::string)
        {
            return error("load needs graph");
        }
        graph_id_ = graph->string_;
        threads_  = std::max(1, int_field(request, "threads", threads_ == 0 ? 4 : threads_));
        slow_ms_  = std::max(0, int_field(request, "slow_ms", slow_ms_));
        fail_     = bool_field(request, "fail", fail_);
        build_graph();
        reset_runtime();
        apply_default_inputs();
        return state();
    }

    std::string set_input(const json_value& request)
    {
        if (!session_)
        {
            return error("no graph loaded");
        }
        const json_value* id    = request.field("id");
        const json_value* value = request.field("value");
        if (id == nullptr || id->type_ != json_value::kind::number || value == nullptr ||
            value->type_ != json_value::kind::number)
        {
            return error("set_input needs numeric id and value");
        }
        const node_id node = static_cast<node_id>(id->number_);
        if (!session_->set_input(node, value->number_))
        {
            return error("node is not an input");
        }
        inputs_[node] = value->number_;
        return state();
    }

    std::string evaluate(const json_value& request)
    {
        if (!session_)
        {
            return error("no graph loaded");
        }
        const int  threads = std::max(1, int_field(request, "threads", threads_));
        const int  slow    = std::max(0, int_field(request, "slow_ms", slow_ms_));
        const bool fail    = bool_field(request, "fail", fail_);
        if (threads != threads_ || slow != slow_ms_ || fail != fail_)
        {
            threads_         = threads;
            slow_ms_         = slow;
            fail_            = fail;
            const auto saved = inputs_;
            build_graph();
            reset_runtime();
            inputs_ = saved;
            for (const auto& entry : inputs_)
            {
                session_->set_input(entry.first, entry.second);
            }
        }

        std::vector<node_id> targets;
        const json_value*    requested = request.field("targets");
        if (requested != nullptr && requested->type_ == json_value::kind::array)
        {
            for (const json_value& item : requested->array_)
            {
                targets.push_back(static_cast<node_id>(item.number_));
            }
        }
        else
        {
            for (node_id id = 0; id < graph_->node_count(); ++id)
            {
                if (graph_->successor_range(id).empty())
                {
                    targets.push_back(id);
                }
            }
        }

        xgraph_evaluate_options options;
        options.run_id = ++run_id_;
        trace_.begin_run(options.run_id, targets);
        const xgraph_execution_status status = session_->evaluate(targets, options);
        trace_.end_run(status);
        refresh_session();
        return state();
    }

    void refresh_session()
    {
        trace_.capture_graph(*graph_);
        trace_.capture_session(*session_,
            [this](node_id id, const std::any& value) { return print_value(id, value); });
    }

    std::string print_value(node_id, const std::any& value) const
    {
        if (value.type() == typeid(double))
        {
            return format_double(std::any_cast<double>(value));
        }
        if (value.type() == typeid(fx_spot))
        {
            return "fx " + format_double(std::any_cast<fx_spot>(value).rate);
        }
        if (value.type() == typeid(deposit_quotes))
        {
            const auto& q = std::any_cast<deposit_quotes>(value);
            return "deposit " + format_double(q.rate);
        }
        if (value.type() == typeid(ois_quotes))
        {
            const auto& q = std::any_cast<ois_quotes>(value);
            return "ois " + format_double(q.fixed_rate);
        }
        if (value.type() == typeid(discount_curve))
        {
            return "df " + format_double(std::any_cast<discount_curve>(value).df_1y);
        }
        if (value.type() == typeid(ois_curve))
        {
            return "ois df " + format_double(std::any_cast<ois_curve>(value).df_1y);
        }
        if (value.type() == typeid(pricing_engine))
        {
            const auto& e = std::any_cast<pricing_engine>(value);
            return "engine fx " + format_double(e.fx_rate);
        }
        if (value.type() == typeid(portfolio_npv))
        {
            return "npv " + format_double(std::any_cast<portfolio_npv>(value).value);
        }
        return {};
    }

    void build_graph()
    {
        if (graph_id_ == "wall")
        {
            graph_ = build_wall();
            return;
        }
        if (graph_id_ == "market")
        {
            graph_ = build_market();
            return;
        }
        if (graph_id_ == "diamond")
        {
            graph_ = build_diamond();
            return;
        }
        throw std::runtime_error("unknown graph");
    }

    std::shared_ptr<xgraph_dependency_graph> build_wall()
    {
        xgraph_builder builder;
        width_              = builder.add_input("width");
        height_             = builder.add_input("height");
        rate_               = builder.add_input("rate");
        const node_id wall  = builder.add_node("area", delayed(call(area), slow_ms_));
        const node_id total = builder.add_node("cost", delayed(call(cost), slow_ms_));
        builder.depends_on(wall, width_).depends_on(wall, height_);
        builder.depends_on(total, wall).depends_on(total, rate_);
        std::shared_ptr<xgraph_dependency_graph> graph;
        if (!builder.build(graph).ok())
        {
            throw std::runtime_error("wall graph failed to build");
        }
        return graph;
    }

    std::shared_ptr<xgraph_dependency_graph> build_market()
    {
        const auto found = discover<std::string>({"portfolio_npv"},
            [this](const std::string& key) { return market_rule(key, slow_ms_, fail_); });
        if (!found.ok())
        {
            throw std::runtime_error("market graph failed to build");
        }
        return std::const_pointer_cast<xgraph_dependency_graph>(found.graph_);
    }

    std::shared_ptr<xgraph_dependency_graph> build_diamond()
    {
        xgraph_builder builder;
        diamond_input_     = builder.add_input("source");
        const node_id left = builder.add_node(
            "left", delayed(call([](const double& x) { return x + 1.0; }), slow_ms_));
        node_work     right_work = fail_ ? node_work([](const node_inputs&) -> std::any
                                           { throw std::runtime_error("right branch failed"); })
                                         : node_work(call([](const double& x) { return x * 2.0; }));
        const node_id right = builder.add_node("right", delayed(std::move(right_work), slow_ms_));
        const node_id join  = builder.add_node("join",
            delayed(call([](const double& a, const double& b) { return a + b; }), slow_ms_));
        const node_id side  = builder.add_node(
            "independent", delayed([](const node_inputs&) -> std::any { return 42.0; }, slow_ms_));
        builder.depends_on(left, diamond_input_).depends_on(right, diamond_input_);
        builder.depends_on(join, left).depends_on(join, right);
        std::shared_ptr<xgraph_dependency_graph> graph;
        if (!builder.build(graph).ok())
        {
            throw std::runtime_error("diamond graph failed to build");
        }
        (void)side;
        return graph;
    }

    void reset_runtime()
    {
        session_.reset();
        executor_.reset();
        xgraph_executor_options options;
        options.number_of_threads = threads_;
        options.on_node_event     = trace_.recorder();
        executor_                 = std::make_unique<xgraph_executor>(options);
        session_                  = std::make_unique<xgraph_session>(graph_, *executor_);
        inputs_.clear();
        trace_.clear();
        trace_.capture_graph(*graph_);
    }

    void apply_default_inputs()
    {
        if (graph_id_ == "wall")
        {
            set_default(width_, 4.0);
            set_default(height_, 2.5);
            set_default(rate_, 12.0);
            refresh_session();
            return;
        }
        if (graph_id_ == "diamond")
        {
            set_default(diamond_input_, 3.0);
        }
        refresh_session();
    }

    void set_default(node_id id, double value)
    {
        session_->set_input(id, value);
        inputs_[id] = value;
    }

    std::string                              graph_id_ = "wall";
    int                                      threads_  = 4;
    int                                      slow_ms_  = 80;
    bool                                     fail_     = false;
    std::uint64_t                            run_id_   = 0;
    node_id                                  width_ = 0, height_ = 0, rate_ = 0;
    node_id                                  diamond_input_ = 0;
    std::shared_ptr<xgraph_dependency_graph> graph_;
    std::unique_ptr<xgraph_executor>         executor_;
    std::unique_ptr<xgraph_session>          session_;
    std::unordered_map<node_id, double>      inputs_;
    xgraph_trace                             trace_;
};

}  // namespace

int main(int argc, char** argv)
{
    try
    {
        bool        rpc = false;
        std::string dump;
        std::string graph = "wall";
        for (int i = 1; i < argc; ++i)
        {
            const std::string arg = argv[i];
            if (arg == "--rpc")
            {
                rpc = true;
            }
            else if (arg == "--dump" && i + 1 < argc)
            {
                dump = argv[++i];
            }
            else if (arg == "--graph" && i + 1 < argc)
            {
                graph = argv[++i];
            }
            else if (arg == "--help")
            {
                std::cout << "xgraph_viewer --rpc\n"
                             "xgraph_viewer --dump FILE [--graph wall|market|diamond]\n";
                return 0;
            }
        }

        viewer_engine engine;
        if (!dump.empty())
        {
            return engine.dump_default(graph, dump) ? 0 : 1;
        }
        if (!rpc)
        {
            std::cerr << "pass --rpc or --dump FILE\n";
            return 1;
        }

        std::string line;
        while (std::getline(std::cin, line))
        {
            if (line.empty())
            {
                continue;
            }
            try
            {
                const json_value request = json_parser(line).parse();
                std::cout << engine.handle(request) << '\n' << std::flush;
            }
            catch (const std::exception& ex)
            {
                std::string message = ex.what();
                std::string escaped;
                for (const char ch : message)
                {
                    if (ch == '"' || ch == '\\')
                    {
                        escaped += '\\';
                    }
                    escaped += ch;
                }
                std::cout << "{\"ok\":false,\"error\":\"" << escaped << "\"}" << '\n' << std::flush;
            }
        }
        return 0;
    }
    catch (const std::exception& ex)
    {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
