// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

// Adjoint differentiation (reverse mode) expressed as a graph. XGraph has no
// notion of a derivative: the backward pass is ordinary nodes that read the
// forward ones. This is a demanding client of the library. Every forward value
// is read again late in the run, every dependency is walked in both directions,
// and an adjoint is a sum over consumers.
//
// References are independent of the backward pass: closed forms, forward-mode
// dual numbers, and central differences.

#include <algorithm>
#include <any>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "XGraphTest.h"
#include "xgraph_builder.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"
#include "xgraph_types.h"

using namespace xgraph;

namespace
{

using vec = std::vector<double>;

/// A function of vectors and its reverse derivative.
struct operation
{
    std::function<vec(const std::vector<vec>& x)> value_;

    /// For each argument, y_bar times the derivative of the value y by it.
    std::function<std::vector<vec>(const std::vector<vec>& x, const vec& y, const vec& y_bar)>
        pullback_;

    /// The derivative is constant: pullback_ gets no x and no y, so that the
    /// backward pass does not depend on them.
    bool linear_ = false;
};

/// The nodes of a compiled program, by position of the variable or the output.
struct program
{
    std::shared_ptr<const xgraph_dependency_graph> graph_;
    std::vector<node_id>                           values_;
    std::vector<node_id>                           seeds_;
    /// Empty for a variable that no output depends on.
    std::vector<std::optional<node_id>> adjoints_;

    std::vector<node_id> adjoint_targets() const
    {
        std::vector<node_id> out;
        for (const auto& adjoint : adjoints_)
        {
            if (adjoint)
            {
                out.push_back(*adjoint);
            }
        }
        return out;
    }
};

/// Records operations, then writes them and their backward pass as one graph.
///
/// Each variable that an output depends on gets two backward nodes: "adjoint",
/// the sum of its seed and of what its consumers send back, and "pullback",
/// which turns that adjoint into one contribution per argument.
class tape
{
public:
    std::size_t input(std::string name) { return add({std::move(name), {}, {}}); }

    std::size_t apply(std::string name, operation op, std::vector<std::size_t> arguments)
    {
        return add({std::move(name), std::move(op), std::move(arguments)});
    }

    std::size_t size() const { return variables_.size(); }

    /// @param constants Values fixed into the graph instead of input nodes, for
    /// an executor that runs without a session: first the inputs, then the seeds.
    program compile(
        const std::vector<std::size_t>& outputs, const std::vector<vec>& constants = {}) const
    {
        xgraph_builder builder;
        program        out;
        std::size_t    leaves = 0;
        const auto     leaf   = [&](const std::string& name)
        {
            if (constants.empty())
            {
                return builder.add_input(name);
            }
            return builder.add_node(name,
                [value = constants.at(leaves++)](const std::vector<std::any>&)
                { return std::any(value); });
        };

        for (const variable& v : variables_)
        {
            if (v.arguments_.empty())
            {
                out.values_.push_back(leaf(v.name_));
                continue;
            }
            out.values_.push_back(builder.add_node(v.name_,
                [value = v.op_.value_](const std::vector<std::any>& in)
                { return std::any(value(unpack(in, 0))); }));
            for (const std::size_t argument : v.arguments_)
            {
                builder.depends_on(out.values_.back(), out.values_[argument]);
            }
        }

        // What each variable's adjoint sums: a node, and which of its results.
        std::vector<std::vector<std::pair<node_id, std::size_t>>> contributions(size());
        for (const std::size_t output : outputs)
        {
            out.seeds_.push_back(leaf("seed " + variables_[output].name_));
            contributions[output].emplace_back(out.seeds_.back(), 0);
        }
        out.adjoints_.resize(size());
        // Consumers come after their arguments, so backwards they come first.
        for (std::size_t i = size(); i-- > 0;)
        {
            if (!contributions[i].empty())
            {
                out.adjoints_[i] = add_adjoint(builder, variables_[i].name_, contributions[i]);
                add_pullback(builder, i, out, contributions);
            }
        }

        std::shared_ptr<xgraph_dependency_graph> built;
        const xgraph_status                      status = builder.build(built);
        EXPECT_TRUE(status.ok()) << status.message();
        out.graph_ = std::move(built);
        return out;
    }

private:
    struct variable
    {
        std::string              name_;
        operation                op_;
        std::vector<std::size_t> arguments_;
    };

