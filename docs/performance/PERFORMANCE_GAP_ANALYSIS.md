# Saynaa Performance Gap Analysis

**Investigation baseline.** The source analysis and original 14-workload results below describe the pre-optimization implementation and remain unchanged. Runtime optimization work and the expanded before/after comparison are documented in [PERFORMANCE_OPTIMIZATION_REPORT.md](PERFORMANCE_OPTIMIZATION_REPORT.md).

## Executive summary

The preliminary figures (Lua 4.57 s, Python 3.50 s, Saynaa 6.43 s) cannot be reproduced or attributed because the source programs, commands, Saynaa build mode, and timing boundaries were not supplied. In a new release-mode, 14-workload suite with checked results, Saynaa was **slower than Lua in 12/14 cases** (geometric-mean Saynaa/Lua inner-time ratio 2.40x), but **faster than Python in 10/14** (geometric-mean ratio 0.84x). Therefore, “Saynaa is slower than Python” is not a general result on this machine or workload set.

The clearest Saynaa-specific cost is **repeated global-name resolution**. The same 250,000-iteration accumulation took 2.58 ms with local state and 7.71 ms with global state (3.0x). A gprof profile of a 5-million-iteration global loop recorded 40.0 million `moduleGetStringAt()` calls, 5.0 million `moduleGetGlobalIndexByName()` calls, and 5.0 million `moduleGetGlobalIndex()` calls. The compiler emits name-based global opcodes even though the VM also has direct indexed-global opcodes.

The broader gap to Lua is the cost of executing Saynaa bytecode: a stack VM performs one dispatch per opcode, range iteration goes through generic `varIterate()`, and numeric values are repeatedly decoded/encoded around arithmetic. The gprof local-loop profile put 81.8% of its sampled time in the monolithic `vmRunFiber()` dispatch routine; it counted about 15 million double decodes and 15 million encodes for 5 million loop iterations. Lua's register-oriented VM and numeric-loop instructions avoid much of that work. A separate C-switch build was faster than the default computed-goto build in 13/14 medians, so computed-goto dispatch is **not** demonstrated to be Saynaa's performance solution.

Allocation-heavy work is a distinct cost center: 200,000 short-lived lists took 19.0 ms in Saynaa, versus 11.6 ms in Lua and 13.8 ms in Python. The profile recorded 10 collections and 201,675 `freeObject()` calls. String concatenation is a particularly weak operation: this 2,000-append case took 3.14 ms in Saynaa, versus 0.314 ms in Lua and 0.061 ms in Python.

## Architecture verified in source

