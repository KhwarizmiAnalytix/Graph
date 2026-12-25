# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

"""Check that a host project can add Graph with add_subdirectory()."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(
    shutil.which("cmake") and shutil.which("ninja"), "CMake and Ninja are required"
)
@unittest.skipUnless(
    (ROOT / "ThirdParty/Parallel/CMakeLists.txt").exists(), "Submodules are required"
)
class EmbeddedBuildTests(unittest.TestCase):
    def run_command(self, *command: str) -> None:
        result = subprocess.run(
            command, capture_output=True, check=False, text=True, timeout=600
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_host_project_builds_and_runs_against_graph(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            host = Path(directory) / "host"
            build = Path(directory) / "build"
            host.mkdir()
            (host / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\n"
                "project(Host LANGUAGES CXX C)\n"
                "set(GRAPH_ENABLE_TESTING OFF)\n"
                # An LTO archive only links when ar matches the compiler, which
                # is a property of the machine and not of Graph's CMake.
                'set(PARALLEL_LTO_MODE off CACHE STRING "")\n'
                f'add_subdirectory("{ROOT.as_posix()}" Graph)\n'
                "add_executable(host main.cpp)\n"
                "target_link_libraries(host PRIVATE Graph::Graph)\n"
            )
            (host / "main.cpp").write_text(
                '#include "graph_builder.h"\n'
                '#include "graph_executor.h"\n'
                "int main()\n"
                "{\n"
                "    graph::graph_builder builder;\n"
                '    builder.add_node("node", [](const auto&)\n'
                "        { return std::any(1); });\n"
                "    std::shared_ptr<graph::dependency_graph> g;\n"
                "    std::unordered_map<graph::node_id, std::any> results;\n"
                "    graph::graph_executor executor;\n"
                "    const bool ok = builder.build(g).ok() &&\n"
                "        executor.run(*g, results).ok();\n"
                "    return ok ? 0 : 1;\n"
                "}\n"
            )
            self.run_command("cmake", "-S", str(host), "-B", str(build), "-G", "Ninja")
            self.run_command("cmake", "--build", str(build))
            self.run_command(str(build / "host"))
            self.assertFalse((host / "Testing").exists())


if __name__ == "__main__":
    unittest.main()