    std::size_t add(variable v)
    {
        variables_.push_back(std::move(v));
        return variables_.size() - 1;
    }

    static std::vector<vec> unpack(const std::vector<std::any>& in, std::size_t first)
    {
        std::vector<vec> out;
        out.reserve(in.size() - first);
        for (std::size_t i = first; i < in.size(); ++i)
        {
            out.push_back(std::any_cast<const vec&>(in[i]));
        }
        return out;
    }

    static node_id add_adjoint(xgraph_builder&              builder,
        const std::string&                                  name,
        const std::vector<std::pair<node_id, std::size_t>>& terms)
    {
        std::vector<std::size_t> positions;
        positions.reserve(terms.size());
        for (const auto& term : terms)
        {
            positions.push_back(term.second);
        }
        const node_id id = builder.add_node("adjoint " + name,
            [positions](const std::vector<std::any>& in)
            {
                vec sum;
                for (std::size_t i = 0; i < in.size(); ++i)
                {
                    // A seed is a vector, a pullback a vector per argument.
                    const vec* seed = std::any_cast<vec>(&in[i]);
                    const vec& term =
                        seed != nullptr
                            ? *seed
                            : std::any_cast<const std::vector<vec>&>(in[i]).at(positions[i]);
                    sum.resize(term.size(), 0.0);
                    for (std::size_t j = 0; j < term.size(); ++j)
                    {
                        sum[j] += term[j];
                    }
                }
                return std::any(sum);
            });
        for (const auto& term : terms)
        {
            builder.depends_on(id, term.first);
        }
        return id;
    }

    void add_pullback(xgraph_builder&                              builder,
        std::size_t                                                i,
        const program&                                             nodes,
        std::vector<std::vector<std::pair<node_id, std::size_t>>>& contributions) const
    {
        const variable& v = variables_[i];
        if (v.arguments_.empty())
        {
            return;
        }
        const node_id id = builder.add_node("pullback " + v.name_,
            [pullback = v.op_.pullback_, linear = v.op_.linear_](const std::vector<std::any>& in)
            {
                const vec& y_bar = std::any_cast<const vec&>(in[0]);
                return std::any(
                    linear ? pullback({}, {}, y_bar)
                           : pullback(unpack(in, 2), std::any_cast<const vec&>(in[1]), y_bar));
            });
        builder.depends_on(id, nodes.adjoints_[i].value_or(0));
        if (!v.op_.linear_)
        {
            builder.depends_on(id, nodes.values_[i]);
        }
        for (std::size_t p = 0; p < v.arguments_.size(); ++p)
        {
            if (!v.op_.linear_)
            {
                builder.depends_on(id, nodes.values_[v.arguments_[p]]);
            }
            contributions[v.arguments_[p]].emplace_back(id, p);
        }
    }

    std::vector<variable> variables_;
};

// ---- Operations

operation unary(
    double (*value)(double), const std::function<double(double x, double y)>& derivative)
{
    return {[value](const std::vector<vec>& x) { return vec{value(x[0][0])}; },
        [derivative](const std::vector<vec>& x, const vec& y, const vec& y_bar)
        { return std::vector<vec>{{y_bar[0] * derivative(x[0][0], y[0])}}; }};
}

operation sine()
{
    return unary(
        [](double x) { return std::sin(x); }, [](double x, double) { return std::cos(x); });
}

operation exponential()
{
    return unary([](double x) { return std::exp(x); }, [](double, double y) { return y; });
}

operation product()
{
    return {[](const std::vector<vec>& x) { return vec{x[0][0] * x[1][0]}; },
        [](const std::vector<vec>& x, const vec&, const vec& y_bar)
        { return std::vector<vec>{{y_bar[0] * x[1][0]}, {y_bar[0] * x[0][0]}}; }};
}

/// weights[0] * x0 + weights[1] * x1 + ... + shift
operation affine(const vec& weights, double shift = 0)
{
    return {[weights = vec(weights), shift](const std::vector<vec>& x)
        {
            double y = shift;
            for (std::size_t i = 0; i < x.size(); ++i)
            {
                y += weights[i] * x[i][0];
            }
            return vec{y};
        },
        [weights = vec(weights)](const std::vector<vec>&, const vec&, const vec& y_bar)
        {
            std::vector<vec> out;
            out.reserve(weights.size());
            for (const double weight : weights)
            {
                out.push_back({y_bar[0] * weight});
            }
            return out;
        },
        true};
}

// ---- Running a program

/// Names of the nodes that ran.
class run_log
{
public:
    xgraph_executor_options options(int threads)
    {
        xgraph_executor_options out;
        out.number_of_threads = threads;
        out.on_node_event     = [this](const xgraph_node_event& event)
        {
            if (event.state_ == xgraph_node_state::started)
            {
                const std::scoped_lock lock(mutex_);
                names_.insert(event.name_);
            }
        };
        return out;
    }

