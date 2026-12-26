// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "dependency_graph.h"
#include "graph_builder.h"
#include "graph_types.h"

namespace xgraph
{

/**
 * @brief Builds a graph by recursively resolving keys on demand, instead of
 * requiring every node and edge to be known before construction starts.
 *
 * graph_builder (graph_builder.h) requires the caller to already know the
 * full node/edge set before build(). Some domains don't have that upfront:
 * which other objects a computation needs can only be discovered by
 * partially inspecting it, and a dependency's own dependencies are only
 * discoverable once *it* has been inspected too -- e.g. resolving what a
 * market-data object (a calibrated curve, say) needs is itself a recursive,
 * data-dependent walk, not a fixed schema.
 *
 * This mirrors how PyTorch's autograd graph is assembled: a Node's edges to
 * its next_functions_ are recorded as a side effect of calling other ops
 * during the forward pass -- not declared upfront -- and the resulting
 * graph is only handed to the engine once that pass is complete. resolve()
 * plays that role: calling ctx.resolve() on a dependency from inside
 * resolve_fn *is* the act of recording the edge, in call order, with no
 * separate depends_on() call needed from the caller. graph_executor then
 * plays the engine's part unchanged, once build() freezes the traced graph.
 *
 * Not thread-safe -- intended for a single-threaded resolution ("trace")
 * pass that precedes the (potentially parallel) graph_executor::run() pass.
 */
template <typename Key> class keyed_graph_builder
{
public:
    /**
     * @brief Produces `key`'s node name and work.
     *
     * Called at most once per distinct key -- resolve() memoizes, so a key
     * requested again (by this or another resolve_fn) returns the cached
     * node_id without invoking resolve_fn again. Before returning success,
     * an implementation must have called `ctx.resolve()` -- `ctx` is the
     * same keyed_graph_builder -- for every key `out_work` depends on, in
     * the order `out_work`'s input vector should receive their results.
     * Leaving `out_work` empty, without any dependency, declares an input
     * whose value graph_session::set_input() supplies.
     * Returning a non-ok graph_status leaves `out_name`/`out_work` unused
     * and aborts this key's resolution, propagating to whichever resolve()
     * call (if any) is waiting on it.
     */
    using resolver_fn = std::function<graph_status(
        const Key& key, keyed_graph_builder& ctx, std::string& out_name, node_work& out_work)>;

    /// Names a key in error messages.
    using key_name_fn = std::function<std::string(const Key& key)>;

    /// Default for with_max_depth(). Each level is a recursion that needs up
    /// to 0.8 KB of stack in an optimized build, 2 KB in a debug build and
    /// 4.3 KB with AddressSanitizer (measured with Clang on ARM64). This limit
    /// fits the 512 KB that a secondary thread gets on macOS.
    static constexpr std::size_t kDefaultMaxDepth = 100;

    /**
     * @brief Sets how many keys may be in resolution at once, that is, the
     * longest dependency chain resolve() follows before it reports
     * graph_build_status_code::depth_limit_exceeded.
     *
     * The limit turns unbounded discovery (a resolver that keeps inventing
     * keys) into an error instead of a stack overflow. Raise it only together
     * with the stack size of the resolving thread.
     */
    keyed_graph_builder& with_max_depth(std::size_t max_depth)
    {
        max_depth_ = max_depth;
        return *this;
    }

    /// Sets how error messages name a key. Strings and numbers need no
    /// function; other key types are reported without a name until one is set.
    keyed_graph_builder& with_key_names(key_name_fn key_name)
    {
        key_name_ = std::move(key_name);
        return *this;
    }

    /**
     * @brief Resolves `key` to a node_id, invoking `resolve_fn` at most once
     * per distinct key.
     *
     * Detects a resolution cycle -- resolve_fn for `key`, directly or
     * transitively, calling resolve() on `key` again before returning --
     * and reports it as graph_build_status_code::cycle_detected, with the
     * keys on the cycle, instead of recursing without bound.
     *
     * A failed key is remembered until the outermost resolve() returns: a
     * second consumer gets the same status without invoking resolve_fn again.
     * A resolver may therefore try all its dependencies before it fails, for
     * example to report every missing input at once. A later outermost call
     * starts afresh, so a key can be retried once its input is available.
     *
     * An exception thrown by resolve_fn propagates to the caller. `key` stays
     * unresolved and can be resolved again.
     */
    graph_status resolve(const Key& key, const resolver_fn& resolve_fn, node_id& out)
    {
        if (const auto it = resolved_.find(key); it != resolved_.end())
        {
            record_in_caller_frame(it->second);
            out = it->second;
            return graph_status::success();
        }

        if (const auto it = in_progress_.find(key); it != in_progress_.end() && it->second)
        {
            mark_path_dependent();
            return graph_status::failure(graph_build_status_code::cycle_detected,
                "keyed_graph_builder::resolve(): resolution cycle detected" + cycle_path(key));
        }

        if (const auto it = failed_.find(key); it != failed_.end())
        {
            return it->second;
        }
        if (const auto it = path_failures_.find(key);
            it != path_failures_.end() && frame_stack_.size() >= it->second.depth_)
        {
            mark_path_dependent();
            return it->second.status_;
        }

        if (frame_stack_.size() >= max_depth_)
        {
            mark_path_dependent();
            return graph_status::failure(graph_build_status_code::depth_limit_exceeded,
                "keyed_graph_builder::resolve(): more than " + std::to_string(max_depth_) +
                    " nested dependencies" + quoted(key));
        }

        std::string          name;
        node_work            work;
        std::vector<node_id> dependencies;
        graph_status         status = trace(key, resolve_fn, name, work, dependencies);
        if (!status.ok())
        {
            return status;
        }

        const node_id id = builder_.add_node(std::move(name), std::move(work));
        for (const node_id dependency : dependencies)
        {
            builder_.depends_on(id, dependency);
        }
        resolved_.emplace(key, id);
        path_failures_.clear();  // a key that failed on `key` may resolve now
        record_in_caller_frame(id);

        out = id;
        return graph_status::success();
    }

    /**
     * @brief Validates and freezes the graph accumulated across resolve()
     * calls -- forwards to graph_builder::build().
     *
     * graph_builder::build()'s own Kahn's-algorithm checks
     * (cycle_detected / unknown_node_reference) are structurally
     * unreachable here: resolve() only ever calls depends_on() with ids it
     * obtained from a prior, already-succeeded resolve() call, and its own
     * in_progress_ check rejects a resolution cycle before any edge for it
     * is recorded.
     */
    graph_status build(std::shared_ptr<dependency_graph>& out) const { return builder_.build(out); }

    /**
     * @brief Stamps the node `key` resolved to with a version for
     * incremental re-run.
     *
     * Callers version their input keys (e.g. a market quote's "as-of"
     * counter); graph_executor::run_incremental() then recomputes exactly
     * the nodes whose key version moved since a baseline, plus everything
     * downstream of them, and serves the rest from cache. Derived keys
     * (curves, prices) are typically left unstamped -- they recompute
     * whenever an input they depend on is dirty, which is the correct
     * default. Returns false if `key` has not been resolved yet. Must be
     * called before build() -- build() copies the stamps into the frozen
     * graph, so stamping afterwards is a no-op on the built graph.
     */
    bool with_key_version(const Key& key, std::uint64_t version)
    {
        const auto it = resolved_.find(key);
        if (it == resolved_.end())
        {
            return false;
        }
        return builder_.with_node_version(it->second, version);
    }

    /// Current version stamp of the node `key` resolved to, or 0 if the key
    /// is unresolved or was never stamped. Lets a caller snapshot the stamps
    /// it set (its baseline for the next run_incremental) without tracking
    /// them separately.
    std::uint64_t key_version(const Key& key) const
    {
        const auto it = resolved_.find(key);
        return it == resolved_.end() ? 0 : builder_.node_version(it->second);
    }

    /**
     * @brief The read-only query discover_fn uses to tell "still needed"
     * apart from "already have it".
     *
     * Called while a key is being resolved (from a discover_fn or a
     * resolver_fn), it is true once that key has recorded `key` as its own
     * dependency. A node some other consumer resolved earlier is not enough:
     * reporting it as resolved would make this consumer skip its edge, and
     * its work would miss an input. Requesting it again is cheap, because
     * resolve() memoizes.
     *
     * Called outside any resolution, it is true once `key` has a node.
     */
    bool is_resolved(const Key& key) const
    {
        const auto it = resolved_.find(key);
        if (it == resolved_.end())
        {
            return false;
        }
        return frame_stack_.empty() || frame_stack_.back().recorded_.count(it->second) != 0;
    }

    /// The node `key` resolved to, if it has. Unlike is_resolved(), this
    /// always answers for the whole builder.
    std::optional<node_id> find(const Key& key) const
    {
        const auto it = resolved_.find(key);
        return it == resolved_.end() ? std::nullopt : std::optional<node_id>(it->second);
    }

    /**
     * @brief Computes which dependency keys `key` still needs, given the
     * dependencies it has so far (queryable via ctx.is_resolved()).
     *
     * Invoked once per discovery pass by resolve_with_discovery() -- not
     * just once -- because a later pass can legitimately need more than an
     * earlier one did: which keys a computation depends on may only become
     * apparent once some of its other dependencies are already known (e.g.
     * a calibration config discovered on pass 0 determines, once resolved,
     * which further inputs pass 1 needs). A pass returning only keys that
     * are already dependencies of `key` (including none at all) is the fixed
     * point that ends discovery and moves on to build_fn. A key another
     * consumer resolved is still returned and gets its edge; it is not
     * built again.
     */
    using discover_fn =
        std::function<std::vector<Key>(const Key& key, const keyed_graph_builder& ctx)>;

    /**
     * @brief Produces `key`'s own node name and work, once discovery has
     * reached a fixed point.
     *
     * Unlike resolver_fn, build_fn never touches the keyed_graph_builder --
     * discovering dependencies is entirely discover_fn's job, so build_fn is
     * free to be a pure function of `key` alone (e.g. an ordinary,
     * independently testable "construct this object" routine).
     */
    using build_fn =
        std::function<graph_status(const Key& key, std::string& out_name, node_work& out_work)>;

    /**
     * @brief Looks up the (discover_fn, build_fn) pair for a key encountered
     * during resolve_with_discovery() -- the originally requested key and
     * every dependency key discovery reveals, at any recursion depth.
     *
     * Plays the role of a type-name-keyed builder registry (mirroring
     * XSIGMA_REGISTER_GENERIC_BUILDER's GenericBuilder()->run(name, ...) in
     * the pretorian-style pattern this generalizes): callers typically
     * implement it as a lookup into a small table keyed by what kind of
     * object `key` names, so each object kind's discover/build pair is
     * registered once and reused for however many distinct keys of that
     * kind resolution encounters.
     */
    using resolver_provider = std::function<std::pair<discover_fn, build_fn>(const Key& key)>;

    /**
     * @brief Resolves `key` by disentangling discovery from building: runs
     * `provider(key)`'s discover_fn to a fixed point -- resolving
     * (transitively, via this same resolve_with_discovery) whichever of its
     * returned keys aren't yet dependencies of `key`, and repeating until a
     * pass reveals nothing new -- then invokes its build_fn to produce the
     * node itself.
     *
     * This is exactly the do-while-discover-then-build shape resolve_fn
     * would otherwise have to hand-roll around ctx.resolve() calls (see
     * resolve()'s doc comment); resolve_with_discovery factors that shape
     * into shared machinery -- implemented as a single resolve() call with a
     * resolver_fn synthesized from discover_fn/build_fn -- so per-key logic
     * reduces to two independently pluggable, independently testable
     * questions: "what do I still need" and "what do I compute".
     */
    graph_status resolve_with_discovery(
        const Key& key, const resolver_provider& provider, node_id& out)
    {
        const std::pair<discover_fn, build_fn> fns = provider(key);

        // Named locals (not structured bindings) so the lambda can capture
        // them under C++17 -- capturing a structured binding is a C++20
        // extension.
        const resolver_fn synthesized = [&discover = fns.first, &build = fns.second, &provider](
                                            const Key&           k,
                                            keyed_graph_builder& ctx,
                                            std::string&         out_name,
                                            node_work&           out_work) -> graph_status
        {
            std::vector<Key> newly_needed;
            do
            {
                newly_needed.clear();
                for (const Key& candidate : discover(k, ctx))
                {
                    if (!ctx.is_resolved(candidate))
                    {
                        newly_needed.push_back(candidate);
                    }
                }
                for (const Key& dependency : newly_needed)
                {
                    node_id      dependency_id;
                    graph_status status =
                        ctx.resolve_with_discovery(dependency, provider, dependency_id);
                    if (!status.ok())
                    {
                        return status;
                    }
                }
            } while (!newly_needed.empty());

            return build(k, out_name, out_work);
        };
        return resolve(key, synthesized, out);
    }

private:
    /// One in-flight resolve() and the dependencies it has recorded so far.
    struct frame
    {
        const Key*                  key_;
        std::vector<node_id>        dependencies_;            // in call order, repeats kept
        std::unordered_set<node_id> recorded_;                // the same ids, for is_resolved()
        bool                        path_dependent_ = false;  // see path_failure
    };

    /// A failure caused by the path that led to the key -- a cycle through a
    /// key still in progress, or the depth limit. The same key can resolve
    /// from another path, so this one holds only at the same depth or deeper,
    /// and only until another key resolves.
    struct path_failure
    {
        graph_status status_;
        std::size_t  depth_;
    };

    /// Runs resolve_fn in a frame of its own. The frame and the in-progress
    /// mark are removed even when resolve_fn throws, so that a retry does not
    /// report a cycle. A returned failure is remembered for the other
    /// consumers of `key` in the same outermost resolve().
    graph_status trace(const Key& key,
        const resolver_fn&        resolve_fn,
        std::string&              out_name,
        node_work&                out_work,
        std::vector<node_id>&     out_dependencies)
    {
        struct unwind
        {
            keyed_graph_builder& self_;
            bool*                in_progress_ = nullptr;

            explicit unwind(keyed_graph_builder& self) : self_(self) {}
            unwind(const unwind&)            = delete;
            unwind& operator=(const unwind&) = delete;
            // Must not hash the key, because a hash may throw.
            ~unwind()
            {
                if (in_progress_ != nullptr)
                {
                    *in_progress_ = false;
                }
                self_.frame_stack_.pop_back();
                if (self_.frame_stack_.empty())
                {
                    self_.in_progress_.clear();
                    self_.failed_.clear();
                    self_.path_failures_.clear();
                }
            }
        };

        frame_stack_.push_back(frame{&key, {}, {}});
        unwind guard(*this);
        bool&  in_progress = in_progress_[key];
        in_progress        = true;
        guard.in_progress_ = &in_progress;

        graph_status status = resolve_fn(key, *this, out_name, out_work);
        out_dependencies    = std::move(frame_stack_.back().dependencies_);
        if (!status.ok())
        {
            remember_failure(key, status);
        }
        return status;
    }

    /// Called for the key that was just traced, with its frame still on top.
    void remember_failure(const Key& key, const graph_status& status)
    {
        const std::size_t depth = frame_stack_.size() - 1;
        if (!frame_stack_.back().path_dependent_)
        {
            failed_.emplace(key, status);
            return;
        }
        path_failures_.insert_or_assign(key, path_failure{status, depth});
        if (depth > 0)
        {
            frame_stack_[depth - 1].path_dependent_ = true;
        }
    }

    void mark_path_dependent()
    {
        if (!frame_stack_.empty())
        {
            frame_stack_.back().path_dependent_ = true;
        }
    }

    /// Name of `key` for a message, or an empty string if there is none.
    std::string name_of(const Key& key) const
    {
        if (key_name_)
        {
            return key_name_(key);
        }
        if constexpr (std::is_convertible_v<const Key&, std::string_view>)
        {
            return std::string(std::string_view(key));
        }
        else if constexpr (std::is_arithmetic_v<Key>)
        {
            return std::to_string(key);
        }
        else
        {
            return {};
        }
    }

    std::string quoted(const Key& key) const
    {
        const std::string name = name_of(key);
        return name.empty() ? name : " at \"" + name + "\"";
    }

    /// ": A -> B -> A" for a key that is already in progress.
    std::string cycle_path(const Key& key) const
    {
        const std::string name = name_of(key);
        if (name.empty())
        {
            return {};
        }
        std::string path;
        for (auto it = frame_stack_.rbegin(); it != frame_stack_.rend(); ++it)
        {
            path.insert(0, name_of(*it->key_) + " -> ");
            if (*it->key_ == key)
            {
                break;
            }
        }
        return ": " + path + name;
    }

    void record_in_caller_frame(node_id id)
    {
        if (!frame_stack_.empty())
        {
            frame_stack_.back().dependencies_.push_back(id);
            frame_stack_.back().recorded_.insert(id);
        }
    }

    graph_builder                    builder_;
    std::unordered_map<Key, node_id> resolved_;
    /// The keys of the current outermost resolve(); true while one is being
    /// resolved. unwind keeps a pointer to the flag, which stays valid when
    /// the map grows.
    std::unordered_map<Key, bool> in_progress_;
    std::vector<frame>            frame_stack_;

    // Failures of the current outermost resolve(); empty outside one.
    std::unordered_map<Key, graph_status> failed_;
    std::unordered_map<Key, path_failure> path_failures_;

    std::size_t max_depth_ = kDefaultMaxDepth;
    key_name_fn key_name_;
};

}  // namespace xgraph
