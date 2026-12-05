#!/usr/bin/env python3
"""Reproducible Saynaa/Lua/Python workload benchmarks.

The runner generates equivalent scripts in a temporary directory, validates
each workload with a fixed result assertion, and records timing and resource
usage without changing production sources.
"""

import argparse
import json
import os
import platform
import re
import shutil
import statistics
import tempfile
import time
import subprocess
from datetime import datetime, timezone
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


def build_cases():
    cases = []

    def add(name, expected, saynaa, python, lua, modules=None):
        cases.append({
            "id": name,
            "expected": expected,
            "sources": {"saynaa": saynaa, "python": python, "lua": lua},
            "modules": modules or {},
        })

    add("arithmetic", 499999500000,
        """sum = 0
for i in 0..1000000
  sum += i
end
result = sum""",
        """result = 0
for i in range(1_000_000):
    result += i""",
        """local result = 0
for i = 0, 999999 do result = result + i end""")

    add("nested_loops", 250000,
        """count = 0
for i in 0..500
  for j in 0..500
    count += 1
  end
end
result = count""",
        """result = 0
for i in range(500):
    for j in range(500):
        result += 1""",
        """local result = 0
for i = 1, 500 do
  for j = 1, 500 do result = result + 1 end
end""")

    add("function_calls", 200000,
        """function work()
  function add1(value)
    return value + 1
  end
  result = 0
  for i in 0..200000
    result = add1(result)
  end
  return result
end
result = work()""",
        """def work():
    def add1(value):
        return value + 1
    result = 0
    for _ in range(200_000):
        result = add1(result)
    return result
result = work()""",
        """local function work()
  local function add1(value) return value + 1 end
  local result = 0
  for i = 1, 200000 do result = add1(result) end
  return result
end
local result = work()""")

    add("recursion", 46368,
        """function work()
  fib = null
  fib = function(n)
    if n < 2
      return n
    end
    return fib(n - 1) + fib(n - 2)
  end
  return fib(24)
end
result = work()""",
        """def work():
    def fib(n):
        if n < 2:
            return n
        return fib(n - 1) + fib(n - 2)
    return fib(24)
result = work()""",
        """local function work()
  local function fib(n)
    if n < 2 then return n end
    return fib(n - 1) + fib(n - 2)
  end
  return fib(24)
end
local result = work()""")

    add("local_access", 31249875000,
        """function work()
  total = 0
  for i in 0..250000
    total += i
  end
  return total
end
result = work()""",
        """def work():
    total = 0
    for i in range(250_000):
        total += i
    return total
result = work()""",
        """local function work()
  local total = 0
  for i = 0, 249999 do
    total = total + i
  end
  return total
end
local result = work()""")

    add("global_access", 31249875000,
        """total = 0
function work()
  for i in 0..250000
    total += i
  end
  return total
end
result = work()""",
        """total = 0
def work():
    global total
    for i in range(250_000):
        total += i
    return total
result = work()""",
        """total = 0
local function work()
  for i = 0, 249999 do total = total + i end
  return total
end
local result = work()""")

    add("collections", 112522500,
        """items = []
index = {}
for i in 0..15000
  items.append(i)
  index[i] = i + 1
end
result = 0
for i in 0..15000
  result += index[i]
end
result += items.length""",
        """items = []
index = {}
for i in range(15_000):
    items.append(i)
    index[i] = i + 1
result = 0
for i in range(15_000):
    result += index[i]
result += len(items)""",
        """local items, index = {}, {}
for i = 0, 14999 do
  items[#items + 1] = i
  index[i] = i + 1
end
local result = #items
for i = 0, 14999 do result = result + index[i] end""")

    add("string_manipulation", 2000,
        """text = ""
for i in 0..2000
  text += "x"
end
result = text.length""",
        """text = ""
for _ in range(2_000):
    text += "x"
result = len(text)""",
        """local text = ""
for i = 1, 2000 do text = text .. "x" end
local result = #text""")

    add("conditionals", -150000,
        """total = 0
for i in 0..300000
  if i % 2 == 0
    total += i
  else
    total -= i
  end
end
result = total""",
        """total = 0
for i in range(300_000):
    if i % 2 == 0:
        total += i
    else:
        total -= i
result = total""",
        """local total = 0
for i = 0, 299999 do
  if i % 2 == 0 then total = total + i else total = total - i end
end
local result = total""")

    add("allocations", 300000,
        """rows = []
for i in 0..150000
  rows.append([i, i + 1])
end
result = rows.length + rows[149999][1]""",
        """rows = []
for i in range(150_000):
    rows.append([i, i + 1])
result = len(rows) + rows[149_999][1]""",
        """local rows = {}
for i = 0, 149999 do rows[#rows + 1] = {i, i + 1} end
local result = #rows + rows[150000][2]""")

    add("gc_churn", 200000,
        """function work()
  count = 0
  for i in 0..200000
    scratch = [i, i + 1]
    count += 1
  end
  return count
end
result = work()""",
        """def work():
    count = 0
    for i in range(200_000):
        scratch = [i, i + 1]
        count += 1
    return count
result = work()""",
        """local function work()
  local count, scratch = 0, nil
  for i = 0, 199999 do
    scratch = {i, i + 1}
    count = count + 1
  end
  return count
end
local result = work()""")

    add("sorting", 801,
        """values = []
for i in 0..400
  values.append(400 - i)
end
for i in 0..400
  for j in 0..(399 - i)
    if values[j] > values[j + 1]
      temp = values[j]
      values[j] = values[j + 1]
      values[j + 1] = temp
    end
  end
end
result = values[0] + values[399] + values.length""",
        """values = list(range(400, 0, -1))
for i in range(400):
    for j in range(399 - i):
        if values[j] > values[j + 1]:
            values[j], values[j + 1] = values[j + 1], values[j]
result = values[0] + values[-1] + len(values)""",
        """local values = {}
for i = 1, 400 do values[i] = 401 - i end
for i = 1, 400 do
  for j = 1, 399 - i + 1 do
    if values[j] > values[j + 1] then
      local temp = values[j]
      values[j] = values[j + 1]
      values[j + 1] = temp
    end
  end
end
local result = values[1] + values[400] + #values""")

    add("stdlib_math", 21082008,
        """total = 0
for i in 1..100001
  total += math.sqrt(i)
end
result = int(total)""",
        """total = 0.0
for i in range(1, 100_001):
    total += math.sqrt(i)
result = math.floor(total)""",
        """local total = 0
for i = 1, 100000 do total = total + math.sqrt(i) end
local result = math.floor(total)""")

    add("module_loading", 84,
        """import mod_a
import mod_b
import mod_c
result = mod_a.value + mod_b.value + mod_c.value""",
        """import mod_a
import mod_b
import mod_c
result = mod_a.value + mod_b.value + mod_c.value""",
        """local mod_a = require("mod_a")
local mod_b = require("mod_b")
local mod_c = require("mod_c")
local result = mod_a.value + mod_b.value + mod_c.value""",
        modules={
            "saynaa": {"mod_a.sa": "value = 10\n", "mod_b.sa": "value = 20\n", "mod_c.sa": "value = 54\n"},
            "python": {"mod_a.py": "value = 10\n", "mod_b.py": "value = 20\n", "mod_c.py": "value = 54\n"},
            "lua": {"mod_a.lua": "return {value = 10}\n", "mod_b.lua": "return {value = 20}\n", "mod_c.lua": "return {value = 54}\n"},
        })

    add("local_reads", 700000,
        """value = 7
total = 0
for i in 0..100000
  total += value
end
result = total""",
        """value = 7
total = 0
for _ in range(100_000):
    total += value
result = total""",
        """local value, total = 7, 0
for i = 1, 100000 do total = total + value end
local result = total""")

    add("global_reads", 700000,
        """value = 7
total = 0
for i in 0..100000
  total += value
end
result = total""",
        """value = 7
total = 0
for _ in range(100_000):
    total += value
result = total""",
        """value = 7
total = 0
for i = 1, 100000 do total = total + value end
local result = total""")

    add("local_writes", 100000,
        """counter = 0
for i in 0..100000
  counter += 1
end
result = counter""",
        """counter = 0
for _ in range(100_000):
    counter += 1
result = counter""",
        """local counter = 0
for i = 1, 100000 do counter = counter + 1 end
local result = counter""")

    add("global_writes", 100000,
        """counter = 0
function work()
  for i in 0..100000
    counter += 1
  end
  return counter
end
result = work()""",
        """counter = 0
def work():
    global counter
    for _ in range(100_000):
        counter += 1
    return counter
result = work()""",
        """counter = 0
local function work()
  for i = 1, 100000 do counter = counter + 1 end
  return counter
end
local result = work()""")

    add("function_global_reads", 700000,
        """value = 7
function work()
  total = 0
  for i in 0..100000
    total += value
  end
  return total
end
result = work()""",
        """value = 7
def work():
    total = 0
    for _ in range(100_000):
        total += value
    return total
result = work()""",
        """value = 7
local function work()
  local total = 0
  for i = 1, 100000 do total = total + value end
  return total
end
local result = work()""")

    add("nested_function_global_reads", 500000,
        """value = 5
function work()
  reader = function()
    return value
  end
  total = 0
  for i in 0..100000
    total += reader()
  end
  return total
end
result = work()""",
        """value = 5
def work():
    def reader():
        return value
    total = 0
    for _ in range(100_000):
        total += reader()
    return total
result = work()""",
        """value = 5
local function work()
  local function reader() return value end
  local total = 0
  for i = 1, 100000 do total = total + reader() end
  return total
end
local result = work()""")

    add("shadowed_global", 500000,
        """value = 2
function work(value)
  total = 0
  for i in 0..100000
    total += value
  end
  return total
end
result = work(3) + value * 100000""",
        """value = 2
def work(value):
    total = 0
    for _ in range(100_000):
        total += value
    return total
result = work(3) + value * 100_000""",
        """value = 2
local function work(value)
  local total = 0
  for i = 1, 100000 do total = total + value end
  return total
end
local result = work(3) + value * 100000""")

    add("dynamic_global_creation", 42,
        """define("runtime_created_global", 42)
result = runtime_created_global""",
        """globals()["runtime_created_global"] = 42
result = runtime_created_global""",
        """_G.runtime_created_global = 42
local result = runtime_created_global""")

    add("module_global_access", 100000,
        """module_counter = 0
for i in 0..100000
  module_counter += 1
end
result = module_counter""",
        """module_counter = 0
for _ in range(100_000):
    module_counter += 1
result = module_counter""",
        """module_counter = 0
for i = 1, 100000 do module_counter = module_counter + 1 end
local result = module_counter""")

    return cases


