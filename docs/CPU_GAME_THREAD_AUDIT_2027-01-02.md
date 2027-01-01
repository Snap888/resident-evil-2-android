# CPU / game-thread audit — 2027-01-02

## Scope and evidence

Audited branch: `launcher_2`.

Runtime captures:
- `re2-log-20270102-013605.txt`
- `re2-log-20270102-013322.txt`

The captures use the same Android device class and game configuration, but they are not controlled benchmark runs. Treat them as diagnostic evidence, not a statistically controlled before/after comparison.

## Findings from the captures

### 1. The long-frame work is on CPU, outside Present

The `[spike]` records contain examples such as:
- frame 2078: frame interval 199.3 ms, Present wall 0.2 ms, Present-thread CPU 150.7 ms;
- frame 2082: frame interval 75.9 ms, Present wall 0.1 ms, Present-thread CPU 73.0 ms;
- frame 2224: frame interval 58.9 ms, Present wall 0.0 ms, Present-thread CPU 57.6 ms;
- frame 2460: frame interval 95.2 ms, Present wall 0.1 ms, Present-thread CPU 70.4 ms.

These samples indicate active work between Present calls. They do not identify which guest function consumed the time. The unusually large multi-second spikes in the logs should not be treated as ordinary gameplay frames without checking pause/resume and capture boundaries.

### 2. Four guest worker threads are consistently busy

The `[thread-cpu]` snapshots repeatedly show four Linux TIDs named `g_41ea2020` among the top CPU consumers, with additional guest and DXVK shader/compiler threads. This is consistent with multiple guest threads created from the same guest start routine. The snapshots establish aggregate thread CPU consumption, not function-level hotspots.

### 3. Lazy JIT compilation is not the leading cause in these captures

Both logs report:
- `cached=75619` at JIT initialization;
- no `[jit-profile]` slow compile records;
- no runtime `[jit] compiled` records in the captured text.

This does not prove that every instruction is cached, but it gives no evidence that synchronous Cranelift compilation explains the observed recurring frame spikes in these runs. Do not increase JIT parallelism or change the compile gate based on these logs.

### 4. Resource creation is a secondary source of CPU work and spikes

The `[resource-phase]` aggregates show windows with substantial cumulative native CPU time, including:
- CreateTexture2D: 383.00 ms across one 150-frame window;
- CreateBuffer: 77.59 ms across another 150-frame window;
- several further windows with tens of milliseconds in each resource-creation category.

These are aggregate costs across the window, not single-call latency. The `[buffer-slow]` and `[buffer-latency]` records show occasional individual CreateBuffer calls above 2 ms, with a maximum sampled CPU duration of 18.412 ms in the 01:36:05 capture. Resource creation deserves a separate follow-up, but it is not a reason to introduce an unsafe buffer-object reuse cache.

### 5. Native COM dispatch has avoidable repeated address classification

Before this change, `w64_native_call_fast_r()` called `w64_native_code(fn)` on every fast COM call. `w64_native_code()` first scanned all mapped guest PE modules and then linearly scanned the published ELF executable-range list. The per-thread method-kind cache was checked only after this work.

The fast path now:
- checks a thread-local last-hit immutable ELF executable range first;
- only scans PE modules and ELF ranges on a range-cache miss;
- still refreshes the ELF range snapshot on misses, preserving support for libraries loaded later;
- keeps the existing per-thread COM method-kind cache and ABI call path unchanged.

Guest PE module lookup now similarly caches the last successful fixed-address module per thread. PE images are fixed mappings for the process lifetime, so a cached range remains valid; transitions to another module still use the full fallback scan.

These are targeted dispatch-path optimizations. They do not change guest instructions, COM calling conventions, thread synchronization, or GPU resource lifetime.

## Source-path review

### Android entry thread — `android/native/android_main.c:game_thread`

This function only loads the guest executable, logs the PAK-cache policy, enters `w64_run_entry()`, and shuts down. It is not the engine's simulation/game loop. Rewriting this wrapper would not optimize the four busy guest worker threads.

### Guest dispatch — `runtime/src/core.c:dispatch`

The dispatch order is:
1. HLE sentinel dispatch;
2. native ELF/COM dispatch;
3. pre-lifted host function lookup;
4. import-thunk indirection;
5. Lazy JIT fallback;
6. fatal unknown-target handling.

The order is semantically important. The change deliberately preserves it.

### Guest module lookup — `runtime/src/modules.c:w64_module_by_va`

The old lookup linearly scanned every loaded PE image on every query. A per-thread last-module range cache now handles repeated lookups into the same image in constant time, with the original scan as fallback.

### Native COM dispatch — `runtime/src/native_call.c:w64_native_call_fast_r`

The method-kind cache already avoided repeated method classification, but the native-image membership check occurred before it. The new thread-local ELF range cache removes the repeated range scan for steady-state calls into the same native image.

### Lazy JIT — `jit/src/lib.rs:JitEngine::find_or_compile`

A cold function miss still decodes and compiles synchronously on the calling guest thread. The compile stripe prevents duplicate compilation of the same function; the optional global compile gate can serialize unrelated misses. Since the supplied captures show a large warm cache and no slow JIT-profile records, this path should remain unchanged until a capture with `RE2_JIT_PROFILE=1` demonstrates compile misses on the frame-critical thread.

### Guest worker lifecycle — `runtime/src/k32_sync.c:thread_main`

The Win32 `CreateThread` compatibility path creates one native pthread per guest thread, attaches a guest CPU/TEB/TLS state, runs the guest start routine, executes FLS callbacks, and detaches. These are long-lived guest threads, not one pthread per frame. The four hot `g_41ea2020` threads are therefore likely doing actual guest work. Changing their priority, affinity, or scheduling policy without call-stack evidence could reduce throughput or break engine synchronization.

The separate `SubmitThreadpoolWork_` compatibility path currently creates a pthread per submitted work item. The supplied logs do not establish that this API is a hot path, so it is not replaced with a fixed worker pool in this change: doing so would alter Windows threadpool concurrency, TLS/FLS lifetime, and callback scheduling semantics without evidence that it affects these captures.

## Why this is not a wholesale rewrite of the game loop

The guest simulation and worker routines are compiled from the game executable. Their instruction bodies are not available as source in this repository. The accessible host-side code can be optimized safely, but a replacement scheduler or rewritten game loop would need to preserve:
- Win64 guest thread and TLS semantics;
- engine job dependencies and wake-up order;
- suspend/resume and GC stop-the-world behavior;
- callback reentrancy and exception unwinding;
- DXVK COM ABI and resource lifetime.

Changing those contracts speculatively risks deadlocks, data races, corrupted guest state, or nondeterministic rendering.

## Validation plan

1. Build the Lazy JIT APK and verify the new native/runtime files compile.
2. Run the same route with Full diagnostics disabled for performance measurement.
3. Repeat with Full diagnostics enabled only for attribution.
4. Compare frame p50/p95/p99, long-frame count, `between_present_cpu_ms`, and CPU per guest TID.
5. For function attribution, capture an Android Perfetto trace with thread scheduling and sampled native call stacks. Existing `[thread-cpu]` snapshots alone cannot identify guest function hotspots.
6. Keep resolution, Balanced preset, driver, route, and thermal state fixed. Do not infer performance gains from different scenes or different cache-warm states.

## Changes made

- `runtime/src/native_call.c`: per-thread cache of the last matching native ELF executable range.
- `runtime/src/modules.c`: per-thread cache of the last matching guest PE module range.

No thread priority, CPU affinity, worker count, guest ABI, JIT semantics, or resource-cache policy was changed.
