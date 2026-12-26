# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

"""Check that an outside project needs nothing but an installed XGraph."""

import os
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

PROGRAM = """#include "xgraph_builder.h"
#include "xgraph_call.h"
#include "xgraph_discovery.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"

int main()
{
    xgraph::xgraph_builder builder;
    const auto side = builder.add_input("side");
    const auto area = builder.add_node("area",
        xgraph::call([](double x) { return x * x; }));
    builder.depends_on(area, side);
    std::shared_ptr<xgraph::xgraph_dependency_graph> g;
    if (!builder.build(g).ok())
    {
        return 1;
    }
    xgraph::xgraph_executor executor;
    xgraph::xgraph_session  session(g, executor);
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
    def run_command(self, *command: str, env: dict[str, str] | None = None) -> None:
        result = subprocess.run(
            command, capture_output=True, check=False, env=env, text=True, timeout=600
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def run_program(self, program: Path, tree: Path) -> None:
        """Run a built program. Windows finds its DLLs only through PATH."""
        libraries = {str(dll.parent) for dll in tree.rglob("*.dll")}
        path = os.pathsep.join([*sorted(libraries), os.environ.get("PATH", "")])
        self.run_command(str(program), env={**os.environ, "PATH": path})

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
                self.run_program(build / "outside", Path(directory))


if __name__ == "__main__":
    unittest.main()