    std::multiset<std::string> take()
    {
        const std::scoped_lock lock(mutex_);
        return std::exchange(names_, {});
    }

private:
    std::mutex                 mutex_;
    std::multiset<std::string> names_;
};

xgraph_executor_options threads(int count)
{
    xgraph_executor_options out;
    out.number_of_threads = count;
    return out;
}

vec at(const xgraph_session& session, std::optional<node_id> id)
{
    const std::any* result = id ? session.result(*id) : nullptr;
    if (result == nullptr)
    {
        throw std::runtime_error("no result");
    }
    return std::any_cast<const vec&>(*result);
}

double value_of(xgraph_session& session, node_id id)
{
    const xgraph_execution_status status = session.evaluate({id});
    EXPECT_TRUE(status.ok()) << status.message();
    return at(session, id)[0];
}

/// A program of scalar inputs with one output, seeded with one.
struct scalar_function
{
    program        program_;
    std::size_t    output_;
    xgraph_session session_;

    scalar_function(const tape& record, std::size_t output, const vec& x, xgraph_executor& executor)
        : program_(record.compile({output})), output_(output), session_(program_.graph_, executor)
    {
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            EXPECT_TRUE(session_.set_input(program_.values_[i], vec{x[i]}));
        }
        EXPECT_TRUE(session_.set_input(program_.seeds_[0], vec{1.0}));
    }

    double value() { return value_of(session_, program_.values_[output_]); }

    vec gradient(std::size_t inputs)
    {
        const xgraph_execution_status status = session_.evaluate(program_.adjoint_targets());
        EXPECT_TRUE(status.ok()) << status.message();
        vec out;
        out.reserve(inputs);
        for (std::size_t i = 0; i < inputs; ++i)
        {
            out.push_back(program_.adjoints_[i] ? at(session_, program_.adjoints_[i])[0] : 0.0);
        }
        return out;
    }

    /// Central difference by input @p i, each side on a copy of the session.
    double difference(std::size_t i, double step) const
    {
        const node_id input   = program_.values_[i];
        const double  x       = at(session_, input)[0];
        const auto    shifted = [&](double by)
        {
            xgraph_session scenario = session_;
            EXPECT_TRUE(scenario.set_input(input, vec{x + by}));
            return value_of(scenario, program_.values_[output_]);
        };
        return (shifted(step) - shifted(-step)) / (2 * step);
    }
};

// ---- Random programs, with forward-mode dual numbers as the reference

struct dual
{
    double value_ = 0;
    double slope_ = 0;
};

enum class step_kind : std::uint8_t
{
    SINE,
    BELL,
    PRODUCT,
    MIX,
    count
};

struct step
{
    step_kind   kind_;
    std::size_t left_;
    std::size_t right_;
};

/// Every value stays within [-1, 1], whatever the length of the program.
operation operation_of(step_kind kind)
{
    switch (kind)
    {
    case step_kind::SINE:
        return sine();
    case step_kind::BELL:
        return unary([](double x) { return std::exp(-x * x); },
            [](double x, double y) { return -2 * x * y; });
    case step_kind::PRODUCT:
        return product();
    default:
        return affine({0.5, -0.4});
    }
}

dual apply(const step& s, const dual& a, const dual& b)
{
    switch (s.kind_)
    {
    case step_kind::SINE:
        return {std::sin(a.value_), std::cos(a.value_) * a.slope_};
    case step_kind::BELL:
    {
        const double y = std::exp(-a.value_ * a.value_);
        return {y, -2 * a.value_ * a.slope_ * y};
    }
    case step_kind::PRODUCT:
        return {a.value_ * b.value_, a.slope_ * b.value_ + a.value_ * b.slope_};
    default:
        return {0.5 * a.value_ - 0.4 * b.value_, 0.5 * a.slope_ - 0.4 * b.slope_};
    }
}

