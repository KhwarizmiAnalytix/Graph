// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <cstddef>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

#include "xgraph_types.h"

namespace xgraph
{

namespace detail
{

template <class... Args> struct argument_list
{
};

/// The parameters of a function pointer, a lambda or a std::function.
template <class F> struct arguments_of : arguments_of<decltype(&F::operator())>
{
};
template <class R, class... Args> struct arguments_of<R (*)(Args...)>
{
    using type = argument_list<Args...>;
};
template <class R, class... Args> struct arguments_of<R (*)(Args...) noexcept>
{
    using type = argument_list<Args...>;
};
template <class C, class R, class... Args> struct arguments_of<R (C::*)(Args...)>
{
    using type = argument_list<Args...>;
};
template <class C, class R, class... Args> struct arguments_of<R (C::*)(Args...) const>
{
    using type = argument_list<Args...>;
};
template <class C, class R, class... Args> struct arguments_of<R (C::*)(Args...) noexcept>
{
    using type = argument_list<Args...>;
};
template <class C, class R, class... Args> struct arguments_of<R (C::*)(Args...) const noexcept>
{
    using type = argument_list<Args...>;
};

template <class F, class... Args, std::size_t... I>
node_work call_impl(F f, argument_list<Args...>, std::index_sequence<I...>)
{
    static_assert(
        ((!std::is_reference_v<Args> || (std::is_lvalue_reference_v<Args> &&
                                            std::is_const_v<std::remove_reference_t<Args>>)) &&
            ...),
        "xgraph::call: nodes share their inputs, so take each one by value or const reference");

    return [f = std::move(f)](const node_inputs& inputs) -> std::any
    {
        inputs.require_size(sizeof...(Args));
        using result = std::decay_t<std::invoke_result_t<const F&, const std::decay_t<Args>&...>>;
        static_assert(!std::is_void_v<result>, "xgraph::call: a node must return its result");
        if constexpr (std::is_copy_constructible_v<result>)
        {
            return std::any(std::invoke(f, inputs.template get<std::decay_t<Args>>(I)...));
        }
        else
        {
            // std::any copies what it holds, so hold a result that cannot be
            // copied once and share it.
            return std::any(std::shared_ptr<const result>(std::make_shared<result>(
                std::invoke(f, inputs.template get<std::decay_t<Args>>(I)...))));
        }
    };
}

template <class F, class... Args> node_work call_with(F f, argument_list<Args...> list)
{
    return call_impl(std::move(f), list, std::index_sequence_for<Args...>{});
}

}  // namespace detail

/**
 * @brief Turns an ordinary function into a node's work: input i becomes
 * argument i. The function needs no type of XGraph.
 *
 * Arguments are taken by value or const reference. A result that cannot be
 * copied is held as a std::shared_ptr<const T>; an argument of type `const T&`
 * receives it either way. The function must not be overloaded or generic, and
 * calling it through a const object must be valid.
 */
template <class F> node_work call(F f)
{
    using arguments = typename detail::arguments_of<std::decay_t<F>>::type;
    return detail::call_with(std::decay_t<F>(std::move(f)), arguments{});
}

}  // namespace xgraph