| Stage | Implementation and evidence |
|---|---|
| CLI and execution path | CLI initializes a VM and calls `RunFile`; `RunFileWithModule()` loads source, calls `compile()`, prepares a fiber, then runs `vmRunFiber()`. The CLI `-b` path compiles and serializes bytecode; bytecode execution deserializes a module before running it. See `src/saynaa/saynaa.c:48-112, 192-244`, `src/compiler/saynaa_public.c:579-668`, `src/runtime/saynaa_import.c:142-176`, and `src/shared/saynaa_bytecode.c:467-490, 1010`. |
| Lexer, parser, compiler | `lexToken()` feeds a Pratt-style parser and bytecode emitter in a one-pass compiler; there is no intermediate AST pipeline. Constant-folding exists for supported binary constants. See `src/compiler/saynaa_compiler.h:16-20`, `src/compiler/saynaa_compiler.c:1103, 2245, 4260`. |
| Bytecode and VM | The VM is stack-based, with `Var*` stack slots, call frames, and fibers. GCC/Clang builds default to computed-goto dispatch; a C `switch` path is available. See `src/runtime/saynaa_vm.c:1466-1632`, `src/runtime/saynaa_vm.c:1090-1147`, and `src/shared/saynaa_opcodes.h`. |
| Values and numeric operations | Release builds use a 64-bit NaN-tagged `Var`; numbers, 32-bit tagged integers, booleans, nulls, and heap pointers share that representation. Numeric VM fast paths still call `AS_NUM`/`varToDouble` and produce `VAR_NUM` values. See `src/shared/saynaa_internal.h:99`, `src/shared/saynaa_value.h:31-161`, `src/runtime/saynaa_vm.c:1450, 3045-3065`. |
| Scope and variables | Locals compile to direct frame-relative `PUSH_LOCAL_0..N` slots. Global reads/writes commonly compile to `PUSH_GLOBAL_NAME`/`STORE_GLOBAL_NAME`; the VM extracts the string constant, resolves the global, and accesses the globals array. `Context` has a global-name map and a single last-name lookup cache. See `src/compiler/saynaa_compiler.c:1619, 1835-1905`, `src/runtime/saynaa_vm.c:1748-1825`, and `src/shared/saynaa_value.h:326-346`. |
| Functions | Script calls push/reuse VM call frames; tail calls have a reuse path. The public/native `vmCallMethod()` path creates a fiber, so it is more expensive than an ordinary in-bytecode call. Method and attribute opcode sites already have inline caches. See `src/runtime/saynaa_vm.c:633-698, 1090-1147, 2165-2176, 2787-2912`. |
| Collections and strings | Lists use resizable contiguous `VarBuffer`s. Maps use open addressing with linear probing and also keep insertion-order keys; string keys have a specialized probe. String `+` calls `stringJoin()`, which constructs a new string. See `src/shared/saynaa_value.h:285-320`, `src/shared/saynaa_value.c:1178, 1346-1450, 1517-1588`, and `src/runtime/saynaa_core.c:695, 1599-1837`. |
| Memory management | VM allocation is tracked through `vmRealloc()`. Growth past the threshold triggers a stop-the-world mark/sweep; initial threshold is 10 MiB and the next threshold uses a 75% fill factor. See `src/runtime/saynaa_vm.c:305-329, 376-498` and `src/shared/saynaa_internal.h:141-149`. |
| Native functions, imports, errors | Built-ins and standard/optional modules are implemented in C. Imports check module/path caches, resolve paths/searchers, then load bytecode or compile source. Exceptions are handled by VM unwind state and try frames; this is not on the successful arithmetic path. See `src/builtins/`, `src/runtime/saynaa_vm.c:705-960`, `src/runtime/saynaa_import.c:142-176`, and `src/runtime/saynaa_exceptions.c`. |
| JIT/native execution | No JIT or script-to-native-code path was found. Native extensions and built-ins are host C functions; ordinary Saynaa code executes as VM bytecode. |

## Benchmark methodology

The reproducible runner is [`test/benchmark/cross_language.py`](../../test/benchmark/cross_language.py). It generates temporary scripts for arithmetic, nested loops, function calls, recursion, local/global access, list/map work, strings, branches, retained allocations, allocation churn, sorting, math-library calls, module imports, and startup. Every generated workload asserts the same expected result. The local/global pair uses the same 250,000-iteration sum; allocation cases retain 150,000 two-element lists or churn 200,000 short-lived lists.

Measured versions: Saynaa **1.0.2**, Lua **5.4.6**, Python **3.12.3**. Saynaa was built with `make MODE=RELEASE` (GCC `-O3 -march=native -flto=auto -DNDEBUG`, computed goto enabled). Runs used 2 warm-ups and 7 measured iterations. The Saynaa timing reported by `-m` is VM execution time; Python and Lua scripts report body time using `perf_counter()` and `os.clock()`. Separate process wall time, child user/system CPU, and peak RSS are recorded through POSIX `wait4`. Saynaa source end-to-end and bytecode-run wall times are also recorded. The compile-only number is the `saynaa -b` **command wall time**, including process/VM initialization and bytecode writing; it is not a pure compiler timer.

The host is Linux x86_64 on an AMD EPYC 9V74, with 2 CPUs available to this process. CPU utilization was generally 91–99%, so these are CPU-bound runs. This was not an isolated machine; medians and ranges are more useful than interpreting small differences. The runner's raw samples, per-run CPU/RSS, versions, and configuration are in [`benchmark_results.json`](benchmark_results.json).

## Benchmark results

Values below are internal workload medians in milliseconds, shown as `median (min-max)`. The results are not whole-program speed ratios: startup is excluded from these columns, and `stdlib_math` includes Saynaa's runtime `import math` while Python imports `math` before its body timer.

