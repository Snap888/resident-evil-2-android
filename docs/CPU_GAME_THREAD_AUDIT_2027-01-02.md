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


## Построчный аудит CPU/game-thread по исходникам и логам 02:00

### Границы архитектуры

- `android/native/android_main.c:game_thread()`: это только bootstrap — загрузка PE, настройка PAK cache, затем `w64_run_entry()`. Это не игровой цикл RE Engine. Переписывать эту функцию как «game loop» было бы архитектурно неверно.
- `runtime/src/core.c:w64_run_entry()`: основной гостевой поток входит в `w64_call(c, w64_entry, 0)`. Реальный frame/update/render loop находится в гостевом PE-коде игры, который выполняется через Lazy JIT; его исходников в этом репозитории нет.
- `runtime/src/core.c:dispatch()`: маршрутизация sentinel/HLE, native COM, статически lifted функций и Lazy-JIT адресов. Это boundary dispatcher, а не цикл каждого кадра. Переписывание без профиля вызовов может сломать Win64 ABI, SuspendThread safepoints и native COM.
- `runtime/src/w64_jit.c:w64_jit_dispatch()`: синхронизирует регистры/XMM/flags между C CPU и SeCpu на входе/выходе host-to-guest callback. Эти копирования нужны на границе исполнения; удалять их нельзя без доказательства, что callback не наблюдает регистры/исключения.
- `runtime/src/k32_sync.c:thread_main()`: создаёт и обслуживает долгоживущий guest thread; создание потока не происходит каждый кадр.
- `SubmitThreadpoolWork_()/tp_main()`: сейчас один pthread на submit. Это потенциальная цена создания задач, но в имеющихся логах нет доказательства, что этот путь является горячим. Не заменять его пулом без проверки семантики Windows threadpool, reentrancy, FLS/TLS и WaitForThreadpoolWorkCallbacks.

### Разбор важных строк

- `core.c:396-415`: sentinel range check, optional GLSTAT counter, trace, SuspendThread park, HLE call. В release-профиле GLSTAT и W64_TRACE выключены; глобальный atomic GLSTAT не является объяснением текущей нагрузки.
- `core.c:417-430`: native COM dispatch. Не трогать порядок до отдельного профиля частоты native/guest dispatch: native method pointer должен распознаваться до hash lookup.
- `core.c:431-450`: hash lookup, indirect import thunk fallback, затем Lazy JIT. Уменьшать hash или менять порядок на основании только frame time нельзя.
- `w64_jit.c:278-304`: TLS SeCpu reuse, nested callback local frame, ABI callback setup и регистровый sync. Heap allocation только при первом JIT dispatch на OS thread; вложенный callback использует stack frame.
- `w64_jit.c:312-340`: longjmp/EH recovery и register sync. Любая оптимизация должна сохранить exception state и guest return prediction state.
- `k32_sync.c:1327-1423`: single semaphore/event fast paths без глобального multi-object lock; generic single wait использует per-object mutex/condvar; multi-wait упорядочивает lock addresses и сериализуется через g_multi_mu. Это correctness-sensitive Win32 wait implementation, не менять алгоритм без stress tests.
- `k32_sync.c:2253-2286`: threadpool submit создаёт pthread. Пока это только кандидат для отдельного профиля, не доказанный bottleneck.

### Что говорят два захвата

Оба лога относятся к одному устройству SM8550/Adreno 740, 720p render target 1280×564, Balanced, 60 FPS, Turnip V37, Lazy JIT cache 75,619 functions.

- DXVK 1.9.2 (`020251`): поздние окна показывают frame avg примерно 29–39 ms, p95 до 75.8 ms; `thread_cpu_ms` 22–26 ms, при этом `present_call_cpu_ms` около 0.07–0.11 ms. Следовательно, большая часть CPU времени тратится между Present, а не внутри Present.
- DXVK 2.6.9 (`020009`): поздние окна доходят до 25–39 ms frame avg, `thread_cpu_ms` примерно 13–23 ms; `present_call_cpu_ms` обычно 0.15–0.49 ms. Present wall чаще 6–12 ms и имеет выбросы до десятков миллисекунд. Это отдельный WSI/queue latency компонент, но не объясняет всю CPU работу.
- В обоих вариантах thread snapshots consistently показывают несколько `g_41ea2020` потоков среди главных потребителей CPU; отдельные worker TID накапливают секунды CPU. Идентификатор start routine один и тот же, но без guest call stacks нельзя утверждать, какой именно RE Engine subsystem выполняется внутри.
- В обоих логах нет пригодной функции-атрибуции JIT call stack. `W64_PROF` читает mirror `CPU.rip`, который может быть stale во время активного Cranelift JIT блока; использовать его как достоверный per-function CPU profile нельзя.
- DXVK 2.6.9 показывает более высокие present wall интервалы, тогда как DXVK 1.9.2 показывает больше CPU между Present в тяжёлых поздних окнах. Нельзя объявить один backend универсально быстрее по одному запуску; A/B нужен на одинаковой сцене и после прогрева cache.

