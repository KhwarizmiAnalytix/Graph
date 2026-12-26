# XGraph

[![CI](https://github.com/KhwarizmiAnalytix/XGraph/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/KhwarizmiAnalytix/XGraph/actions/workflows/build.yml)
[![Toolchains](https://github.com/KhwarizmiAnalytix/XGraph/actions/workflows/toolchains.yml/badge.svg?branch=main)](https://github.com/KhwarizmiAnalytix/XGraph/actions/workflows/toolchains.yml)
[![Coverage](https://codecov.io/gh/KhwarizmiAnalytix/XGraph/branch/main/graph/badge.svg)](https://app.codecov.io/gh/KhwarizmiAnalytix/XGraph)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](CMakeLists.txt)
[![Platforms: Linux, macOS, Windows](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg)](https://github.com/KhwarizmiAnalytix/XGraph/actions/workflows/build.yml)
[![License: noncommercial or commercial](https://img.shields.io/badge/license-noncommercial%20%2F%20commercial-blue.svg)](LICENSE)

[Documentation](docs/README.md) · [Issues](https://github.com/KhwarizmiAnalytix/XGraph/issues)

XGraph is a standalone C++20 computational graph library for dependency
discovery, parallel execution, incremental evaluation and reusable
computational sessions. Existing functions become steps of a computation
without being changed, if they read only their inputs and their results can be
read from several threads at once. Public target: `XGraph::XGraph`.

```sh
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DXGRAPH_ENABLE_BENCHMARK=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The task queue of Parallel is compiled into XGraph, so users of XGraph need no other library.
Parallel, googletest and benchmark are pinned Git submodules in `ThirdParty`; the last two
serve only the tests. Set `XGRAPH_ENABLE_TESTING=OFF` when consuming only the library.

Embed XGraph in a CMake project, or replace the first line with
`find_package(XGraph CONFIG REQUIRED)` to use an installed copy:

```cmake
add_subdirectory(ThirdParty/XGraph)
target_link_libraries(my_app PRIVATE XGraph::XGraph)
```

Include its headers as `#include "xgraph_session.h"`. The namespace is `xgraph`.

The supported standalone build is CMake. XSigma maintains its Bazel overlays separately.
Headers are in `include/`, sources in `src/` and tests in `Testing/`.
To inspect a graph and its execution, build the viewer with `--examples on` and
follow [the graph viewer notes](docs/README.md#graph-viewer).

### Reproducing CI with the setup helper

CI and local builds use the documented dotted actions and named options from
`python Scripts/setup.py --help`:

```sh
python Scripts/setup.py config.build.test.release.ninja.clang --build-dir build
python Scripts/setup.py install.release --build-dir build --install-prefix install
python Scripts/setup.py config.build.test --build-dir build-debug --compiler clang-cl --build-type Debug --testing on --benchmark off
```

Only declared options are accepted. Tool commands, raw build-system arguments,
and a `--` argument separator are rejected. Paths, backend selections, GPU
architectures, test filters, and installation settings have named options in
the usage text. `--source-dir` selects a dependency or installed-package consumer
project. `verifycache --build-dir build --target TARGET` checks the launcher and
clean-rebuild cache hits. `verifytoolchain` checks the compiler selected by Ninja.
Run Windows Ninja builds in a Visual Studio developer environment.

Bazel CI uses the same action style and the options listed by
`python Scripts/setup_bazel.py --help`, for example:

```sh
python Scripts/setup_bazel.py build --target //:XGraph --compiler default
```

## Related projects

- [Parallel](https://github.com/KhwarizmiAnalytix/Parallel): map-reduce, task queues and thread pools

## License

<!-- license:begin (managed by lint-tool license) -->
Dual licensed:

- **Free for noncommercial use**, including research, study and academic work, under [PolyForm-Noncommercial-1.0.0](LICENSE).
- **Commercial use requires a commercial licence** from XSigma: <licensing@xsigma.co.uk>.

Third-party material keeps its own licence.
<!-- license:end -->
