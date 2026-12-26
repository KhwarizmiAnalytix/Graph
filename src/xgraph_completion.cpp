// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "xgraph_completion.h"

#include <utility>

namespace xgraph
{

device_completion::~device_completion() = default;

void device_completion::on_complete(std::function<void()> cb)
{
    if (!ready())
    {
        wait();
    }
    if (cb)
    {
        auto fn = std::move(cb);
        fn();
    }
}

}  // namespace xgraph