LOCAL_SCOPE_CASES = {
    "arithmetic", "nested_loops", "collections", "string_manipulation",
    "conditionals", "allocations", "sorting", "stdlib_math",
    "local_reads", "local_writes",
}


def source_for(language, body, expected, case_id):
    if case_id in LOCAL_SCOPE_CASES:
        if language == "saynaa":
            body = f"function benchmark()\n{indent(body, '  ')}\n  return result\nend\nresult = benchmark()"
        elif language == "python":
            body = f"def benchmark():\n{indent(body, '    ')}\n    return result\nresult = benchmark()"
        else:
            body = f"local function benchmark()\n{indent(body, '  ')}\n  return result\nend\nlocal result = benchmark()"
    prelude = "import math\n" if case_id == "stdlib_math" and language == "saynaa" else ""
    if case_id == "stdlib_math" and language == "python":
        prelude = "import math\n"
    if language == "saynaa":
        return f"{prelude}{body}\nassert(result == {expected})\n"
    if language == "python":
        return (
            "import time as _time\n" + prelude +
            "_start = _time.perf_counter()\n"
            f"{body}\nassert result == {expected}\n"
            "print('INNER_NS', int((_time.perf_counter() - _start) * 1e9), file=__import__('sys').stderr)\n"
        )
    return (
        "local _start = os.clock()\n"
        f"{body}\nassert(result == {expected})\n"
        "io.stderr:write('INNER_NS ', math.floor((os.clock() - _start) * 1e9), '\\n')\n"
    )