### Исправления, сделанные в этом проходе

- Профайлер теперь включает основной guest entry thread, а не только CreateThread workers и threadpool callbacks.
- Инициализация флага `HP_GUEST_PROFILE` стала атомарной: прежний plain static int мог иметь C data race при одновременном первом входе нескольких гостевых потоков.
- Жизненный цикл профиля унифицирован через `w64_guest_prof_begin/end`; счётчики TLS сбрасываются в начале конкретного guest thread lifetime.
- Не менялись порядок dispatch, JIT ABI, TSO, guest worker count, affinity, thread priorities, wait semantics и frame pacing: данные не обосновывают безопасную настройку этих параметров.

### Что пока не является «полной оптимизацией»

Нельзя безопасно переписать закрытый RE Engine game loop без исходников игры или валидных guest function call stacks. Текущий pass оптимизирует наблюдаемую оболочку runtime и исправляет охват профайлера. Следующий технически обоснованный шаг — JIT-aware sampled guest PC collection из активного `SeCpu.rip` на safepoint/dispatch boundary, с TID-local buffers и без чтения несинхронизированного `CPU.rip`; затем hot guest functions можно ранжировать и оптимизировать адресно.


## Оптимизация dispatch CPU path (2027-01-02)

В `dispatch()` ранее происходили две проверки одного и того же адреса гостевого PE:
1. `w64_native_code(target)` вызывал `w64_module_by_va(target)`, чтобы исключить PE-адрес из native ELF.
2. После hash lookup `dispatch()` повторно вызывал `w64_module_by_va(target)` для import-thunk и Lazy JIT.

Теперь `dispatch()` разрешает PE-модуль один раз и повторно использует `tm`. Если адрес не принадлежит PE, вызывается `w64_native_code_host()`, которая проверяет только sentinel и неизменяемые ELF executable ranges. Полная `w64_native_code()` сохранена для остальных callers (включая JIT fast path) и по-прежнему безопасно отбрасывает guest PE targets.

Это сокращает повторный TLS/range check на каждом guest dispatch и не меняет:
- порядок приоритета native COM → lifted hash → import thunk → Lazy JIT;
- Win64 ABI, регистры, stack и guest return address;
- JIT compile/cache semantics;
- потоковую синхронизацию и resource lifetime.

Ожидаемый эффект — меньше host-side lookup работы на частых guest dispatches. Изменение не доказывает прирост FPS; проверить его нужно A/B на одной сцене с Full diagnostics выключенным, сравнив `between_present_cpu_ms`, frame p50/p95 и CPU/TID.

## Per-thread guest-PC histogram (2027-01-02)

Добавлен второй уровень атрибуции в W64_PROF: для каждого активного guest thread сохраняются tid, start_va и ограниченная таблица из 64 guest-PC buckets. На каждом профилирующем sample адрес добавляется в histogram соответствующего registry slot. Каждые 20 секунд profiler делает snapshot под g_slot_mu, сбрасывает окно thread-local histogram и выполняет логирование уже после unlock.

Новые строки:
- [prof-thread] tid=... start=... live=... — guest TID и адрес запуска потока.
- [prof-thread] ... pc=... — до трёх самых часто встреченных guest PCs этого потока; проценты считаются от всех samples потока в текущем окне, а не только от top-3.
- Таблица очищается при attach/detach и повторном использовании registry slot, чтобы данные разных потоков не смешивались.

Ограничения:
- Это разрез существующего sampled CPU.rip, а не новый JIT-aware call-stack profiler. Если JIT исполняет блок и mirror CPU.rip не обновляется на каждой инструкции, выборка может отражать boundary/stale PC.
- Thread-local buckets имеют фиксированный размер 64; при заполнении новые уникальные адреса могут не попасть в histogram. Счётчик prof_total продолжает учитывать все guest samples.
- Sampling выполняется только для адресов внутри guest PE module; host imports/waits остаются вне guest-PC histogram.
- Профилирование включено только при W64_PROF; оно диагностическое и само по себе не ускоряет игру.
## Host/guest thread correlation

По логу 22:25 видно, что guest TID в prof-thread (например, 4096) не совпадает с Linux TID в thread-cpu (например, 29456). Поэтому прямое сопоставление двух отчётов по числовому TID невозможно. В registry добавлен host_tid, получаемый через SYS_gettid при attach; prof-thread теперь печатает guest_tid, host_tid, start, samples и live. Это позволит сопоставить горячие guest PCs с реальным CPU time того же Linux thread. Поле samples также показывает объём выборки, чтобы не трактовать 100% от нескольких редких samples как значимую нагрузку.

Изменение диагностическое; оно не меняет расписание потоков или выполнение игры.
## Улики из лога 22:25 (2027-01-02)

