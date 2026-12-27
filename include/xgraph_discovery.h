// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xgraph_builder.h"
#include "xgraph_completion.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_types.h"

namespace xgraph
{

/// What a rule says a key needs. Without work, async work and needs, the key
/// is an input (see xgraph_builder::add_input). Set either work_ or
/// async_work_, not both.
template <class Key> struct recipe
{
    std::string      name_;
    std::vector<Key> needs_;  ///< the inputs of the work, in this order
    node_work        work_;
    async_node_work  async_work_;
};

/// A key no rule covers, and one way from a target to it.
template <class Key> struct missing_key
{
    Key              key_;
    std::vector<Key> path_;  ///< from a target to key_, both included
};

/// Result of discover().
template <class Key, class Hash = std::hash<Key>, class Equal = std::equal_to<Key>>
struct discovered
{
    /// Null if a key is missing, the keys form a cycle or a recipe is invalid.
    std::shared_ptr<const xgraph_dependency_graph> graph_;

    /// The node of each key that has a rule.
    std::unordered_map<Key, node_id, Hash, Equal> nodes_;

    /// Every key without a rule.
    std::vector<missing_key<Key>> missing_;

    /// The keys on one cycle, each needing the next and the last the first.
    std::vector<Key> cycle_;

    /// Why graph_ is null, if neither a missing key nor a cycle explains it.
    xgraph_status status_ = xgraph_status::success();

    bool ok() const { return graph_ != nullptr; }

    std::optional<node_id> find(const Key& key) const
    {
        const auto it = nodes_.find(key);
        return it == nodes_.end() ? std::nullopt : std::optional<node_id>(it->second);
    }
};

/**
 * @brief Builds the graph that computes `targets`.
 *
 * `rule(key)` returns `std::optional<recipe<Key>>`, empty if the key has no
 * rule, and is called once per key. It must not call back into discovery: a
 * rule that needs to know whether another key has a rule asks its own data.
 * The walk uses no recursion, so the depth of the graph is bounded only by
 * memory. Exceptions thrown by the rule, Hash or Equal reach the caller.
 */
template <class Key, class Hash = std::hash<Key>, class Equal = std::equal_to<Key>, class Rule>
discovered<Key, Hash, Equal> discover(const std::vector<Key>& targets, const Rule& rule)
{
    constexpr std::size_t none = static_cast<std::size_t>(-1);

    struct entry
    {
        Key                        key_;
        std::size_t                parent_;  // the entry that first needed it
        std::optional<recipe<Key>> recipe_;
        std::vector<std::size_t>   needs_;
    };

    std::vector<entry>                                entries;
    std::unordered_map<Key, std::size_t, Hash, Equal> index;

    const auto require = [&](const Key& key, const std::size_t parent)
    {
        const auto [it, added] = index.emplace(key, entries.size());
        if (added)
        {
            entries.push_back({key, parent, std::nullopt, {}});
        }
        return it->second;
    };
    for (const Key& target : targets)
    {
        require(target, none);
    }

    // entries grows while it is walked, breadth first, so every path reported
    // below is a shortest one.
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        std::optional<recipe<Key>> found = rule(std::as_const(entries[i].key_));
        if (found)
        {
            std::vector<std::size_t> needs;
            needs.reserve(found->needs_.size());
            for (const Key& need : found->needs_)
            {
                needs.push_back(require(need, i));
            }
            entries[i].needs_  = std::move(needs);
            entries[i].recipe_ = std::move(found);
        }
    }

    discovered<Key, Hash, Equal> result;

    xgraph_builder       builder;
    std::vector<node_id> ids(entries.size(), 0);
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        entry& e = entries[i];
        if (!e.recipe_)
        {
            missing_key<Key> missing{e.key_, {}};
            for (std::size_t at = i; at != none; at = entries[at].parent_)
            {
                missing.path_.push_back(entries[at].key_);
            }
            std::reverse(missing.path_.begin(), missing.path_.end());
            result.missing_.push_back(std::move(missing));
            continue;
        }
        if (e.recipe_->work_ && e.recipe_->async_work_)
        {
            result.status_ = xgraph_status::failure(xgraph_build_status_code::missing_work,
                "recipe \"" + e.recipe_->name_ + "\" has both work and async work");
            return result;
        }
        if (e.recipe_->async_work_)
        {
            ids[i] = builder.add_async_node(
                std::move(e.recipe_->name_), std::move(e.recipe_->async_work_));
        }
        else
        {
            ids[i] = builder.add_node(std::move(e.recipe_->name_), std::move(e.recipe_->work_));
        }
        result.nodes_.emplace(e.key_, ids[i]);
    }

    // Depth-first search for a cycle, with an explicit stack of (entry, next
    // need to visit).
    std::vector<char>                                state(entries.size(), 0);  // 1 open, 2 done
    std::vector<std::pair<std::size_t, std::size_t>> stack;
    for (std::size_t root = 0; root < entries.size() && result.cycle_.empty(); ++root)
    {
        if (state[root] != 0)
        {
            continue;
        }
        state[root] = 1;
        stack.assign(1, {root, 0});
        while (!stack.empty() && result.cycle_.empty())
        {
            const std::size_t at   = stack.back().first;
            const std::size_t next = stack.back().second++;
            if (next == entries[at].needs_.size())
            {
                state[at] = 2;
                stack.pop_back();
                continue;
            }
            const std::size_t need = entries[at].needs_[next];
            if (state[need] == 0)
            {
                state[need] = 1;
                stack.push_back({need, 0});
            }
            else if (state[need] == 1)
            {
                auto from = std::find_if(stack.begin(),
                    stack.end(),
                    [need](const auto& frame) { return frame.first == need; });
                for (; from != stack.end(); ++from)
                {
                    result.cycle_.push_back(entries[from->first].key_);
                }
            }
        }
    }

    if (!result.missing_.empty() || !result.cycle_.empty())
    {
        return result;
    }

    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        for (const std::size_t need : entries[i].needs_)
        {
            builder.depends_on(ids[i], ids[need]);
        }
    }
    std::shared_ptr<xgraph_dependency_graph> graph;
    result.status_ = builder.build(graph);
    result.graph_  = std::move(graph);
    return result;
}

}  // namespace xgraph