class random_program
{
public:
    explicit random_program(std::uint32_t seed) : random_(seed)
    {
        const std::size_t inputs = 1 + pick(5);
        for (std::size_t i = 0; i < inputs; ++i)
        {
            tape_.input("x" + std::to_string(i));
            x_.push_back(number());
        }
        const std::size_t steps = 3 + pick(40);
        for (std::size_t i = 0; i < steps; ++i)
        {
            const auto kind =
                static_cast<step_kind>(pick(static_cast<std::size_t>(step_kind::count)));
            const step added  = {kind, pick(tape_.size()), pick(tape_.size())};
            const bool binary = kind == step_kind::PRODUCT || kind == step_kind::MIX;
            tape_.apply("v" + std::to_string(tape_.size()),
                operation_of(kind),
                binary ? std::vector{added.left_, added.right_} : std::vector{added.left_});
            steps_.push_back(added);
        }
    }

    const tape& record() const { return tape_; }
    const vec&  x() const { return x_; }
    std::size_t output() const { return tape_.size() - 1; }

    std::size_t pick(std::size_t count) { return random_() % count; }
    double      number() { return std::uniform_real_distribution<double>(-1, 1)(random_); }

    /// One forward sweep per input.
    vec reference_gradient(const vec& x) const
    {
        vec out;
        for (std::size_t input = 0; input < x.size(); ++input)
        {
            std::vector<dual> values;
            values.reserve(x.size() + steps_.size());
            for (std::size_t i = 0; i < x.size(); ++i)
            {
                values.push_back({x[i], i == input ? 1.0 : 0.0});
            }
            for (const step& s : steps_)
            {
                values.push_back(apply(s, values[s.left_], values[s.right_]));
            }
            out.push_back(values.back().slope_);
        }
        return out;
    }

private:
    std::mt19937      random_;
    tape              tape_;
    vec               x_;
    std::vector<step> steps_;
};

void expect_near(const vec& actual, const vec& expected, double tolerance)
{
    ASSERT_EQ(actual.size(), expected.size());
    for (std::size_t i = 0; i < actual.size(); ++i)
    {
        EXPECT_NEAR(actual[i], expected[i], tolerance * (1 + std::abs(expected[i])))
            << "input " << i;
    }
}

/// z0 + 0.1 z1^3 = a and z1 + 0.1 z0^3 = b, solved by Newton's method for the
/// vector z. The derivative comes from the implicit function theorem at the
/// solution and never sees the iterations.
operation implicit_solve()
{
    return {[](const std::vector<vec>& x)
        {
            vec z = {0, 0};
            for (int i = 0; i < 50; ++i)
            {
                const double f0  = z[0] + 0.1 * z[1] * z[1] * z[1] - x[0][0];
                const double f1  = z[1] + 0.1 * z[0] * z[0] * z[0] - x[1][0];
                const double j01 = 0.3 * z[1] * z[1];
                const double j10 = 0.3 * z[0] * z[0];
                const double det = 1 - j01 * j10;
                z[0] -= (f0 - j01 * f1) / det;
                z[1] -= (f1 - j10 * f0) / det;
            }
            return z;
        },
        [](const std::vector<vec>&, const vec& z, const vec& z_bar)
        {
            const double j01 = 0.3 * z[1] * z[1];
            const double j10 = 0.3 * z[0] * z[0];
            const double det = 1 - j01 * j10;
            return std::vector<vec>{
                {(z_bar[0] - j10 * z_bar[1]) / det}, {(z_bar[1] - j01 * z_bar[0]) / det}};
        }};
}

operation dot()
{
    return {[](const std::vector<vec>& x) { return vec{x[0][0] * x[1][0] + x[0][1] * x[1][1]}; },
        [](const std::vector<vec>& x, const vec&, const vec& y_bar)
        {
            return std::vector<vec>{
                {y_bar[0] * x[1][0], y_bar[0] * x[1][1]}, {y_bar[0] * x[0][0], y_bar[0] * x[0][1]}};
        }};
}

}  // namespace

