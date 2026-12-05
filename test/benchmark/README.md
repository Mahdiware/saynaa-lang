# Saynaa Benchmark Suite

This directory contains phase-oriented benchmarks for Saynaa.

## Cross-language investigation

`cross_language.py` retains the original 14 cross-language workloads and adds
focused local/global read and write cases, global access from functions and
closures, shadowing, dynamic global creation, and module-level access. It also
covers arithmetic, loops, calls, collections, strings, branches, allocation/GC,
sorting, math, imports, and startup. Each generated script checks its expected
result. The runner reports VM/body time separately from process wall time and
records per-process CPU time and peak RSS via POSIX `wait4`.

Build Saynaa in release mode, then run:

```bash
make MODE=RELEASE
python3 test/benchmark/cross_language.py --warmup 2 --iterations 7
```

Lua and Python versions are captured in the JSON output. To compare computed
goto with the C-switch dispatch build, build it into a separate object
directory and pass the binary:

```bash
make MODE=RELEASE COMPUTED_GOTO=disable \
  NAME=/tmp/saynaa-switch OBJ_DIR=/tmp/saynaa-switch-obj/
python3 test/benchmark/cross_language.py \
  --saynaa-switch /tmp/saynaa-switch --warmup 2 --iterations 7
```

To keep pre- and post-change results separate, pass explicit output paths. Run
the first command on the baseline revision and the second on the optimized
revision:

```bash
# On the baseline revision:
python3 test/benchmark/cross_language.py --warmup 2 --iterations 7 \
  --json-out docs/performance/benchmark_results_before.json
# On the optimized revision:
python3 test/benchmark/cross_language.py --warmup 2 --iterations 7 \
  --json-out docs/performance/benchmark_results_after.json
```

The original investigation data in `docs/performance/benchmark_results.json`
is preserved; use a different output path for new runs.

## Case Discovery

`util/run.py` auto-discovers benchmark cases from top-level files in `tests/benchmark/phases/*.sa`.

Metadata is read from header comments at the top of each benchmark file:

```ruby
# case_id="runtime.function_call"
# phase="runtime"
# description="Tight function call loop"
# mode="run-source"
# ops=250000
```

Header fields:
- required: `case_id`, `phase`, `description`, `mode`
- optional: `ops` (used for throughput)

If a file is missing required header fields, the runner infers safe defaults instead of crashing.

## Phases Covered

- compile: source to bytecode compilation
- runtime: loop math, function calls, method dispatch, attribute access, collections, string ops, module calls
- bytecode: precompiled bytecode execution

## Run Benchmarks

From repository root:

```bash
python3 util/run.py --app ./saynaa
```

With fewer runs for quick checks:

```bash
python3 util/run.py --app ./saynaa --warmup 1 --iterations 3
```

Run a specific phase:

```bash
python3 util/run.py --app ./saynaa --phase runtime
```

Run a single case:

```bash
python3 util/run.py --app ./saynaa --case runtime_function_call.sa
```

`--case` accepts either:
- case id (`runtime.method_dispatch`)
- benchmark file name (`runtime_method_dispatch.sa`)

When comparing binaries (`--app1`, `--app2`, ...), all apps run the same case files.

### Case Files Used By Both App1 and App2

- `bytecode_loop.sa`
- `compile_frontend.sa`
- `runtime_loop.sa`
- `runtime_function_call.sa`
- `runtime_method_dispatch.sa`
- `runtime_attribute_access.sa`
- `runtime_collections.sa`
- `runtime_string_ops.sa`
- `module_import.sa`

## Baseline Comparison

Save current report (default path is `tests/benchmark/results/latest.json`), then compare future runs:

```bash
python3 util/run.py --app ./saynaa --baseline tests/benchmark/results/latest.json
```

The runner prints per-case median, p95, standard deviation, throughput (when operation counts are known), and delta versus baseline.

## Regression Gate

Fail the run when selected benchmarks regress beyond a threshold:

```bash
python3 util/run.py \
	--app ./saynaa \
	--baseline tests/benchmark/results/latest.json \
	--fail-on-regression-pct 15
```

Gate only specific cases:

```bash
python3 util/run.py \
	--app ./saynaa \
	--baseline tests/benchmark/results/latest.json \
	--fail-on-regression-pct 15 \
	--gate-case runtime.loop \
	--gate-case runtime.method_dispatch
```

Require baseline coverage for gated cases:

```bash
python3 util/run.py \
	--app ./saynaa \
	--baseline tests/benchmark/results/latest.json \
	--fail-on-regression-pct 15 \
	--fail-on-missing-baseline
```

Exit status:
- `0`: success
- `1`: invalid inputs or runtime error
- `2`: regression gate failed

## Multi-App Comparison (HTML)

Compare two binaries and generate a user-friendly HTML report:

```bash
python3 util/compare.py \
	--app1 ./saynaa \
	--app2 /usr/local/bin/saynaa
```

Compare more binaries with incremental flags (`--app3`, `--app4`, ...):

```bash
python3 util/compare.py \
	--app1 ./saynaa \
	--app2 /usr/local/bin/saynaa \
	--app3 ./saynaa-experimental
```

Optional display names for report cards and table headers (`--name1`, `--name2`, ...):

```bash
python3 util/compare.py \
	--app1 ./saynaa --name1 local \
	--app2 /usr/local/bin/saynaa --name2 system
```

Custom output paths:

```bash
python3 util/compare.py \
	--app1 ./saynaa \
	--app2 /usr/local/bin/saynaa \
	--html-out tests/benchmark/results/my-compare.html \
	--json-out tests/benchmark/results/my-compare.json
```

The HTML report includes:
- per-app ranking cards
- wins per benchmark case
- geomean metrics vs reference app (`app1`)
- per-case latency, delta vs best, and throughput
- phase filters for quick browsing
