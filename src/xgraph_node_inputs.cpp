// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "xgraph_node_inputs.h"

#include <cstdlib>
#include <stdexcept>
#include <string>

#if defined(__GNUG__)
#include <cxxabi.h>
#endif

#include "xgraph_dependency_graph.h"

namespace xgraph
{

namespace
{

/// The name of a type as a person writes it, where the compiler can say.
std::string type_name(const std::type_info& type)
{
    if (type == typeid(void))
    {
        return "no value";
    }
#if defined(__GNUG__)
    int                                          status = 0;
    const std::unique_ptr<char, void (*)(void*)> name(
        abi::__cxa_demangle(type.name(), nullptr, nullptr, &status), std::free);
    if (status == 0 && name)
    {
        return name.get();
    }
#endif
    return type.name();
}

}  // namespace

void node_inputs::throw_input_error(std::size_t i, const std::type_info& wanted) const
{
    std::string message =
        graph_ != nullptr ? "node \"" + graph_->node_at(node_).name_ + "\"" : std::string("work");
    if (i >= size_)
    {
        message += " reads input " + std::to_string(i) + ", but it has " + std::to_string(size_) +
                   " inputs";
    }
    else
    {
        message += " reads input " + std::to_string(i);
        if (graph_ != nullptr)
        {
            message += " (\"" + graph_->node_at(dependencies_[i]).name_ + "\")";
        }
        message += " as " + type_name(wanted) + ", but it holds " + type_name((*this)[i].type());
    }
    throw std::invalid_argument(message);
}

void node_inputs::throw_size_error(std::size_t expected) const
{
    const std::string name =
        graph_ != nullptr ? "node \"" + graph_->node_at(node_).name_ + "\"" : std::string("work");
    throw std::invalid_argument(
        name + " takes " + std::to_string(expected) + " inputs, but has " + std::to_string(size_));
}

}  // namespace xgraph
