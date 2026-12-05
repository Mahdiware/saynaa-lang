# Saynaa Performance Optimization Report

## Summary

This pass implemented two targeted runtime changes, preserving source syntax,
bytecode format, and generic fallback behavior:

1. Route VM global stores through the module's existing cached name-to-index
   map instead of linearly scanning all global names on every store.
2. Handle `Range` iteration directly in the VM's `ITER` opcode; retain the
   existing generic iterator path for every other iterable.

The original investigation file, `benchmark_results.json`, remains unchanged.
An expanded 23-workload suite was run before and after the runtime changes.
The paired Saynaa inner-time geometric-mean speedup was **1.107x** across all
23 workloads and **1.064x** across the original 14. This is a measured, modest
overall improvement, not a 2x claim. The measured global loop improved from
7.821 ms to 5.000 ms (1.564x); its ratio to the local equivalent narrowed from
3.05x to 2.28x.

## Baseline and methodology

The historical 14-workload baseline is in
[`benchmark_results.json`](benchmark_results.json). The paired capture used
for this implementation is in
[`benchmark_results_before.json`](benchmark_results_before.json), and the
post-change capture is in
[`benchmark_results_after.json`](benchmark_results_after.json). Additional
focused records are `benchmark_results_global_after.json` (after the global
store change but before range specialization) and
`benchmark_results_after_repeat.json` (repeat of noisy allocation/string
cases). `benchmark_dispatch_comparison.json` records the computed-goto versus
C-switch control on the expanded suite.

Both paired runs used the same Linux x86_64 host, GCC release build flags
(`-O3 -march=native -flto=auto -DNDEBUG`), Saynaa 1.0.2, Lua 5.4.6, Python
3.12.3, the same generated programs, two warm-ups, and seven measured
iterations. The runner asserts each language's expected result. Saynaa's
`-m` value is VM execution time; Lua and Python report body time. Process wall
time, CPU time, and peak RSS are recorded separately. Geometric means below
use `baseline Saynaa internal median / optimized Saynaa internal median`;
they do not mix startup with VM time.

The expanded suite adds nine focused global-resolution cases to the original
14: local/global reads and writes, function global reads and writes, nested
function access, local shadowing, dynamic global creation, and module-level
access. It retains the original arithmetic, loop, call, collection, string,
branch, allocation, sorting, standard-library, import, and startup workloads.

## Implemented changes

### Cached global stores

Before this change, `STORE_GLOBAL_NAME` fetched the name string and called
`moduleSetGlobal()`. That function used `moduleGetGlobalIndex()`, which walked
the module's global-name array and compared strings linearly. This repeated
for every assignment, even though the `Context` already maintains a lazily
rebuilt string-keyed global index and a hot-name cache.

The new `moduleSetGlobalByName()` accepts the existing `String*`, resolves it
through `moduleGetGlobalIndexByName()`, and writes directly to the indexed
globals array. If the name is not present, it follows the previous dynamic
creation path and marks the map dirty. It roots both the name and assigned
object across allocations. The VM's `STORE_GLOBAL_NAME`, module attribute
assignment, and `define()` use this helper. The old C-string
`moduleSetGlobal()` entry point remains available for other host/runtime
callers.

No global slot is embedded in bytecode, and no global-array pointer is cached.
Deletion still invalidates the index map; reassignment updates the current
slot; a missing global still follows the existing missing-name hook and
NameError path. This avoids changing dynamic module behavior or relying on
indices that can shift after deletion.

The intermediate targeted run isolates this change: the 250,000-iteration
global loop fell from 7.821 ms to 5.565 ms (1.405x), while the local loop was
2.568 ms before and 2.559 ms after. The full result later includes the range
fast path as well.

### Range iteration fast path

The `ITER` opcode now branches directly for `OBJ_RANGE`, reading `from` and
`to` and updating the iterator/value slots without calling the generic
`varIterate()` function and its iterable-type switch. The logic preserves the
existing exact-equality stopping rule, including ascending, descending,
fractional, and empty ranges. Lists, maps, strings, instances, and unsupported
iterables continue through `varIterate()` unchanged.

The VM already had guarded numeric fast paths for arithmetic opcodes, so this
pass did not duplicate or replace them. The numeric-loop improvement is from
range dispatch, not a new integer-only arithmetic assumption.

## Before/after results

Times are median internal workload milliseconds. Speedup is
`before / after`; values above 1.0 mean the optimized run was faster.

| Workload | Before ms | After ms | Speedup |
|---|---:|---:|---:|
| Arithmetic (1M additions) | 10.3404 | 9.0839 | 1.138x |
| Nested loops | 2.8671 | 2.6197 | 1.094x |
| Function calls | 5.7204 | 5.5055 | 1.039x |
| Recursion | 5.3721 | 5.4521 | 0.985x |
| Local access | 2.5681 | 2.1907 | 1.172x |
| Global access | 7.8214 | 4.9997 | 1.564x |
| Collections | 2.0550 | 2.0109 | 1.022x |
| String concatenation | 3.1237 | 3.2101 | 0.973x |
| Conditionals | 8.9753 | 8.4977 | 1.056x |
| Retained allocations | 18.8605 | 19.7350 | 0.956x |
| GC churn | 19.3059 | 19.9714 | 0.967x |
| Sorting | 6.2996 | 6.1826 | 1.019x |
| Standard-library math | 6.4966 | 6.3292 | 1.026x |
| Module loading | 0.0595 | 0.0594 | 1.002x |
| Local reads | 1.1489 | 0.9753 | 1.178x |
| Global reads | 4.5524 | 3.7678 | 1.208x |
| Local writes | 1.0992 | 0.8963 | 1.226x |
| Global writes | 2.9436 | 2.1325 | 1.380x |
| Function global reads | 1.4612 | 1.2976 | 1.126x |
| Nested-function global reads | 3.0362 | 2.9500 | 1.029x |
| Shadowed local/global | 1.0273 | 0.8662 | 1.186x |
| Dynamic global creation | 0.0014 | 0.0015 | 0.933x |
| Module-level global access | 2.8895 | 2.0566 | 1.405x |