| Workload | Saynaa VM ms | Lua body ms | Python body ms |
|---|---:|---:|---:|
| Arithmetic (1M additions) | 10.391 (10.151-10.649) | 3.856 (3.839-4.339) | 29.374 (27.771-31.227) |
| Nested loops (250K inner iterations) | 2.861 (2.833-2.914) | 0.960 (0.959-1.019) | 5.568 (5.410-6.023) |
| Function calls (200K) | 5.917 (5.678-6.534) | 3.317 (3.249-3.393) | 8.819 (8.647-9.139) |
| Recursive Fibonacci (fib 24) | 5.324 (5.262-5.500) | 2.362 (2.328-2.385) | 5.438 (5.318-5.594) |
| Local access (250K sums) | 2.580 (2.534-2.628) | 0.965 (0.898-0.983) | 7.106 (6.799-7.366) |
| Global access (same 250K sums) | 7.710 (7.639-8.197) | 2.646 (2.569-3.001) | 10.255 (9.752-11.095) |
| Collections (15K list/map operations) | 2.042 (1.983-2.175) | 0.823 (0.795-0.850) | 2.362 (2.342-2.445) |
| String concatenation (2K appends) | 3.137 (3.064-3.300) | 0.314 (0.312-0.318) | 0.061 (0.060-0.063) |
| Conditionals (300K branches) | 9.076 (8.672-9.310) | 2.863 (2.842-2.929) | 13.010 (12.939-13.567) |
| Retained list allocations (150K) | 18.549 (18.399-18.672) | 19.643 (19.508-19.858) | 28.250 (28.113-29.144) |
| Short-lived list churn (200K) | 19.014 (18.997-19.676) | 11.629 (11.467-12.307) | 13.802 (13.599-14.010) |
| Bubble sort (400 elements) | 6.314 (6.234-6.580) | 2.250 (2.231-2.405) | 4.963 (4.875-5.254) |
| Math library (100K square roots) | 6.425 (6.377-6.471) | 2.419 (2.320-2.561) | 4.454 (4.372-4.620) |
| Three-module import | 0.060 (0.059-0.082) | 0.065 (0.062-0.109) | 1.158 (1.088-1.231) |

**Startup and process costs:** `--version` process medians were Saynaa 2.260 ms, Lua 1.769 ms, and Python 2.773 ms. Empty-program process medians were Saynaa 2.703 ms, Lua 1.755 ms, and Python 10.556 ms. The latter includes minimal runtime/VM initialization, not just executable startup. Saynaa compile-to-bytecode command medians ranged from 2.82 to 3.05 ms across these small scripts; most of that wall time is process setup, so this is not evidence that compilation itself takes 3 ms.

**Memory and CPU:** Most non-allocation workloads peaked at 11.5–11.8 MiB for all three runtimes. Retained-list allocation peaked at 25.1 MiB for Saynaa, 22.5 MiB for Lua, and 31.1 MiB for Python; transient churn peaked at 18.2, 11.7, and 11.7 MiB, respectively. CPU utilization was close to one full available CPU. RSS is process high-water memory, not the language heap alone.

### Profiling evidence

`perf`, Valgrind, and Callgrind were unavailable; the kernel also exposes `perf_event_paranoid=2`. A separate `-pg -O2` gprof build was used. Full profiles are saved under [`profiling/`](profiling/). Gprof's 10 ms sampling period makes percentages coarse for these short runs; call counts are more reliable than its time shares.

| Profiled workload | Direct evidence |
|---|---|
| 5M local range iterations | `vmRunFiber()` accounted for 81.8% of sampled time; `utilDoubleFromBits()` and `varIterate()` each accounted for 9.1%. The profile counted 15.0M double decodes and 15.0M double encodes. |
| 5M global range iterations | `moduleGetStringAt()` accounted for 33.3% of samples (40,011,830 calls); `varIterate()` 25.0% (5,000,001 calls); `moduleGetGlobalIndex()` and `moduleGetGlobalIndexByName()` each had about 5M calls. |
| 200K transient list allocations | Gprof counted 10 `vmCollectGarbage()` calls and 201,675 `freeObject()` calls. The run was too short to accumulate a 10 ms sample, so this is evidence of collection frequency and reclamation work, not a measured percentage of total time. |