Конфигурация: RE2 Lazy JIT re2jit-v4, Snapdragon 8 Gen 2 / Adreno 740, Turnip V37, DXVK 2.6.9, 1280x564, Balanced, MAILBOX, texture cache 512 MiB.

### CPU и frame pacing
- В последних 12 окнах по 150 кадров frame_ms avg находится в диапазоне 45.47–64.30 ms; p50 41.9–54.1 ms, p95 52.8–108.5 ms. Между Present основной поток расходует в среднем 18.73–33.49 ms CPU на кадр. Это указывает на сильную CPU-составляющую задержки; измерения не являются контролируемым A/B.
- В тех же поздних окнах GPU timestamp avg обычно 13–18 ms, max отдельных окон до 79.04 ms. GPU также создаёт тяжёлые пики, но его среднее execution time заметно ниже CPU work между Present.
- Последние pacer windows: wait_frames=0, late_frames=150/150, late_max до 98.613 ms. Значит, ограничитель 60 FPS не удерживает поток в ожидании; кадры опаздывают из-за работы/ожидания ниже по конвейеру.
- WSI acquire/fence обычно короткие; present wall имеет редкие длинные выбросы. В одном outlier frame present CPU достиг 55.42 ms. Это отдельный источник редких hitch, но не объясняет устойчивые 45–64 ms frame windows.

### Потоки и горячие guest PCs
- Per-thread профилировщик выдал 16 отчётных интервалов, 33 активных guest thread в каждом. Главный guest thread: guest TID 4096, start=0x143d8c82c. В первом окне его top PCs: 0x141e39040 (13.9%), 0x141dc1bd9 (10.1%), 0x141e36560 (7.4%).
- Повторяющийся worker entry start=0x141ea2020 встречается у большинства worker threads. Среди guest hot PCs в агрегированном профиле: 0x141e5ac00, 0x141e5a713, 0x1424de4e0, 0x141e59f2e, 0x141dcb37b, 0x141e5a670, 0x141e5b0b0. Адреса проверены как функции из .pdata текущего re2.exe; символических имён основного engine PDB в бинарнике нет, поэтому имена подсистем пока не приписываются.
- Общий [prof] histogram в одном окне показывает большую долю потоков в WaitForSingleObject и SleepConditionVariableCS. Это wall-time sampling всех потоков, а не проценты CPU. Не следует принимать 42.2% WaitForSingleObject за 42.2% процессорного времени.
- Старый лог не позволял связать guest TID с Linux TID из [thread-cpu]. В следующем билде профилировщик печатает оба ID и число samples на поток.

### DXVK, Vulkan и кеши
- DXVK multi-draw накопительно: indexed_vk_calls=618496, draws=10266354, merged_draws=9647858. Уже объединено около 94% индексированных draw commands; дальнейшее принудительное слияние без проверки совместимости состояния не является приоритетом.
- Последнее texture-cache состояние: 2099 hits / 2765 misses (около 43.2% запросов), hit_bytes=705330288, miss_bytes=1055521913 (около 40.0% байтов), 1104 evictions; resident 524274 KiB при лимите 524288 KiB. Кеш практически заполнен и вытесняет ресурсы.
- Последнее PAK cache состояние: 1760 hits / 9216 reads (около 19.1%), hit_bytes=278099569 против miss_bytes=1452611477 (около 16.1% байтов), resident 194800 KiB, без evictions. Суммарно PAK + texture cache занимают около 707 MiB из расчётного бюджета 768 MiB.
- Последний dxvk-upload snapshot накопительно около 2.03 GB: ~1.06 GB staging textures и ~0.97 GB staging buffers. По накопительным счётчикам нельзя заключить, что весь объём повторно загружается каждый кадр.
- XAudio2 сообщает underruns=0; аудио underrun не выглядит причиной этих просадок.

### Приоритет следующего этапа
Сначала сопоставить host_tid из нового prof-thread с [thread-cpu], затем профилировать активный guest PC на JIT safepoint/dispatch boundary для главного frame thread. Только после этого адресно менять RE Engine hot paths. DXVK batching уже близок к насыщению; случайное увеличение кешей или изменение Vulkan очередей не подтверждено этими данными.
### Дизассемблирование hot PCs
- 0x141e5a713 (длина .pdata 0x239) читает две глобальные позиции 0x1471090b0/0x1471090b8, сравнивает их, при пустом диапазоне вызывает helper и повторяет проверку; затем вычисляет доступный объём, копирует блоки и обновляет позиции. Это характерно для producer/consumer circular buffer или streaming queue. Без engine PDB нельзя доказать, что это именно audio ring buffer, хотя thread entry и соседний код находятся в диапазоне, связанном с подсистемами AK/Wwise.
- 0x141dc5c4b (длина .pdata 0x51e) содержит несколько циклов LOCK CMPXCHG с повторным чтением и повтором при неуспешном CAS, а также обращения к wait/wake imports. Это атомарный счётчик/синхронизационный путь с потенциальной конкуренцией; это не доказательство, что весь участок является spinlock.
- 0x141e5ac00 (длина .pdata 0x4ae) и 0x141e59f2e часто доминируют в worker thread histograms. Адреса точно соответствуют PE .pdata function starts, но их роли нельзя достоверно назвать без подходящего PDB/символов.
- Практическое решение: не патчить CAS, ring buffer или Wwise-подобные функции на уровне бинарника без подтверждения ABI, ownership и memory ordering. Сначала использовать следующий лог с host_tid + samples, чтобы ранжировать их по фактическому CPU времени, а не только по доле редких wall-time samples.

