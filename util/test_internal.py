#!/usr/bin/env python3
"""Build and run C-level internal regression tests.

These tests exercise VM invariants that cannot be expressed safely as ordinary
Saynaa scripts (for example, the fatal-error boundary). The shared library is
built from the configured source tree so the test always links the same code
as the interpreter.
"""

import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).parent.parent.resolve()
TESTS = ("fatal_boundary", "bytecode_validation", "public_api", "repl_regression")


def run(cmd, **kwargs):
    print("+ " + " ".join(str(c) for c in cmd))
    return subprocess.run([str(c) for c in cmd], cwd=ROOT, **kwargs)


def main():
    mode = os.environ.get("SAYNAA_MODE", "DEBUG")
    build = ["make", "libsaynaa.so", "READLINE=disable", f"MODE={mode}", "-j8"]
    result = run(build)
    if result.returncode != 0:
        return result.returncode

    cc = os.environ.get("CC", "gcc")
    extra = ["-DNDEBUG"] if mode == "RELEASE" else []
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = str(ROOT) + os.pathsep + env.get("LD_LIBRARY_PATH", "")

    for name in TESTS:
        src = ROOT / "test" / "internal" / (name + ".c")
        binary = ROOT / "test" / "internal" / name
        result = run([
            cc, "-g", "-O0", "-rdynamic", *extra, str(src),
            "-I", str(ROOT / "src"),
            "-L", str(ROOT), "-lsaynaa", "-Wl,-rpath," + str(ROOT),
            "-lm", "-ldl", "-o", str(binary),
        ])
        if result.returncode != 0:
            return result.returncode
        result = run([binary], env=env)
        if result.returncode != 0:
            return result.returncode
    return 0


if __name__ == "__main__":
    sys.exit(main())
