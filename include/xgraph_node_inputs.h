// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <type_traits>
#include <typeinfo>
#include <vector>

#include "common/xgraph_export.h"

namespace xgraph
{

class xgraph_dependency_graph;

/**
 * @brief What a node's work reads: a view of its dependencies' results, in the
 * order they were declared. Nothing is copied.
 *
 * The view, and every reference obtained from it, is valid only until the work
 * returns. Several nodes can read the same result at once, so it must not be
 * modified.
 */
class XGRAPH_VISIBILITY node_inputs
{
public:
    class const_iterator
    {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = std::any;
        using difference_type   = std::ptrdiff_t;
        using pointer           = const std::any*;
        using reference         = const std::any&;

        const_iterator() = default;
        const_iterator(const node_inputs* inputs, std::size_t i) : inputs_(inputs), i_(i) {}

        reference       operator*() const { return (*inputs_)[i_]; }
        pointer         operator->() const { return &(*inputs_)[i_]; }
        const_iterator& operator++()
        {
            ++i_;
            return *this;
        }
        const_iterator operator++(int)
        {
            const_iterator old = *this;
            ++i_;
            return old;
        }
        bool operator==(const const_iterator& other) const { return i_ == other.i_; }
        bool operator!=(const const_iterator& other) const { return i_ != other.i_; }

    private:
        const node_inputs* inputs_ = nullptr;
        std::size_t        i_      = 0;
    };

    /// A view of values the caller holds, for calling work directly.
    node_inputs(const std::vector<std::any>& values) : values_(&values), size_(values.size()) {}

    /// The inputs of one node during a run; used by xgraph_executor.
    node_inputs(const xgraph_dependency_graph& graph,
        std::size_t                            node,
        const std::uint32_t*                   dependencies,
        std::size_t                            size,
        const std::shared_ptr<std::any>*       results)
        : graph_(&graph), node_(node), dependencies_(dependencies), results_(results), size_(size)
    {
    }

    std::size_t size() const { return size_; }
    bool        empty() const { return size_ == 0; }

    const std::any& operator[](std::size_t i) const
    {
        return values_ != nullptr ? (*values_)[i] : *results_[dependencies_[i]];
    }

    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size_}; }

    /**
     * @brief Input `i` as a `T`, held directly or as a
     * `std::shared_ptr<const T>`.
     *
     * Throws std::invalid_argument, naming the node and the input, if there is
     * no such input or it has another type.
     */
    template <class T> const T& get(std::size_t i) const
    {
        static_assert(std::is_same_v<T, std::remove_cv_t<std::remove_reference_t<T>>>,
            "node_inputs::get<T>: T must be a plain object type");
        if (i < size_)
        {
            const std::any& value = (*this)[i];
            if (const T* direct = std::any_cast<T>(&value))
            {
                return *direct;
            }
            const auto* shared = std::any_cast<std::shared_ptr<const T>>(&value);
            if (shared != nullptr && *shared)
            {
                return **shared;
            }
        }
        throw_input_error(i, typeid(T));
    }

    /// Copies every input, for work that takes a vector.
    operator std::vector<std::any>() const { return std::vector<std::any>(begin(), end()); }

    /// Throws std::invalid_argument unless there are exactly `expected` inputs.
    void require_size(std::size_t expected) const
    {
        if (size_ != expected)
        {
            throw_size_error(expected);
        }
    }

private:
    [[noreturn]] XGRAPH_API void throw_input_error(
        std::size_t i, const std::type_info& wanted) const;
    [[noreturn]] XGRAPH_API void throw_size_error(std::size_t expected) const;

    // A view of a vector, or of the results of one node's dependencies.
    const std::vector<std::any>*     values_       = nullptr;
    const xgraph_dependency_graph*   graph_        = nullptr;
    std::size_t                      node_         = 0;
    const std::uint32_t*             dependencies_ = nullptr;
    const std::shared_ptr<std::any>* results_      = nullptr;
    std::size_t                      size_         = 0;
};

}  // namespace xgraph