## Лог 22:44 (2027-01-02) — корреляция потоков

Конфигурация: App v0.3.14, Lazy JIT re2jit-v4, SM8550 / Adreno 740, Turnip Gen8 V37, DXVK 2.6.9, 1280x564, Balanced, MAILBOX, texture cache 512 MiB.

- В последних 12 окнах по 150 кадров frame avg в среднем 52.09 ms (диапазон 42.41–67.84 ms), p95 в среднем 97.63 ms. between_present_cpu_ms основного frame thread в среднем 26.82 ms (19.43–35.36 ms); thread_cpu_ms 27.14 ms. present_call_cpu_ms обычно 0.24–0.48 ms. Значит, основная CPU работа находится до вызова Present, а не внутри него.
- GPU timestamp в тех же 12 окнах: среднее execution time 12.97 ms, максимальный одиночный выброс 68.18 ms. GPU остаётся источником отдельных длинных кадров, но его среднее время ниже CPU работы главного потока.
- WSI: acquire и fence обычно занимают менее 0.1 ms. Present регулярно возвращает VK_SUBOPTIMAL_KHR (150/150 в снимках), но это само по себе не означает повторное создание swapchain и не доказывает, что именно оно вызывает просадки. Нужна проверка причины suboptimal в DXVK WSI (surface transform/extent/capabilities) отдельно от оптимизации CPU.
- Новая корреляция host/guest TID работает. host_tid=8461 совпадает с frame-profiler thread; его guest TID 4132. В его guest histogram встречаются 0x141dc5c4b, 0x1424b1814, 0x14248e95c, 0x141ea6f1b. Рабочие host TID 8462/8463 также часто выбирают 0x141dc5c4b.
- host_tid=8475 (guest TID 4184) преимущественно выбирает 0x141e5a713 и 0x141e5a670; host_tid=8481 (guest TID 4200) — 0x141e5ac00; host_tid=8482 (guest TID 4204) — 0x141e5b0b0 и 0x141e59f2e. Это первые устойчивые per-thread hot-path кандидаты, а не только агрегатный guest profile.
- Дизассемблирование адреса 0x1424b1814 соответствует символу AK::WriteBytesMem::SetCount; 0x143d13941 находится в AK::MemoryMgr::Free. Это подтверждает, что часть CPU нагрузки связана с кодом AK/Wwise и управлением памятью. Не следует автоматически относить все соседние горячие функции к аудио: для них нет достоверных символов.
- В этом запуске PAK cache к концу набрал около 192 MiB, но hit bytes существенно меньше miss bytes; texture cache по-прежнему почти полностью заполнен на 512 MiB. texture-cache-cpu key в окнах обычно десятки миллисекунд на 150 кадров, то есть около долей миллисекунды на кадр, и не объясняет 20–35 ms CPU работы frame thread.
- Upload counters накопительные: примерно 2.01 GB суммарно, из них около 1.15 GB staging textures и 0.86 GB staging buffers. Без повторяющихся per-frame upload событий нельзя считать это постоянной стоимостью каждого кадра.

### Изменение диагностического sampler

В runtime/src/core.c частота диагностического sampler снижена с 1 kHz до 500 Hz (usleep(2000)), а захват g_slot_mu заменён на pthread_mutex_trylock. При занятом registry lock sample пропускается, а sampler не блокирует guest thread attach/detach. Для 20-секундного статистического окна 500 Hz сохраняет десятки тысяч потенциальных точек выборки, при этом уменьшает нагрузку самого профайлера. Это оптимизация только режима W64_PROF/Full diagnostics; FPS игры с выключенной диагностикой от неё не меняется. Новый APK и A/B на устройстве нужны, чтобы измерить величину снижения overhead.

### Следующие безопасные шаги

1. Не патчить бинарные AK/Wwise функции и CAS-loop без знания ownership, ABI и memory ordering.
2. В следующем логе проверить, снизилась ли нагрузка профайлера и сохранился ли стабильный per-thread профиль при 500 Hz.
3. Отдельно исследовать источник постоянного VK_SUBOPTIMAL_KHR в WSI; не подавлять статус и не пересоздавать swapchain на каждый кадр.
4. Для реального прироста FPS сравнить одинаковую сцену после прогрева с Full diagnostics OFF: frame p50/p95, CPU между Present, GPU timestamp и частоты/температуры устройства.