def indent(text, prefix):
    return "\n".join(prefix + line if line else line for line in text.splitlines())


def timed(command, timeout, cwd=None):
    if not hasattr(os, "wait4"):
        raise RuntimeError("This runner requires POSIX wait4 for per-process resource usage")
    with tempfile.TemporaryFile(mode="w+b") as stdout, tempfile.TemporaryFile(mode="w+b") as stderr:
        start = time.perf_counter()
        pid = os.fork()
        if pid == 0:
            try:
                os.dup2(stdout.fileno(), 1)
                os.dup2(stderr.fileno(), 2)
                if cwd is not None:
                    os.chdir(cwd)
                os.execvp(str(command[0]), list(map(str, command)))
            except BaseException:
                os._exit(127)
        try:
            waited_pid, status, usage = os.wait4(pid, 0)
        except BaseException:
            os.kill(pid, 9)
            os.waitpid(pid, 0)
            raise
        wall_s = time.perf_counter() - start
        stdout.seek(0)
        stderr.seek(0)
        stdout_text = stdout.read().decode("utf-8", errors="replace")
        stderr_text = stderr.read().decode("utf-8", errors="replace")
    returncode = os.waitstatus_to_exitcode(status)
    if returncode:
        raise RuntimeError(f"Command failed ({returncode}): {' '.join(map(str, command))}\n{stderr_text}{stdout_text}")
    user_s = usage.ru_utime
    system_s = usage.ru_stime
    return {
        "wall_ms": wall_s * 1000,
        "user_ms": user_s * 1000,
        "system_ms": system_s * 1000,
        "max_rss_kb": int(usage.ru_maxrss),
        "cpu_utilization_pct": ((user_s + system_s) / wall_s * 100) if wall_s else 0,
        "stdout": stdout_text,
        "stderr": stderr_text,
    }