## Ranked bottlenecks and root causes

1. **Global reads/writes repeatedly resolve names.** `emitPushValue()` emits `PUSH_GLOBAL_NAME`; the VM loads the string constant and calls `moduleGetGlobalIndexByName()`. Stores use `STORE_GLOBAL_NAME` and `moduleSetGlobal()`, which calls the linear `moduleGetGlobalIndex()`. The VM has direct indexed global opcodes, but these paths are not used by the normal name emitter. The controlled global loop is 3.0x slower than the local loop, and the gprof call counts show the lookup path scaling with loop iterations. This is the best-supported actionable hotspot.
2. **Per-opcode execution and generic loop/numeric handling.** `vmRunFiber()` is the interpreter's hot dispatch loop. `ITER` calls `varIterate()` on every iteration; arithmetic inspects tags, decodes doubles, computes, then encodes the result. The local arithmetic and branch cases are about 2.7–3.2x slower than Lua, although Saynaa beats Python on these same tests. This is runtime work, not front-end compilation.
3. **Allocation churn and stop-the-world GC.** Each new list and its backing buffer use VM allocation wrappers. The 200K churn case triggers 10 full mark/sweep collections. Saynaa is 1.64x slower than Lua on this case, and its peak RSS is higher than Lua/Python. In contrast, the retained allocation case is marginally faster than Lua, so the evidence points to churn/collection behavior rather than all object allocation being intrinsically slow.
4. **String concatenation allocates on each `+`.** `varAdd()` routes string addition to `stringJoin()`, which returns a new string. The 2K append loop is about 10x slower than Lua and 52x slower than Python. This is a severe but operation-specific gap; it is not the cause of arithmetic-loop performance.
5. **Function and collection operations are secondary gaps to Lua.** Script calls push call frames; local call benchmark is 1.78x Lua. Mixed list/map work is 2.48x Lua. The measurements do not support claiming hash lookup or C/native-call boundaries dominate ordinary arithmetic loops.

Compiler/startup, modules, and exceptions are not the main explanation for sustained workloads: Saynaa's VM timing excludes compilation; a three-module import takes about 0.06 ms of measured body time; and exception machinery is exercised only on error/control-unwind paths in these successful benchmarks. Short one-shot programs can still be dominated by process startup and source/bytecode loading.

## Lua and Python implementation comparison

The benchmarked external versions are PUC-Rio Lua 5.4.6 and CPython 3.12.3. This comparison uses their publicly documented implementation architecture; their source was not built with the same profiler in this environment.

* **Lua 5.4** uses a register/slot-oriented bytecode VM, including dedicated numeric-loop instructions (`FORPREP`/`FORLOOP`), and a hybrid array/hash table. That avoids Saynaa's repeated operand-stack traffic and generic range dispatch for the common numeric loop. Lua tables also make sequential integer keys a natural fast path. See [Lua 5.4 VM source](https://www.lua.org/source/5.4/lvm.c.html), [table implementation](https://www.lua.org/source/5.4/ltable.c.html), and [manual](https://www.lua.org/manual/5.4/).
* **CPython 3.12** is also bytecode interpreted and object-oriented, with a value stack and per-object type/reference-count overhead. Its adaptive interpreter specializes hot bytecodes, and global/dictionary access has optimized paths. That does not make it universally faster: Saynaa won 10/14 cases here, including explicit arithmetic loops, branches, locals, collections, and imports. CPython's repeated string append was exceptionally efficient for this specific workload. See CPython 3.12.3 [`ceval.c`](https://github.com/python/cpython/blob/v3.12.3/Python/ceval.c) and [`dictobject.c`](https://github.com/python/cpython/blob/v3.12.3/Objects/dictobject.c).
* **Saynaa already uses two Lua-like techniques:** compact NaN-tagged values and computed-goto dispatch. The measured evidence says these alone are insufficient. Its name-based globals, generic range iteration, stack bytecode, numeric decode/encode path, and allocation-triggered whole-heap sweep are the stronger differences in the observed hot paths.