The first full post-change capture had apparent 3–5% regressions in allocation
and GC-churn cases, plus a small string shift. Repeating those workloads gave
18.363 ms allocations, 19.333 ms GC churn, and 3.148 ms string concatenation,
versus before values of 18.861 ms, 19.306 ms, and 3.124 ms. These repeats do
not show a consistent allocation or string regression; the GC case is
effectively flat. Dynamic global creation is around 1–2 microseconds and is
below the resolution needed for a meaningful percentage comparison.

Across all 23 workloads, the Saynaa-only VM-time geometric-mean speedup is
**1.107x** (about 9.7% lower time); for the original 14 it is **1.064x** (about
6.0% lower time). On the original 14, the Saynaa/Lua inner-time geomean moved
from 2.366x to 2.255x. The added cases are intentionally global-heavy, so the
23-case Saynaa/Lua ratio is not directly comparable to the original 14-case
ratio.

The all-case process-wall geomean changed by only 1.003x, and the CPU-time
geomean by 1.018x. This is consistent with the changes targeting VM execution
and shows why startup/process wall time is not used to claim the runtime
speedup.

## Memory and profiling

Median per-case Saynaa peak RSS across the 23 workloads was 12,080 KiB before
and 12,088 KiB after (an 8 KiB difference). Retained allocations were 25,740
KiB and 25,776 KiB; GC churn was 18,600 KiB and 18,608 KiB. These high-water
RSS measurements are process memory, not language-heap allocation totals.
They show no meaningful memory change from these fast paths.

The original gprof profiles remain the available allocation/GC evidence:
the 200K churn run recorded 10 collections and 201,675 `freeObject()` calls,
but the short profile could not attribute reliable collection time. This
change adds no per-type allocation counters and makes no GC-performance claim.

## Files changed

* `src/shared/saynaa_value.c`, `src/shared/saynaa_value.h`: cached global-store helper.
* `src/runtime/saynaa_vm.c`: use cached stores and add range iteration fast path.
* `src/runtime/saynaa_core.c`, `src/builtins/saynaa_built_functions.c`: use the
  same cached setter for module attributes and `define()`.
* `test/benchmark/cross_language.py`, `test/benchmark/README.md`: nine added
  global cases and separate before/after reproduction instructions.
* `test/language/globals/cached_store.sa`: assignment, shadowing, late global,
  deletion, and recreation checks.
* `test/language/range/vm_range_fast_path.sa`: ascending, descending,
  fractional, and empty range checks.
* `docs/performance/PERFORMANCE_GAP_ANALYSIS.md`: implementation summary.
* `docs/performance/PERFORMANCE_OPTIMIZATION_REPORT.md`: this report.

The original `docs/performance/benchmark_results.json` and all original
profiling reports are preserved.

## Correctness validation

* Release language suite: **98 passed, 0 failed, 1 skipped**.
* Debug language suite: **98 passed, 0 failed, 1 skipped**.
* Release and debug C-level internal suites: all four test programs passed,
  including bytecode validation, public API, fatal-boundary, and REPL
  regressions.
* Switch-dispatch release language suite: **98 passed, 0 failed, 1 skipped**.
* The expanded cross-language runner completed all 23 cases with expected
  result assertions enabled for Saynaa, Lua, and Python.
* `git diff --check`, JSON parsing, and Python bytecode compilation passed.

## Dispatch, limitations, and next work

Computed-goto dispatch remains enabled by default. In the expanded 23-case
control, the runner alternated computed-goto/switch execution order between
cases; switch had the lower median in 18/23, while the
computed-goto/switch geometric-mean time ratio was 0.824 (computed goto was
about 1.21x faster geometrically). The original 14-case control also favored
switch medians. The conflicting case wins and geomean imply workload-sensitive
tradeoffs; this noisy, non-isolated host run does not justify changing the
default or bytecode format. The full control samples are in
`benchmark_dispatch_comparison.json`.

This is a focused first implementation, not completion of every roadmap item.
The global read path still uses name resolution (with its existing hot-name
cache), and some C-string global setters still use the linear scan. Stable
direct slots or per-opcode caches need a separate design for deletes,
redefinitions, imports, and dynamic globals. Numeric arithmetic already had
VM fast paths; only range iteration changed here. No GC policy or string
builder was implemented: RSS alone does not establish an allocation strategy,
and mutating strings in place would violate aliasing/immutability semantics.

Recommended next steps:

1. Measure read-path lookup counts and evaluate per-opcode global caches or
   compiler-resolved slots with explicit invalidation for deletion/rebinding.
2. Add allocation-by-type and GC pause counters, then target churn only if a
   repeatable time cost is demonstrated.
3. Design a non-observable string-builder path for proven append patterns;
   do not mutate shared immutable strings.
4. Re-run randomized computed-goto/switch comparisons on an isolated host
   before changing dispatch defaults.

## Reproduction

Build and run the paired suite with the same toolchain and machine:

```bash
make MODE=RELEASE
python3 test/benchmark/cross_language.py --warmup 2 --iterations 7 \
  --json-out docs/performance/benchmark_results_after.json
```

For a true before/after pair, run the same command against the pre-change
revision with output directed to `benchmark_results_before.json`. Do not use
the default output path for the original investigation JSON.
