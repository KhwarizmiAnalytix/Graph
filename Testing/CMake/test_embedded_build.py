# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

"""Check that a host project can add XGraph with add_subdirectory()."""

import os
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
    """Build host projects that add XGraph's source tree, and run them."""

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

    def test_host_project_builds_and_runs_against_graph(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            host = Path(directory) / "host"
            build = Path(directory) / "build"
            host.mkdir()
            (host / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\n"
                "project(Host LANGUAGES CXX)\n"
                "set(XGRAPH_ENABLE_TESTING OFF)\n"
                f'add_subdirectory("{ROOT.as_posix()}" XGraph)\n'
                "add_executable(host main.cpp)\n"
                "target_link_libraries(host PRIVATE XGraph::XGraph)\n"
            )
            (host / "main.cpp").write_text(
                '#include "xgraph_builder.h"\n'
                '#include "xgraph_session.h"\n'
                "int main()\n"
                "{\n"
                "    xgraph::xgraph_builder builder;\n"
                '    const auto id = builder.add_node("node", [](const auto&)\n'
                "        { return std::any(1); });\n"
                "    std::shared_ptr<xgraph::xgraph_dependency_graph> g;\n"
                "    if (!builder.build(g).ok())\n"
                "        return 1;\n"
                "    xgraph::xgraph_executor executor;\n"
                "    xgraph::xgraph_session session(g, executor);\n"
                "    return session.evaluate({id}).ok() ? 0 : 2;\n"
                "}\n"
            )
            self.run_command("cmake", "-S", str(host), "-B", str(build), "-G", "Ninja")
            self.run_command("cmake", "--build", str(build))
            self.run_program(build / "host", build)
            self.assertFalse((host / "Testing").exists())

    def test_host_project_can_also_link_parallel(self) -> None:
        """The task queue inside XGraph must not clash with the host's own."""
        for shared in ("ON", "OFF"):
            with (
                self.subTest(shared=shared),
                tempfile.TemporaryDirectory() as directory,
            ):
                host = Path(directory) / "host"
                build = Path(directory) / "build"
                host.mkdir()
                (host / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.24)\n"
                    "project(Host VERSION 1.0 LANGUAGES CXX C)\n"
                    "set(XGRAPH_ENABLE_TESTING OFF)\n"
                    "set(PARALLEL_ENABLE_TESTING OFF)\n"
                    "set(PARALLEL_ENABLE_BENCHMARK OFF)\n"
                    # An LTO archive only links when ar matches the compiler,
                    # which is a property of the machine and not of Parallel.
                    'set(PARALLEL_LTO_MODE off CACHE STRING "")\n'
                    f'add_subdirectory("{ROOT.as_posix()}/ThirdParty/Parallel" P)\n'
                    f'add_subdirectory("{ROOT.as_posix()}" XGraph)\n'
                    "add_executable(host main.cpp)\n"
                    "target_link_libraries(\n"
                    "  host PRIVATE Parallel::Parallel XGraph::XGraph)\n"
                )
                (host / "main.cpp").write_text(
                    '#include "xgraph_builder.h"\n'
                    '#include "xgraph_session.h"\n'
                    '#include "include/parallel.h"\n'
                    "int main()\n"
                    "{\n"
                    "    threaded_callback_queue queue;\n"
                    "    queue.set_number_of_threads(2);\n"
                    "    auto two = queue.push([] { return 2; });\n"
                    "    xgraph::xgraph_builder builder;\n"
                    '    const auto id = builder.add_node("node",\n'
                    "        [](const auto&) { return std::any(1); });\n"
                    "    std::shared_ptr<xgraph::xgraph_dependency_graph> g;\n"
                    "    if (!builder.build(g).ok())\n"
                    "        return 1;\n"
                    "    xgraph::xgraph_executor executor;\n"
                    "    xgraph::xgraph_session session(g, executor);\n"
                    "    const bool ok = session.evaluate({id}).ok() &&\n"
                    "        std::any_cast<int>(*session.result(id)) == 1 &&\n"
                    "        queue.get(two) == 2;\n"
                    "    return ok ? 0 : 1;\n"
                    "}\n"
                )
                self.run_command(
                    "cmake",
                    "-S",
                    str(host),
                    "-B",
                    str(build),
                    "-G",
                    "Ninja",
                    f"-DBUILD_SHARED_LIBS={shared}",
                )
                self.run_command("cmake", "--build", str(build))
                self.run_program(build / "host", build)


if __name__ == "__main__":
    unittest.main()