## Лог 22:49 (2027-01-02) — CPU worker / PAK streaming

Источник: `re2-log-20270102-224938.txt`, App v0.3.14 code 24, Lazy JIT `re2jit-v4`, SM8550 / Adreno 740, Turnip Gen8 V37, DXVK 2.6.9-gplall, 1280x564, Balanced, MAILBOX, 512 MiB texture cache.

### Frame / CPU / GPU

- Всего 50 окон по 150 кадров. Первые 12 окон: frame avg в среднем 21.95 ms, p50 18.53 ms, p95 30.67 ms; main-thread CPU 5.50 ms/frame. Последние 12 окон: frame avg 42.01 ms, p50 35.40 ms, p95 82.55 ms; main-thread CPU 20.03 ms/frame. Это сравнение разных участков одного запуска, но в логе нет scene marker: нельзя заключить, что это утечка/троттлинг или что одна и та же сцена постепенно деградирует.
- В последних окнах main thread `tid=11499`: `between_present_cpu_ms` 17.69–31.01 ms, `present_call_cpu_ms` обычно 0.21–0.40 ms. CPU работа до Present доминирует над собственно CPU вызовом Present.
- Последние 12 GPU timestamp окон: среднее execution time около 12.2 ms, максимумы в соседних окнах до 64.5 ms. Есть GPU длинные выбросы, но среднее GPU время не объясняет само по себе 20–31 ms CPU работы main thread.
- В первых окнах frame avg около 16.7–20 ms, затем в более поздних окнах появляется рост CPU и frame time. Без одинаковой сцены/маршрута и повторяемого теста нельзя приписывать разницу только оптимизациям или регрессии.

### Host TID ↔ guest TID

- Frame thread: host TID 11499 ↔ guest TID 4132. В последнем профиле 3927 samples; top PCs: `0x1424b1814` 9.4%, `0x141dc5c4b` 8.0%, `0x14248e95c` 7.3%. Ни одна функция не доминирует на main thread.
- host TID 11512 ↔ guest TID 4184: 7357 samples; `0x141e5a713` 58.6%, `0x141e5a670` 36.8%.
- host TID 11516 ↔ guest TID 4200: 4747 samples; `0x141e5ac00` 99.9%.
- host TID 11517 ↔ guest TID 4204: 2117 samples; `0x141e5b0b0` 70.4%, `0x141e59f2e` 27.2%.
- host TID 11511 ↔ guest TID 4180: 4608 samples; `0x141e49fb0` 26.7%, `0x141ddb9d0` 10.5%.
- host TID 11500 ↔ guest TID 4136: 3582 samples; `0x141dc5c4b` 16.8%, `0x141e49fb0` 12.2%, `0x141ddb9d0` 11.4%.

### PE disassembly observations

- `0x141e5a713` lies inside a function beginning at `0x141e5a670`. The code repeatedly reads two global cursors (`0x1471090b0` / `0x1471090b8`), tests empty state, calls a wait/helper path, copies bounded chunks, and advances ring-buffer cursors. This is strong evidence for a queue/ring-buffer consumer path. Its owning subsystem is not proven; the nearby symbol label printed by llvm-objdump is not trustworthy for naming this function.
- `0x141e5ac00` begins with a helper call, then uses a Win32 wait with an infinite timeout and processes a linked queue/list. It is likely a worker/event dispatch loop, but ownership and exact wait semantics require tracing its arguments and call sites.
- `0x141dc5c4b` contains a `LOCK CMPXCHG` retry loop followed by event/condition wait logic. This is a contended reference/state transition candidate, not enough evidence to call it a global spinlock.
- Per-thread samples are mapped through PE `.pdata` to function starts. They are function-level statistical samples, not exact instruction counts. A hot function entry can represent the function's full body; percentages must not be interpreted as time spent on the first instruction.
- The main thread profile is spread across several functions, while the strongest worker concentration is on the queue/dispatch candidates above. Do not patch the guest PE or alter atomic ordering without ownership, invariants, and a controlled test.

### PAK and texture I/O

- PAK cache at 8192 reads: 1068 hits / 7124 misses (13.0% requests); hit bytes 153.8 MB / miss bytes 1.392 GB (10.0% bytes). Resident 180034 KiB of 256 MiB limit, no evictions. The largest 256 KiB request class accounts for 4,305 reads and about 1.129 GB requested; only 359 hits / 94.1 MB hit bytes in this class. The low hit ratio mostly reflects streaming/one-pass data rather than cache eviction pressure.
- Texture cache: 1425 hits / 2671 misses (34.8% requests), hit bytes 437.8 MB / miss bytes 1.036 GB; resident 524211 KiB / 524288 KiB. `texture-cache-cpu key` latest 150-frame windows 14–39 ms, roughly 0.09–0.26 ms/frame. It is measurable but not the dominant 18–31 ms/frame main-thread cost.
- 78 sampled `[io-read]` slow-read lines are present, mostly 4 ms according to `CLOCK_MONOTONIC_COARSE`, with four 5–10 ms readings and no repeated >10 ms stalls. Coarse clock granularity means these are threshold buckets, not precise 4 ms timings. Only two `[pak-prefetch]` completions occurred; storage is under `/storage/.../Download/Flud/...` (FUSE/removable-direct path), where prefetch is intentionally capped at 64 KiB and one hint per MiB.
- PAK cache and texture cache are not the current first optimization target: cache is not evicting under pressure, PAK hit bytes are low because most large streaming reads are one-pass, and measured key-hash cost is small relative to frame CPU.