### Dispatch control experiment

The default computed-goto executable was compared with a release executable built from the same source and flags with `COMPUTED_GOTO=disable`. The switch build had a lower median in 13/14 cases; its medians ranged from 1.3% to 19.0% faster (the string case was 1.9% slower). This does **not** prove that switch dispatch is intrinsically superior—the builds were not run on a dedicated, randomized benchmark host—but it does rule out treating computed goto as an established win or the primary optimization target. Per-case results are in the raw JSON.

## Prioritized optimization roadmap

All benefits below are estimates unless explicitly tied to a measured ratio. Keep semantics and compatibility tests in place; benchmark release builds with identical outputs and record both VM time and end-to-end latency.

| Priority | Candidate | Complexity / expected benefit | Risks and success measurement |
|---|---|---|---|
| **1 — Critical** | Emit direct global-slot opcodes when binding is stable; otherwise add opcode-site global inline caches and remove repeated name-to-index work. Avoid linear name scans on stores. | Medium-high. The measured local/global ratio is 3.0x; global-heavy workloads could plausibly improve 1.5–3x, but not all of that difference is guaranteed recoverable. | Must preserve forward references, dynamic definitions, imports, and global mutation semantics. Re-run paired local/global and module/import tests; count global lookup calls per executed access. |
| **1 — Critical** | Specialize numeric range iteration and common arithmetic; reduce stack pushes/pops and repeated number decode/encode. Start with guarded fast paths that fall back to existing generic operations. | High. Profiles identify `vmRunFiber`, `varIterate`, and conversions in the hot path. Target 1.5–2x on numeric/branch loops as a hypothesis, not a measured forecast. | Preserve overflow, integer/float promotion, iterator mutation, and error behavior. Measure identical numeric results and compare bytecodes/instruction counts plus wall time. |
| **2 — High** | Reduce per-call frame/setup cost for local closures and recursion; preserve/extend safe tail-call reuse. | Medium. Calls were 1.78x Lua; recursion was close to Python but 2.25x Lua. | Closures, exceptions, fibers, and `finally` unwinding constrain frame reuse. Measure call-only and recursive workloads, stack depth, and exception regressions. |
| **2 — High** | Reduce allocation churn and collection cost; evaluate object/buffer pooling and a generational or nursery collector only after allocation counters and GC pause timing exist. | High. The churn workload runs 10 collections and is 1.64x Lua; retained allocation is already competitive with Lua. | Rooting and memory safety are critical; pooling can retain memory, and generational barriers are complex. Record bytes allocated, objects reclaimed, GC count/pause time, and peak RSS. |
| **2 — High** | Optimize map/list hot paths, especially integer-key maps and list mutation, while retaining insertion order. | Medium. The mixed collection workload is 2.48x Lua but close to Python. | Hash collisions, key equality, and ordering semantics. Track lookup probes, resize counts, and the existing collection benchmark. |
| **3 — Medium** | Add a string builder/buffer path for repeated concatenation (without changing immutable string semantics). | Medium. This case is 10x Lua and 52x Python, but its absolute time is about 3 ms. | Builder escape/finalization and Unicode behavior. Benchmark repeated append, interpolation, join, and allocation count. |
| **3 — Medium** | Reduce short-program startup and expose pure compile timing separately from CLI startup/serialization. | Low-medium. Empty-program process wall is 2.70 ms; current compile command wall is about 2.94 ms including bootstrap. | Avoid hiding useful validation or module initialization. Measure `--version`, empty VM, compile-only, bytecode load, and execution as distinct phases. |
| **4 — Advanced** | Evaluate register-style bytecode lowering, superinstructions/fusion, and per-site specialization; consider JIT only if stable hot loops remain dominant after the above. | High to very high. Lua's VM architecture provides a concrete comparison, but this is a larger redesign and expected gains are not established by this investigation. | Bytecode compatibility, debugging, exceptions, portability, and maintenance. Prototype behind an internal mode and require broad benchmark and conformance wins before adoption. |

