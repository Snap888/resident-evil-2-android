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

## Follow-up captures — 2027-01-02 02:00

Additional captures:
- `re2-log-20270102-020251.txt`: DXVK 1.9.2, MAILBOX, 1280x564, Balanced.
- `re2-log-20270102-020009.txt`: DXVK 2.6.9, MAILBOX, 1280x564, Balanced.

The captures are not a controlled A/B run (backend and scene/cache state differ), but they show the same CPU-side pattern:
- Frame windows start near 16.7–18 ms, then several windows rise into roughly 25–39 ms average frame time.
- In the heavier windows, `between_present_cpu_ms` rises into roughly 15–27 ms average, with p95 values around 34–45 ms. `present_call_cpu_ms` remains mostly below 0.5 ms.
- Therefore the long frame is not primarily the DXGI Present call. The CPU is spending the time before Present.
- `[thread-cpu]` repeatedly lists four or more `g_41ea2020` guest workers among the highest CPU consumers. This still does not identify their guest function-level work.
- `[jit-profile]` remains absent; these logs do not justify changing Lazy JIT compilation or its compile gate.
- Resource phases are intermittent contributors. CreateBuffer samples occasionally reach double-digit milliseconds; this does not establish that reusing arbitrary D3D buffers would be safe.
- `[native-fast-cpu]` reports very large REG4/REG8 call volumes. These measurements were enabled indirectly because Full diagnostics set `HP_D3D11_PROFILE=1`.

### Diagnostic self-overhead removed from the hot COM path

The previous native fast-call profiler performed a shared atomic increment on every REG4/REG8 COM call and sampled function time using two thread-CPU clock reads per 64 calls. With millions of calls across guest workers, this instrumentation itself contended on shared cache lines and distorted the CPU measurements.

Changes:
- Per-thread counters and sample accumulators replace shared per-call atomics and the global reporting lock.
- The profiler enable flag is cached in TLS after its first lookup.
- Native fast-call sampling now uses a separate `HP_NATIVE_FAST_PROFILE` switch.
- Android Full diagnostics explicitly leaves `HP_NATIVE_FAST_PROFILE=0`; D3D11 resource profiling remains available through `HP_D3D11_PROFILE`.

This removes the per-call profiler counter/clock work from normal and Full-diagnostics runs. It does not alter the actual COM call ABI or game-thread scheduling. To measure native COM method body time in a targeted run, enable `HP_NATIVE_FAST_PROFILE=1` separately in a developer build.

### Perfetto capture recipe for this app

The manifest already declares `<profileable android:shell="true" />`, so Android shell profiling is supported. The game runs in the secondary process `ch.plum.re2recomp:game`.

On a host with ADB:
```bash
curl -LO https://raw.githubusercontent.com/google/perfetto/main/tools/cpu_profile
python3 cpu_profile -n ch.plum.re2recomp:game -f 100
```

Start the capture, reproduce one short repeatable route for about 10 seconds, then stop it with Ctrl+C. Inspect the per-thread flamegraph and focus on the hot `g_41ea2020` TIDs. For scheduling/blocking analysis, use a Perfetto config that also enables `sched/sched_switch` and `sched/sched_waking` under `linux.ftrace`; this shows whether a worker was running, preempted, or blocked. Keep sampling below 200 Hz per CPU to limit profiling perturbation.

### Function-level attribution

The existing thread snapshots are only aggregate CPU time by TID. They cannot tell whether a guest worker is spending time in game simulation, job dispatch, decompression, memory copies, or synchronization. The next useful capture is a Perfetto sampled call-stack profile scoped to the RE2 process, combined with `sched/sched_switch` and `sched/sched_waking`. This distinguishes running time from descheduling and blocking. Keep sampling frequency around 100 Hz and profile a short, repeatable gameplay route; high-frequency unwinding can perturb the workload.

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
3. Repeat with Full diagnostics enabled only for attribution; native fast-call sampling stays disabled unless explicitly enabled separately.
4. Compare frame p50/p95/p99, long-frame count, `between_present_cpu_ms`, and CPU per guest TID.
5. For function attribution, capture an Android Perfetto trace with thread scheduling and sampled native call stacks. Existing `[thread-cpu]` snapshots alone cannot identify guest function hotspots.
6. Keep resolution, Balanced preset, driver, route, and thermal state fixed. Do not infer performance gains from different scenes or different cache-warm states.

## Changes made

- `runtime/src/native_call.c`: per-thread cache of the last matching native ELF executable range; low-contention opt-in native COM profiler with no per-call shared atomic.
- `runtime/src/modules.c`: per-thread cache of the last matching guest PE module range.

No thread priority, CPU affinity, worker count, guest ABI, JIT semantics, or resource-cache policy was changed.


## Встроенный guest-thread profiler (2027-01-02)

Включается вместе с переключателем лаунчера **Full diagnostics** через
`HP_GUEST_PROFILE=1`; в обычном режиме все новые измерения отключены.

- `[guest-prof] kind=thread-exit`: гостевой TID, адрес стартовой функции,
  wall duration и CPU duration всего времени жизни гостевого потока, число
  завершённых интервалов, максимум wall duration.
- `[guest-prof] kind=threadpool-work`: длительность callback задачи Windows
  threadpool; CPU time измеряется через `CLOCK_THREAD_CPUTIME_ID`, wall time —
  через monotonic clock.
- `wait_wall_ms` и `wait_cpu_ms` агрегируют вызовы Win32 wait API на потоке.
  `wait_block_est_ms = max(wait_wall - wait_cpu, 0)` — оценка времени, когда
  поток не исполнялся внутри wait API, а не чистое время kernel sleep.
- `wait_max_ms` помогает выделить длинные ожидания.

Счётчики thread-local: на горячем пути нет глобального mutex и межпоточных
atomic increments. При выключенном профайлере остаётся только одна предсказуемая
проверка закешированного флага. Логи для долгоживущих guest threads появляются
при завершении потока; threadpool callback агрегируется на callback worker.

Границы измерения: Win32 wait API учитывается, но прямые futex/condvar ожидания
внутри отдельных реализаций SRW/critical-section, Sleep/yield и внутренние
ожидания Vulkan/DXVK не входят в wait counters. Они остаются отдельными
профилями/системными метриками. Потоковый CPU total включает и CPU, потраченный
на обработку гостевого кода, и host-runtime work на том же OS thread; он не
является чистым счётчиком инструкций RE Engine. Функциональная атрибуция
внутри гостевого JIT-кода по-прежнему требует call-stack sampling.
