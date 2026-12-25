# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

"""
Build Operations Helper Module

Handles the build step (ninja / xcodebuild / msvc) for Scripts/setup.py.
"""

import os
import subprocess
import sys
from typing import Optional


def _raise_stack_limit() -> None:
    """Raise the process stack ulimit (soft) to the hard limit.

    Some clang releases blow the default 8MB stack during optimization passes
    (-O1 and above) on large translation units (e.g. vendored googletest),
    crashing with an internal "stack smashing detected" / instruction-selection
    segfault. Raising RLIMIT_STACK before spawning the build (inherited by
    ninja's clang child processes) avoids the crash.
    """
    if sys.platform == "win32":  # resource is POSIX-only.
        return
    import resource

    try:
        soft, hard = resource.getrlimit(resource.RLIMIT_STACK)
        if hard == resource.RLIM_INFINITY or hard > soft:
            resource.setrlimit(resource.RLIMIT_STACK, (hard, hard))
    except (ValueError, OSError):
        pass


def get_logical_processor_count() -> Optional[int]:
    """Get the number of logical processors available."""
    return os.cpu_count()


def build_project(builder: str, build_enum: str, system: str, shell_flag: bool) -> int:
    """
    Build the project using the specified builder.

    Args:
        builder: Build system (ninja, xcodebuild, cmake)
        build_enum: Build type (Release, Debug, RelWithDebInfo)
        system: Operating system (Linux, Darwin, Windows)
        shell_flag: Whether to use shell execution

    Returns:
        Exit code (0 for success, non-zero for failure)
    """
    try:
        if system == "Linux" or builder == "ninja":
            n = get_logical_processor_count()
            cmake_cmd_build = [builder, "-j", str(n)]
        elif builder == "xcodebuild":
            n = get_logical_processor_count()
            cmake_cmd_build = [
                "xcodebuild",
                "-configuration",
                build_enum,
                "-parallelizeTargets",
                "-jobs",
                str(n),
            ]
        elif system == "Windows":
            cmake_cmd_build = [builder, "--build", ".", "--config", build_enum]
        else:
            return 1

        _raise_stack_limit()
        subprocess.check_call(cmake_cmd_build, stderr=subprocess.STDOUT, shell=False)
        return 0

    except subprocess.CalledProcessError:
        return 1
    except Exception:
        return 1
