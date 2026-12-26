# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

"""Check that an outside project needs nothing but an installed XGraph."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

PROJECT = """cmake_minimum_required(VERSION 3.22)
project(Outside LANGUAGES CXX)
find_package(XGraph CONFIG REQUIRED)
add_executable(outside main.cpp)
target_link_libraries(outside PRIVATE XGraph::XGraph)
"""

PROGRAM = """#include "graph_builder.h"
#include "graph_executor.h"
#include "graph_session.h"

int main()
{
    xgraph::graph_builder builder;
    const auto side = builder.add_input("side");
    const auto area = builder.add_node("area",
        [](const auto& in)
        {
            const auto x = std::any_cast<double>(in[0]);
            return std::any(x * x);
        });
    builder.depends_on(area, side);
    std::shared_ptr<xgraph::dependency_graph> g;
    if (!builder.build(g).ok())
    {
        return 1;
    }
    xgraph::graph_executor executor;
    xgraph::graph_session  session(g, executor);
    session.set_input(side, 3.0);
    if (!session.evaluate({area}).ok())
    {
        return 2;
    }
    return std::any_cast<double>(*session.result(area)) == 9.0 ? 0 : 3;
}
"""


@unittest.skipUnless(
    shutil.which("cmake") and shutil.which("ninja"), "CMake and Ninja are required"
)
@unittest.skipUnless(
    (ROOT / "ThirdParty/Parallel/CMakeLists.txt").exists(), "Submodules are required"
)
class InstalledPackageTests(unittest.TestCase):
    def run_command(self, *command: str) -> None:
        result = subprocess.run(
            command, capture_output=True, check=False, text=True, timeout=600
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_outside_project_builds_and_runs(self) -> None:
        for shared in ("ON", "OFF"):
            with (
                self.subTest(shared=shared),
                tempfile.TemporaryDirectory() as directory,
            ):
                prefix = Path(directory) / "prefix"
                graph = Path(directory) / "graph"
                self.run_command(
                    "cmake",
                    "-S",
                    str(ROOT),
                    "-B",
                    str(graph),
                    "-G",
                    "Ninja",
                    f"-DCMAKE_INSTALL_PREFIX={prefix}",
                    f"-DBUILD_SHARED_LIBS={shared}",
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DXGRAPH_ENABLE_TESTING=OFF",
                )
                self.run_command("cmake", "--build", str(graph))
                self.run_command("cmake", "--install", str(graph))

                outside = Path(directory) / "outside"
                build = Path(directory) / "build"
                outside.mkdir()
                (outside / "CMakeLists.txt").write_text(PROJECT)
                (outside / "main.cpp").write_text(PROGRAM)
                self.run_command(
                    "cmake",
                    "-S",
                    str(outside),
                    "-B",
                    str(build),
                    "-G",
                    "Ninja",
                    f"-DCMAKE_PREFIX_PATH={prefix}",
                    "-DCMAKE_BUILD_TYPE=Release",
                )
                self.run_command("cmake", "--build", str(build))
                self.run_command(str(build / "outside"))


if __name__ == "__main__":
    unittest.main()