// f = (a b + sin a) exp(b), where both inputs reach the output twice.
TEST(XGraphAad, matches_a_closed_form)
{
    tape              record;
    const std::size_t a   = record.input("a");
    const std::size_t b   = record.input("b");
    const std::size_t sum = record.apply("sum",
        affine({1, 1}),
        {record.apply("ab", product(), {a, b}), record.apply("sin a", sine(), {a})});
    const std::size_t f =
        record.apply("f", product(), {sum, record.apply("exp b", exponential(), {b})});

    xgraph_executor executor(threads(4));
    const double    x = 0.7;
    const double    y = -0.3;
    scalar_function function(record, f, {x, y}, executor);
    EXPECT_NEAR(function.value(), (x * y + std::sin(x)) * std::exp(y), 1e-15);
    expect_near(function.gradient(2),
        {(y + std::cos(x)) * std::exp(y), (x + x * y + std::sin(x)) * std::exp(y)},
        1e-15);
}

// One dependency listed twice, x * x, sends back two contributions.
TEST(XGraphAad, a_repeated_argument_contributes_once_per_use)
{
    tape              record;
    const std::size_t x      = record.input("x");
    const std::size_t square = record.apply("x^2", product(), {x, x});
    const std::size_t fifth =
        record.apply("x^5", product(), {record.apply("x^4", product(), {square, square}), x});

    xgraph_executor executor(threads(2));
    scalar_function function(record, fifth, {1.5}, executor);
    EXPECT_DOUBLE_EQ(function.value(), std::pow(1.5, 5));
    EXPECT_DOUBLE_EQ(function.gradient(1)[0], 5 * std::pow(1.5, 4));
}

// The Rosenbrock function of 200 variables: the whole gradient takes one run of
// each node, however many inputs there are.
TEST(XGraphAad, one_backward_pass_gives_every_derivative)
{
    constexpr std::size_t    kCount = 200;
    tape                     record;
    vec                      x;
    std::vector<std::size_t> terms;
    for (std::size_t i = 0; i < kCount; ++i)
    {
        record.input("x" + std::to_string(i));
        x.push_back(1.2 - 0.01 * static_cast<double>(i));
    }
    vec expected(kCount, 0.0);
    for (std::size_t i = 0; i + 1 < kCount; ++i)
    {
        const std::string n      = std::to_string(i);
        const std::size_t square = record.apply("square " + n, product(), {i, i});
        const std::size_t gap    = record.apply("gap " + n, affine({1, -1}), {i + 1, square});
        const std::size_t rest   = record.apply("rest " + n, affine({-1}, 1), {i});
        terms.push_back(record.apply("gap^2 " + n, product(), {gap, gap}));
        terms.push_back(record.apply("rest^2 " + n, product(), {rest, rest}));

        const double g = x[i + 1] - x[i] * x[i];
        expected[i] += -400 * x[i] * g - 2 * (1 - x[i]);
        expected[i + 1] += 200 * g;
    }
    vec weights;
    for (std::size_t i = 0; i < terms.size(); ++i)
    {
        weights.push_back(i % 2 == 0 ? 100.0 : 1.0);
    }
    const std::size_t f = record.apply("f", affine(weights), terms);

    run_log         log;
    xgraph_executor executor(log.options(8));
    scalar_function function(record, f, x, executor);
    expect_near(function.gradient(kCount), expected, 1e-12);

    const auto ran = log.take();
    EXPECT_EQ(std::set<std::string>(ran.begin(), ran.end()).size(), ran.size());
    // Everything ran but the inputs, the seed, and the output's own value,
    // which no linear pullback reads.
    EXPECT_EQ(ran.size(), function.program_.graph_->node_count() - kCount - 2);
}

// Random programs with shared, repeated and unused variables. The gradient
// agrees with dual numbers, does not depend on the number of threads or on how
// the graph is run, and stays right when an input changes in place.
TEST(XGraphAad, agrees_with_forward_mode_on_random_programs)
{
    xgraph_executor sequential(threads(1));
    xgraph_executor parallel(threads(4));
    for (std::uint32_t seed = 0; seed < 200; ++seed)
    {
        SCOPED_TRACE("seed " + std::to_string(seed));
        random_program    random(seed);
        const std::size_t inputs = random.x().size();
        vec               x      = random.x();
        const vec         first  = random.reference_gradient(x);

        scalar_function one(random.record(), random.output(), x, sequential);
        scalar_function many(random.record(), random.output(), x, parallel);
        const vec       gradient = one.gradient(inputs);
        expect_near(gradient, first, 1e-12);
        EXPECT_EQ(many.gradient(inputs), gradient);

        // keep_only_targets releases each value after its last reader, which
        // here is usually a backward node.
        std::vector<vec> constants;
        for (const double value : x)
        {
            constants.push_back({value});
        }
        constants.push_back({1.0});
        const program           fixed = random.record().compile({random.output()}, constants);
        xgraph_session          lean(fixed.graph_, parallel);
        xgraph_evaluate_options release;
        release.keep_only_targets = true;
        ASSERT_TRUE(lean.evaluate(fixed.adjoint_targets(), release).ok());
        for (std::size_t i = 0; i < inputs; ++i)
        {
            if (const auto& adjoint = fixed.adjoints_[i]; adjoint)
            {
                EXPECT_EQ(std::any_cast<vec>(*lean.result(*adjoint)), vec{gradient[i]});
            }
        }

        for (int change = 0; change < 3; ++change)
        {
            const std::size_t input = random.pick(inputs);
            x[input]                = random.number();
            ASSERT_TRUE(many.session_.set_input(many.program_.values_[input], vec{x[input]}));
            expect_near(many.gradient(inputs), random.reference_gradient(x), 1e-12);
        }
    }
}