def inner_ns(language, result):
    if language == "saynaa":
        match = re.search(r"runtime:\s*([0-9.]+)\s*ms", result["stdout"])
        if not match:
            raise RuntimeError("Saynaa did not report VM runtime with --ms")
        return float(match.group(1)) * 1_000_000
    match = re.search(r"INNER_NS\s+(\d+)", result["stderr"])
    if not match:
        raise RuntimeError(f"{language} did not report inner timing")
    return int(match.group(1))


def version(command):
    proc = subprocess.run(command, text=True, capture_output=True, check=True)
    return (proc.stdout + proc.stderr).strip().splitlines()[0]


def measure_samples(command, iterations, timeout, cwd=None):
    samples = [timed(command, timeout, cwd=cwd) for _ in range(iterations)]
    return {
        "samples": [{k: v for k, v in row.items() if k not in ("stdout", "stderr")} for row in samples],
        "median_wall_ms": statistics.median(row["wall_ms"] for row in samples),
        "min_wall_ms": min(row["wall_ms"] for row in samples),
        "max_wall_ms": max(row["wall_ms"] for row in samples),
        "median_cpu_ms": statistics.median(row["user_ms"] + row["system_ms"] for row in samples),
        "median_rss_kb": int(statistics.median(row["max_rss_kb"] for row in samples)),
        "median_cpu_utilization_pct": statistics.median(row["cpu_utilization_pct"] for row in samples),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--saynaa", default=str(ROOT / "saynaa"))
    parser.add_argument("--saynaa-switch", default=None, help="Optional same-release switch-dispatch build")
    parser.add_argument("--lua", default=shutil.which("lua") or "lua")
    parser.add_argument("--python", default=shutil.which("python3") or "python3")
    parser.add_argument("--warmup", type=int, default=1)
    parser.add_argument("--iterations", type=int, default=7)
    parser.add_argument("--case", action="append", default=[], help="Benchmark case id (repeatable)")
    parser.add_argument("--timeout", type=float, default=60)
    parser.add_argument("--json-out", default=str(ROOT / "docs/performance/benchmark_results.json"))
    args = parser.parse_args()

    saynaa = str(Path(args.saynaa).resolve())
    saynaa_switch = str(Path(args.saynaa_switch).resolve()) if args.saynaa_switch else None
    lua = shutil.which(args.lua) or args.lua
    python = shutil.which(args.python) or args.python
    versions = {"saynaa": version([saynaa, "--version"]),
                "lua": version([lua, "-v"]),
                "python": version([python, "--version"])}
    if saynaa_switch:
        versions["saynaa_switch"] = version([saynaa_switch, "--version"])
    cases = build_cases()
    if args.case:
        selected = set(args.case)
        unknown = selected - {case["id"] for case in cases}
        if unknown:
            parser.error("unknown --case value(s): " + ", ".join(sorted(unknown)))
        cases = [case for case in cases if case["id"] in selected]
    results = []

    with tempfile.TemporaryDirectory(prefix="saynaa-cross-bench-") as temp_name:
        temp = Path(temp_name)
        apps = [("saynaa", saynaa, "saynaa")]
        if saynaa_switch:
            apps.append(("saynaa_switch", saynaa_switch, "saynaa"))
        apps.extend([("lua", lua, "lua"), ("python", python, "python")])
        for case_index, case in enumerate(cases):
            row = {"id": case["id"], "expected": case["expected"], "languages": {}}
            case_apps = apps[:]
            if saynaa_switch and case_index % 2:
                case_apps[0], case_apps[1] = case_apps[1], case_apps[0]
            for language, app, family in case_apps:
                extension = {"saynaa": ".sa", "lua": ".lua", "python": ".py"}[family]
                workdir = temp / language / case["id"]
                workdir.mkdir(parents=True)
                for filename, content in case["modules"].get(family, {}).items():
                    (workdir / filename).write_text(content, encoding="utf-8")
                source = source_for(family, case["sources"][family], case["expected"], case["id"])
                script = workdir / ("main" + extension)
                script.write_text(source, encoding="utf-8")

                if family == "saynaa":
                    bytecode = workdir / "main.sbc"
                    compile_samples = measure_samples(
                        [app, "-b", "-o", bytecode, script], args.iterations, args.timeout,
                        cwd=workdir,
                    )
                    run_command = [app, "-m", bytecode]
                    source_command = [app, "-m", script]
                    compile_metrics = compile_samples
                elif family == "lua":
                    run_command = [app, script]
                    source_command = run_command
                    compile_metrics = None
                else:
                    run_command = [app, "-B", script]
                    source_command = run_command
                    compile_metrics = None

                for _ in range(args.warmup):
                    warmup = timed(run_command, args.timeout, cwd=workdir)
                    if family != "saynaa":
                        inner_ns(family, warmup)

                runtime_rows = [timed(run_command, args.timeout, cwd=workdir) for _ in range(args.iterations)]
                internal_ns = [inner_ns(family, sample) for sample in runtime_rows]
                source_rows = runtime_rows if source_command == run_command else [
                    timed(source_command, args.timeout, cwd=workdir) for _ in range(args.iterations)
                ]
                row["languages"][language] = {
                    "runtime": {
                        "samples": [{k: v for k, v in sample.items() if k not in ("stdout", "stderr")} for sample in runtime_rows],
                        "internal_ms": [n / 1e6 for n in internal_ns],
                        "median_internal_ms": statistics.median(internal_ns) / 1e6,
                        "min_internal_ms": min(internal_ns) / 1e6,
                        "max_internal_ms": max(internal_ns) / 1e6,
                        "median_wall_ms": statistics.median(s["wall_ms"] for s in runtime_rows),
                        "min_wall_ms": min(s["wall_ms"] for s in runtime_rows),
                        "max_wall_ms": max(s["wall_ms"] for s in runtime_rows),
                        "median_cpu_ms": statistics.median(s["user_ms"] + s["system_ms"] for s in runtime_rows),
                        "median_rss_kb": int(statistics.median(s["max_rss_kb"] for s in runtime_rows)),
                        "median_cpu_utilization_pct": statistics.median(s["cpu_utilization_pct"] for s in runtime_rows),
                    },
                    "source_end_to_end": {
                        "median_wall_ms": statistics.median(s["wall_ms"] for s in source_rows),
                        "min_wall_ms": min(s["wall_ms"] for s in source_rows),
                        "max_wall_ms": max(s["wall_ms"] for s in source_rows),
                    },
                    "compile": compile_metrics,
                }

                if family != "saynaa":
                    output = runtime_rows[-1]["stdout"].strip()
                    if output:
                        raise RuntimeError(f"{language}/{case['id']} unexpectedly wrote stdout: {output}")

            results.append(row)
            print(f"{case['id']:22} " + " ".join(
                f"{lang}={row['languages'][lang]['runtime']['median_internal_ms']:.3f}ms"
                for lang in row["languages"]
            ))

    startup = {"executable_startup": {}, "empty_program": {}}
    saynaa_startup_commands = {
        "executable_startup": [saynaa, "--version"],
        "empty_program": [saynaa, "-c", "null"],
    }
    if saynaa_switch:
        startup["executable_startup"]["saynaa_switch"] = measure_samples(
            [saynaa_switch, "--version"], args.iterations, args.timeout
        )
        startup["empty_program"]["saynaa_switch"] = measure_samples(
            [saynaa_switch, "-c", "null"], args.iterations, args.timeout
        )
    startup_commands = {
        "saynaa": saynaa_startup_commands,
        "lua": {"executable_startup": [lua, "-v"], "empty_program": [lua, "-e", ""]},
        "python": {"executable_startup": [python, "--version"], "empty_program": [python, "-c", "pass"]},
    }
    for language, commands in startup_commands.items():
        for category, command in commands.items():
            startup[category][language] = measure_samples(command, args.iterations, args.timeout)

    report = {
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "system": {
            "platform": platform.platform(),
            "machine": platform.machine(),
            "cpu": next((line.split(":", 1)[1].strip() for line in Path("/proc/cpuinfo").read_text().splitlines() if line.startswith("model name")), None),
            "logical_cpus_available": len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else os.cpu_count(),
            "python_runner": platform.python_version(),
            "resource_accounting": "os.wait4 child user/system CPU and peak RSS",
        },
        "versions": versions,
        "config": {
            "warmup": args.warmup,
            "iterations": args.iterations,
            "timeout_seconds": args.timeout,
            "selected_cases": args.case,
        },
        "startup": startup,
        "results": results,
    }
    output = Path(args.json_out).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Raw results: {output}")


if __name__ == "__main__":
    main()