### Decisions

1. Do not increase PAK or texture cache limits: PAK cache has substantial unused capacity and texture cache is already full under the shared budget.
2. Do not increase prefetch aggressively: current log has too few sequential prefetch candidates to justify more speculative reads from FUSE storage.
3. Do not alter `LOCK CMPXCHG`, event waits, or guest ring-buffer code without call-site/ownership analysis. The `CPU.rip` sampler reports PE function buckets, not instruction-level cycle attribution.
4. Next useful test: replay the same fixed route/scene for 3–5 minutes after shader/asset warmup, capture one run with Full diagnostics OFF and one with it ON. Compare frame p50/p95, main-thread CPU, GPU timestamps, process CPU, and Android thermal/frequency telemetry. The current log contains no thermal/frequency data, so it cannot distinguish scene complexity from thermal throttling.
5. For deeper guest attribution, add a low-overhead call-site/caller histogram around the three hot worker functions or use a symbolized engine build; do not inject speculative guest patches.


### Диагностика после лога 22:49: raw RIP по каждому потоку

В `runtime/src/core.c` добавлен второй независимый per-thread histogram точных guest RIP (`prof_pc_va/prof_pc_n`) рядом с существующими `.pdata` function buckets. В следующем Full diagnostics логе появятся строки `[prof-thread-pc] ... rip=...`; существующие `[prof-thread] ... function=...` сохраняют группировку по функции. Это позволит проверить, распределяются ли samples по телу горячей функции или `CPU.rip` остаётся на одной точке входа/dispatch boundary. Raw-PC и function histogram имеют независимые таблицы и независимый проход при формировании top-3.

Это диагностическая доработка, а не ускорение игрового кода. Она добавляет ещё один небольшой hash update на guest sample при включённом `W64_PROF`; overhead должен быть измерен A/B. Не использовать raw RIP как доказательство instruction-level CPU cycles: это statistical sampling 500 Hz, а не hardware PMU/per-instruction profiler.

Commits: `44c1d415` добавил raw RIP histogram; `09b04f4e` исправил независимый проход raw-PC buckets при отчёте. Следующая сборка должна пройти CI, прежде чем использовать APK.

 
## Лог 22:49 (2027-01-02) — hot worker queue и PAUSE

Конфигурация: App v0.3.14 code 24, Lazy JIT re2jit-v4, SM8550 / Adreno 740, Turnip Gen8 V37, DXVK 2.6.9, 1280x564, Balanced, MAILBOX, texture cache 512 MiB.