**Targets to use in follow-up work:** first make global access approach local access, then bring numeric loop and branch workloads within 1.5x of Lua without regressing Python wins. A 1.5–3x improvement in targeted global/range/GC-heavy workloads is a plausible engineering goal; a broad 1.2–2x whole-program gain is only an estimate. A register VM or JIT could improve selected hot workloads further, but this evidence does not justify promising a universal Lua/Python lead.

## Direct answers

1. **Single biggest reason:** for Saynaa's measured slow paths, runtime work per bytecode—especially name-based global resolution—is the strongest evidence. A global loop is 3.0x its local equivalent, and gprof directly observes tens of millions of name-resolution helper calls. This explains a real part of the Lua gap. It does **not** support the premise that Saynaa is generally slower than Python.
2. **Optimize first:** (a) global name-to-slot resolution, (b) VM range/numeric instruction execution and value conversions, and (c) allocation churn/GC. Add string building as the next focused fix because its relative gap is large.
3. **Realistic improvement:** estimate 1.5–3x on affected global/range/allocation-heavy programs, with perhaps 1.2–2x broad improvement after multiple changes; these are roadmap estimates, not measured promises.
4. **Can Saynaa beat Lua/Python?** Yes: it already beats Python in 10/14 measured cases, including explicit loops and local access. It beats Lua in retained allocation and module import here, but Lua is faster in 12/14 overall; beating Lua broadly will require measurable runtime/bytecode changes.
5. **Highest-impact architecture changes:** compile stable globals to direct slots (with a correct dynamic fallback), specialize/fuse numeric range and arithmetic bytecodes to cut dispatch and conversion overhead, and only then consider a register-oriented execution format. For memory-heavy workloads, instrument and reduce full-heap collection frequency before choosing a collector redesign.

## Implementation and optimization follow-up

The first implementation pass added two guarded runtime fast paths without changing bytecode format or language semantics:

* `STORE_GLOBAL_NAME` now resolves its existing `String` through the module's cached global-name map instead of rescanning every global name. Module attribute assignment and the `define()` builtin use the same path. Dynamic creation, deletion invalidation, name shadowing, and undefined-name fallback remain name-based.
* `ITER` handles `Range` values directly in the VM, retaining `varIterate()` for strings, lists, maps, and user-defined iterables. The fast path mirrors the existing ascending, descending, fractional, and empty-range rules.

The runner now includes nine focused global-resolution workloads. Against the 23-workload pre-change capture, Saynaa's before/after inner-time geometric-mean speedup was **1.107x** (original 14 cases alone: **1.064x**). The global loop changed from 7.821 ms to 5.000 ms (**1.564x**); the local counterpart changed from 2.568 ms to 2.191 ms. The global/local ratio fell from 3.05x to 2.28x. Arithmetic and nested-loop medians improved 12.2% and 8.6%, respectively. Median per-case peak RSS increased by 8 KiB across the suite, with no meaningful change in the allocation cases on repeat.

These are runtime improvements, not a startup or compiler speedup. Computed-goto dispatch remains the default: an expanded 23-workload control after these changes favored switch medians in 18 cases, but computed goto had a 0.824 geometric-mean time ratio to switch. The earlier 14-case control also favored switch medians, so dispatch results remain workload-sensitive and the lower geomean does not justify changing the default without isolated follow-up. No GC policy or string representation change was made; those require separate evidence and designs that preserve immutable-string and memory-safety semantics. The full implementation details, per-workload table, raw results, repeat measurements, tests, and remaining work are in [PERFORMANCE_OPTIMIZATION_REPORT.md](PERFORMANCE_OPTIMIZATION_REPORT.md).

## Reproduction and artifacts

From the repository root, build release Saynaa and run:

```bash
make MODE=RELEASE
python3 test/benchmark/cross_language.py --warmup 2 --iterations 7 \
  --json-out docs/performance/benchmark_results_after.json
```

The JSON includes all samples and per-run wall/CPU/RSS data. Keep the original `benchmark_results.json` unchanged. The gprof text reports under `profiling/` were produced with an isolated `-pg -O2` build, not the release executable. No production code was changed during the initial investigation.