// Two outputs of two inputs, through a vector-valued node. Each seed selects a
// row of the Jacobian, and a new seed runs the backward nodes only.
TEST(XGraphAad, seeds_select_the_output_without_a_new_forward_pass)
{
    tape              record;
    const std::size_t a = record.input("a");
    const std::size_t b = record.input("b");
    const std::size_t z = record.apply("z", implicit_solve(), {a, b});
    const std::size_t u = record.apply("u", dot(), {z, z});
    const std::size_t v = record.apply("v", product(), {u, a});

    run_log         log;
    xgraph_executor executor(log.options(4));
    const program   compiled = record.compile({u, v});
    xgraph_session  session(compiled.graph_, executor);
    ASSERT_TRUE(session.set_input(compiled.values_[a], vec{0.8}));
    ASSERT_TRUE(session.set_input(compiled.values_[b], vec{-0.5}));
    const auto row = [&](double u_bar, double v_bar)
    {
        EXPECT_TRUE(session.set_input(compiled.seeds_[0], vec{u_bar}));
        EXPECT_TRUE(session.set_input(compiled.seeds_[1], vec{v_bar}));
        EXPECT_TRUE(session.evaluate(compiled.adjoint_targets()).ok());
        return vec{at(session, compiled.adjoints_[a])[0], at(session, compiled.adjoints_[b])[0]};
    };

    const vec du = row(1, 0);
    log.take();
    const vec                        dv = row(0, 1);
    const std::multiset<std::string> backward{"adjoint v",
        "pullback v",
        "adjoint u",
        "pullback u",
        "adjoint z",
        "pullback z",
        "adjoint a",
        "adjoint b"};
    EXPECT_EQ(log.take(), backward);

    const double value = value_of(session, compiled.values_[u]);
    expect_near(dv, {0.8 * du[0] + value, 0.8 * du[1]}, 1e-14);
    // The backward pass is linear in the seeds.
    expect_near(row(2, -3), {2 * du[0] - 3 * dv[0], 2 * du[1] - 3 * dv[1]}, 1e-14);
}

// A node that iterates to a solution is differentiated at the solution. Bumped
// values come from copies of the session, which must not disturb it.
TEST(XGraphAad, differentiates_through_a_solver)
{
    tape              record;
    const std::size_t a = record.input("a");
    const std::size_t b = record.input("b");
    const std::size_t z = record.apply("z", implicit_solve(), {a, b});
    const std::size_t w = record.apply("w",
        implicit_solve(),
        {record.apply("ab", product(), {a, b}), record.apply("sin b", sine(), {b})});
    const std::size_t f = record.apply("f", dot(), {z, w});

    xgraph_executor executor(threads(4));
    scalar_function function(record, f, {0.9, 0.6}, executor);
    const double    value    = function.value();
    const vec       gradient = function.gradient(2);
    for (std::size_t i = 0; i < 2; ++i)
    {
        EXPECT_NEAR(gradient[i], function.difference(i, 1e-5), 1e-9);
    }
    EXPECT_GT(std::abs(gradient[0]), 0.1);
    EXPECT_GT(std::abs(gradient[1]), 0.1);
    EXPECT_EQ(function.value(), value);
    EXPECT_EQ(function.gradient(2), gradient);
}