- В логе 25 уникальных окон frame-profiler (повторяющиеся блоки дедуплицированы). Первые 12 окон в среднем: frame 20.8 ms, CPU между Present 5.41 ms, GPU timestamp 4.49 ms. Последние 12: frame 42.01 ms, CPU между Present 19.82 ms, GPU timestamp 12.42 ms, p95 frame 82.55 ms; в последних GPU-окнах есть выбросы до 64.55 ms. В последних шести окнах CPU между Present держится 25.24–31.01 ms, а frame avg 38.02–57.02 ms. Значит, ухудшение связано с ростом CPU и GPU работы по мере развития сцены/нагрузки; сравнение не является контролируемым A/B, поэтому тепловой троттлинг и смену сцены нужно отделить отдельным повтором.
- Present CPU обычно мал (около 0.1–0.5 ms), но wall время в поздних окнах достигает 10–16 ms. pending_before=2 / pending_after=2 и успешные acquire/fence показывают ожидание на очереди presentation/compositor, но оно не объясняет 25–31 ms CPU между Present.
- VK_SUBOPTIMAL_KHR на всех present ожидаем от текущей Android WSI политики: prepare_269.py намеренно оставляет preTransform=IDENTITY, поскольку простая установка currentTransform без поворота DXVK viewport/projection и swapchain extent давала неверную ориентацию изображения. Presenter сохраняет валидный swapchain при SUBOPTIMAL и не пересоздаёт его каждый кадр. Поэтому не подавлять статус и не менять transform без полного rotation path.
- Новый per-thread профиль показывает четыре главных рабочих потока: host TID 11512 / guest TID 4184 — 58–71% samples в 0x141e5a713 и 26–37% в 0x141e5a670; host TID 11516 / guest TID 4200 — около 100% в 0x141e5ac00; host TID 11517 / guest TID 4204 — 65–79% в 0x141e59f2e и 20–32% в 0x141e5b0b0; host TID 11511 / guest TID 4180 — 27–53% в 0x141dcb37b, затем около 27–34% в 0x141e49fb0.
- Aggregate guest profile: 0x141e5ac00 27.5%, 0x141e5a713 17.3%, 0x141e59f2e 12.6%, 0x1424de4e0 7.1%, 0x141dcb37b 6.1%, 0x141dc5c4b 1.7%. CAS-loop 0x141dc5c4b, бывший крупным кандидатом, в этом запуске уже не доминирует; не тратить на него оптимизацию без повторного роста.
- .pdata подтверждает, что 0x141e5a713 — начало отдельной функции. Дизассемблирование показывает чтение двух глобальных cursors (0x1471090b0 и 0x1471090b8), сравнение producer/consumer позиций, ожидание при пустой очереди и копирование доступного блока с продвижением cursors. При пустой очереди функция циклически вызывает 0x141ea2130; эта функция состоит из PAUSE; RET. Это доказанный busy-spin на очереди, но владелец/подсистема очереди без PDB не установлены.
- Проверка JIT выявила важное несоответствие: jit/src/lower.rs ранее отображал x86 PAUSE на Cranelift fence(). На AArch64 это порождает memory barrier (DMB), хотя x86 PAUSE — spin-loop hint, а не memory-ordering fence. В текущем профиле PAUSE helper вызывается из самого горячего polling loop. Это даёт конкретную безопасную цель: отображать PAUSE на архитектурный spin hint (YIELD на ARM64), сохраняя отдельную семантику LFENCE/SFENCE/MFENCE.
- Добавлен HelperId::Pause и se_jit_pause(): на AArch64 helper исполняет архитектурный YIELD через inline asm, на остальных целях использует core::hint::spin_loop(). Lowerer генерирует relocatable вызов helper для x86 PAUSE; явные memory fences остаются без изменений. Добавлен unit test: ARM64 компиляция должна содержать relocation helper id 22, а host test выполняет PAUSE helper. Это устраняет ошибочную подмену PAUSE на DMB и сохраняет архитектурный spin hint. Фактический выигрыш CPU/FPS требует CI и A/B на устройстве; пока это целевая оптимизация, а не измеренный прирост.
- Texture cache в конце: hits 1425 / misses 2671; hit bytes 437.8 MB / miss bytes 1035.8 MB; resident 524211 KiB из 524288 KiB, 1023 evictions. PAK cache: 1068 / 8192 reads, hit bytes 153.8 MB / miss bytes 1391.8 MB, resident 180034 KiB. Не увеличивать лимиты вслепую: кэш текстур уже заполнен, а PAK cache имеет ограниченный hit ratio.
- DXVK compiler threads=1; в логе нет подтверждения, что pipeline compilation остаётся постоянной нагрузкой в поздних окнах. Не увеличивать число компиляторов, пока не будет compile queue wait/CPU evidence.

### Следующая проверка

1. Дождаться обоих CI build/test jobs для нового PAUSE -> host spin hint lowering; исправить ошибки теста/линковки, если появятся.
2. Установить APK и повторить тот же участок/камеру/маршрут: сравнить frame_ms, between_present_cpu_ms, thread-cpu TID 11512/11516/11517/11511, а также общую CPU нагрузку. Проверить, что spin helper действительно вызывается без DMB в AArch64 коде.
3. Если CPU polling уменьшится, следующая цель — функции 0x141e5ac00 и 0x141e59f2e; до получения имён/семантики не менять их memory management или queue ownership.
4. Отдельный холодный/прогретый тест с одинаковой сценой и записью температуры/частот устройства нужен, чтобы отделить тепловой троттлинг от изменения нагрузки сцены.


## Log 23:18 (2027-01-02) — ring-buffer polling and worker queues

Source: `re2-log-20270102-231818.txt`; App v0.3.14 code 24, Lazy JIT `re2jit-v4`, SM8550 / Adreno 740, Turnip Gen8 V37, DXVK 2.6.9-gplall, 1280x564, Balanced, MAILBOX, 512 MiB texture cache.

### Frame / CPU / GPU

- 20 unique frame-profiler windows after exact-line deduplication. Last ten windows: frame average 60.61 ms; between-Present CPU average 30.76 ms; Present CPU average 0.32 ms; Present wall average 13.20 ms. Last-ten p50 values span 37.1–50.4 ms and p95 spans 56.4–146.2 ms. The maximum frame outlier reaches 4160.9 ms and is not representative of steady-state throughput.
- The ten frame windows with a following GPU timestamp average 13.73 ms GPU execution (10.73–17.26 ms). CPU work before Present remains the largest sustained component; GPU is still a secondary limit. Present wall time is much larger than Present CPU, indicating wait/queue time rather than CPU execution inside the Present call.
- The run begins with some near-60-FPS windows (frame avg 17.3–18.5 ms), then later windows degrade to 43–102 ms average. There is no scene marker or thermal/frequency telemetry, so this cannot distinguish scene complexity from thermal throttling or prove a regression.