// f joins g(a) and h(b). After a change of a, a linear join leaves the backward
// branch of b alone, while a product must send b a new adjoint.
TEST(XGraphAad, a_change_reruns_only_the_adjoints_that_read_it)
{
    const auto ran_after_change = [](const operation& join, double expected_a, double expected_b)
    {
        tape              record;
        const std::size_t a = record.input("a");
        const std::size_t b = record.input("b");
        const std::size_t f = record.apply(
            "f", join, {record.apply("g", sine(), {a}), record.apply("h", sine(), {b})});

        run_log         log;
        xgraph_executor executor(log.options(4));
        scalar_function function(record, f, {0.1, 0.2}, executor);
        function.value();
        function.gradient(2);
        log.take();

        EXPECT_TRUE(function.session_.set_input(function.program_.values_[a], vec{0.5}));
        function.value();
        expect_near(function.gradient(2), {expected_a, expected_b}, 1e-15);
        return log.take();
    };

    const std::multiset<std::string> linear{"g", "f", "pullback g", "adjoint a"};
    EXPECT_EQ(ran_after_change(affine({2, -3}), 2 * std::cos(0.5), -3 * std::cos(0.2)), linear);

    const std::multiset<std::string> nonlinear{"g",
        "f",
        "pullback f",
        "adjoint g",
        "adjoint h",
        "pullback g",
        "pullback h",
        "adjoint a",
        "adjoint b"};
    EXPECT_EQ(
        ran_after_change(product(), std::cos(0.5) * std::sin(0.2), std::sin(0.5) * std::cos(0.2)),
        nonlinear);
}

// sqrt has a value at zero and no derivative there. The value and the other
// adjoints survive the failure, and a better input recovers the rest.
TEST(XGraphAad, a_failed_pullback_keeps_the_values_and_the_other_adjoints)
{
    operation         root = {[](const std::vector<vec>& x) { return vec{std::sqrt(x[0][0])}; },
                [](const std::vector<vec>&, const vec& y, const vec& y_bar)
                {
            if (y[0] == 0)
            {
                throw std::domain_error("sqrt has no derivative at zero");
            }
            return std::vector<vec>{{y_bar[0] / (2 * y[0])}};
        }};
    tape              record;
    const std::size_t a = record.input("a");
    const std::size_t b = record.input("b");
    const std::size_t f = record.apply("f", affine({1, 3}), {record.apply("sqrt a", root, {a}), b});

    xgraph_executor executor(threads(2));
    scalar_function function(record, f, {0, 2}, executor);
    EXPECT_DOUBLE_EQ(function.value(), 6);

    xgraph_session&               session  = function.session_;
    const program&                compiled = function.program_;
    const xgraph_execution_status status   = session.evaluate(compiled.adjoint_targets());
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(compiled.graph_->node_at(status.failed_node()).name_, "pullback sqrt a");
    EXPECT_NE(status.message().find("no derivative at zero"), std::string::npos);
    EXPECT_THROW(at(session, compiled.adjoints_[a]), std::runtime_error);
    EXPECT_EQ(at(session, compiled.adjoints_[b]), vec{3});
    EXPECT_EQ(at(session, compiled.values_[f]), vec{6});

    ASSERT_TRUE(session.set_input(compiled.values_[a], vec{4}));
    EXPECT_EQ(function.gradient(2), (vec{0.25, 3}));
}

// A variable that no output depends on has no backward node.
TEST(XGraphAad, unused_variables_have_no_adjoint)
{
    tape              record;
    const std::size_t a      = record.input("a");
    const std::size_t unused = record.input("unused");
    const std::size_t side   = record.apply("side", sine(), {unused});
    const std::size_t f      = record.apply("f", sine(), {a});

    const program compiled = record.compile({f});
    EXPECT_TRUE(compiled.adjoints_[a].has_value());
    EXPECT_FALSE(compiled.adjoints_[unused].has_value());
    EXPECT_FALSE(compiled.adjoints_[side].has_value());

    // Its input may stay without a value.
    xgraph_executor executor(threads(1));
    xgraph_session  session(compiled.graph_, executor);
    ASSERT_TRUE(session.set_input(compiled.values_[a], vec{0.0}));
    ASSERT_TRUE(session.set_input(compiled.seeds_[0], vec{1.0}));
    ASSERT_TRUE(session.evaluate(compiled.adjoint_targets()).ok());
    EXPECT_EQ(at(session, compiled.adjoints_[a]), vec{1});
}