### Per-thread profile and PE disassembly

- Frame/render host TID 24016 ↔ guest TID 4132: 2240 samples; top function buckets include 0x1424b1814 (9.2%), 0x141ea6f1b (8.3%), and 0x141e49fb0 (7.8%). No single function dominates the frame thread.
- host TID 24029 ↔ guest TID 4184: 2822 samples; 61.7% in 0x141e5a713 and 33.9% in 0x141e5a670. Disassembly confirms 0x141e5a713 is the hot ring-buffer polling/copy path: it reads cursors 0x1471090b0 and 0x1471090b8, calls 0x141ea2130 (PAUSE; RET) while empty, then copies available bytes and advances the cursors. The caller at 0x141e5a670 is a separate .pdata function.
- host TID 24033 ↔ guest TID 4200: 1819 samples; 99.9% in 0x141e5ac00. This function is a worker/event queue loop: it waits through WaitForSingleObject, manipulates linked-list nodes, and enters/leaves critical sections. Its sampled guest execution is active queue processing, not time spent sleeping inside the host wait import.
- host TID 24034 ↔ guest TID 4204: 830 samples; 65.8% in 0x141e5b0b0 and 32.4% in 0x141e59f2e. The latter reads the same cursor pair, checks a 128 KiB ring-buffer threshold and a state flag, waits with PAUSE while the buffer is below threshold, then copies data and updates cursors.
- host TID 24028 ↔ guest TID 4180: 2210 samples; 25.5% in 0x141e49fb0 and 14.2% in 0x141ddb9d0. The latter repeatedly uses LOCK CMPXCHG to update a packed 32-bit state; after 10,000 failed attempts it executes PAUSE and retries. This is a synchronization/state-transition path; do not change its atomic semantics.
- host TID 24017 ↔ guest TID 4136: 1875 samples; 15.8% in 0x141ddb9d0, 14.2% in 0x141dc5c4b, and 13.1% in 0x141e49fb0. 0x141dc5c4b includes event/critical-section handling and WaitForSingleObject call sites. Do not patch it without identifying the protected state and ownership.
- These functions are strongly consistent with worker/streaming and synchronization paths, but the owning subsystem is not established by this PE's available symbols. Do not label them as audio, Wwise, or rendering code solely from nearby objdump symbol names.

### Cache and JIT observations

- Texture cache final counters: 1643 hits / 2965 misses; hit bytes 455.6 MB / miss bytes 1130.2 MB; resident 523845 KiB / 524288 KiB; 1489 evictions. Texture-key computation totals about 396 ms across 19 150-frame windows (about 20.8 ms/window, 0.14 ms/frame); find and insert timings are much smaller. This is measurable but not the primary 30.8 ms/frame CPU cost.
- PAK cache: 835 hits / 8192 reads (10.2% requests), hit bytes 110.3 MB / miss bytes 1423.7 MB, resident 198886 KiB, no evictions. Low hit rate is consistent with one-pass streaming; do not increase cache limits.
- 2707 unique JIT-profile entries account for about 14.76 seconds cumulative compile time; p95 compile is 14.52 ms and the maximum is 258.05 ms. This total spans the entire run and is not per-frame time. Without compile-event/frame correlation, it is only a candidate for isolated stalls, not the explanation for sustained late CPU load.

### Targeted JIT backoff change

- The previous change correctly lowered x86 PAUSE to AArch64 YIELD instead of a memory fence. This log still shows the guest queue polling path as a large worker CPU consumer; YIELD is a processor hint and does not deschedule the thread.
- Added per-thread bounded scheduler backoff in `se_jit_pause()`: on Android/AArch64, every 1024 guest PAUSE instructions also calls `sched_yield()`, then emits the architectural YIELD hint. This gives a runnable producer/consumer peer or lock owner a scheduling opportunity without sleeping on every iteration or changing guest memory ordering.
- Commit: `af7e6cd9a0237a9105526fef86a899141dc905ec`. JIT lowering tests (host execution + ARM64 codegen) passed; Android APK compilation/verification is still required. This is a measured-target hypothesis, not a claimed FPS gain.

### Next validation

1. Install the APK built from commit `af7e6cd` only after both APK workflows complete and artifact verification succeeds.
2. Replay the same route/scene after warm-up. Compare the ring-buffer thread's per-thread samples, frame p50/p95, between-Present CPU, GPU timestamps, and long-tail stalls. Host TIDs change each run; correlate by guest TID/start VA and hot function addresses, not by fixed Linux TID.
3. If queue polling falls but the render-thread CPU remains high, investigate 0x141e5ac00's active list-processing path and 0x141e49fb0 call sites before changing any synchronization.
4. Keep cache budgets unchanged. The current counters show neither PAK eviction pressure nor a texture-cache hashing cost large enough to justify raising memory limits.
