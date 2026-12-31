# Hinweis zum DXVK-Backend

## Auswahl des Grafik-Backends

Im Launcher kann zwischen **DXVK Native 1.9.2 (Stabil)** als Standard und dem optionalen **DXVK 2.6.9 GPLALL** gewechselt werden. Version 2.6.9 benötigt einen Vulkan-1.3-fähigen Treiber; ihr Pipeline-/State-Cache liegt getrennt unter `user/dxvk269_cache`. Kann das 2.6.9-Plugin nicht geladen werden, verwendet die Laufzeit automatisch 1.9.2. Beide Backends sollten mit demselben Treiber und derselben Szene verglichen werden.

<p align="center">
  <img src="docs/icon_512.png" width="128" alt="Resident Evil 2 Android Icon" />
</p>

# Resident Evil 2 — Android ARM64 (Clean-Room Lazy JIT & Self-Build AOT)

**[English (README.md)](README.md)**

Eine Clean-Room-Rekompilierung (x86-64 → ARM64) von **Resident Evil 2 / Biohazard RE:2** (PC-Steam-Branch **DirectX 11 Non-RT**, AppID `883710`) für Android — verfügbar als vorgebaute 100-%-Clean-Room-**Lazy-JIT-APK** **und** als reproduzierbarer **Self-Build-ARM64-AOT-Pfad** (mit automatischem Lazy-JIT-Fallback). Ohne Wine, ohne Box64, ohne x86-Emulator und mit **null urheberrechtlich geschützten Spieldateien** im Repository oder in der Release-APK.

> **Rechtlicher Hinweis:** Es wird deine eigene, legal erworbene PC-Version von *Resident Evil 2 / Biohazard RE:2* (Steam-Beta-Branch `dx11_non-rt`) benötigt. Die APK enthält ausschließlich Open-Source-Runtime-/JIT-Code und kompiliert Funktionen direkt auf dem Gerät aus deiner eigenen `re2.exe` in einen lokalen Cache.


## Spielordner, USB-OTG und PAK-Cache

Der Launcher akzeptiert Spielordner im internen Telefonspeicher, auf SD-Karten und USB-OTG. Wenn Android einen nativen Dateisystempfad und den Zugriff auf alle Dateien bereitstellt, wird der Ordner direkt und schreibgeschützt gestartet. Andernfalls — auch bei anderen SAF-Dokumentanbietern — importiert die App den ausgewählten Ordner in ihren privaten Speicher. Die Importprüfung kontrolliert nicht-leere Startdateien, kopiert `re2.exe` und `re_chunk_000.pak` erneut statt alte Dateien nur anhand ihrer Größe zu übernehmen, synchronisiert fertige Dateien und prüft die kopierte Länge.

Der PAK-RAM-Blockcache ist auf **64 MiB** begrenzt. Das vollständige Duplizieren großer PAK-Dateien ist in allen Startmodi deaktiviert: Die Runtime scannt oder kopiert Archive niemals im Hintergrund, auch nicht bei einer alten `RE2_PAK_DISK_CACHE=1`-Einstellung. Dadurch werden mehrere GiB zusätzlicher Speicherverbrauch und konkurrierende Hintergrund-I/O vermieden. Die Originalarchive werden direkt gelesen; das OS-Page-Cache und der begrenzte RAM-Cache übernehmen die Wiederverwendung. Das Budget des unveränderlichen D3D11-Textur-Reuse-Caches richtet sich nach den gemessenen Trefferraten: **32 MiB** für DXVK 1.9.2 und **96 MiB** für DXVK 2.6.9, einschließlich LRU-Eviktionsstatistik. Der Mesa-Shader-Cache ist auf **4 GiB** begrenzt und gibt Statistiken beim Prozessende aus.

## Android-ARM64-Hardware-Screenshots (AYN Odin3 · Adreno 830 & Galaxy Tab S8 Ultra · Adreno 730)

| Spielbare 3D-Tankstelle (`59,8 fps` · Odin3 720p Ausgewogen) | MIZOIL-Innenraum & Taschenlampe (`59,8 fps` · Odin3 720p Ausgewogen) |
|---|---|
| ![3D-Tankstellen-Gameplay](docs/images/android-gas-station-3d.jpg) | ![Tankstelle Innenraum Taschenlampe](docs/images/android-gas-station-flashlight.jpg) |

| Galaxy Tab S8 Ultra (`30,0 fps` gelockt · Adreno 730 · Turnip 26) | Natives 720p Hoch (`50,5 fps` · Odin3 4 GB Tex) |
|---|---|
| ![Tab S8 Ultra Tankstelle 30 FPS](docs/images/android-tabs8u-gas-station-30fps.jpg) | ![Tankstelle 720p Hoch](docs/images/android-gas-station-high.jpg) |

| Verifiziertes `8,00 GB` VRAM & Grafikmenü | Zweisprachiger Android-Launcher (DE / EN) |
|---|---|
| ![Grafik VRAM Menü](docs/images/android-graphics-vram.jpg) | ![Android-Launcher](docs/images/android-launcher-de.jpg) |

> **Hardware-Verifizierung (`v0.3.2`):**
> - **AYN Odin3 (Snapdragon 8 Elite · Adreno 830 · 16 GB RAM · Android 15 · System-Vulkan):** **`59,7–59,8 fps`** bei **720p Niedrig**, **`58,9–59,8 fps`** bei **720p Ausgewogen** (Standard: `3 GB` High-Texturen, HBAO+, SSR, SSSS, Contact Shadows, `75–78%` GPU @ `1050 MHz`, `thermal_pwrlevel=0`), **`55,6–56,4 fps`** bei **900p Ausgewogen** (`p99 19,0 ms`, `thermal_pwrlevel=2`) und **`50,3–50,5 fps`** bei **720p Hoch** (`4 GB` Texturen, Nativ 100%, `thermal_pwrlevel=0`).
> - **Samsung Galaxy Tab S8 Ultra (Snapdragon 8 Gen 1 · Adreno 730 · 8 GB RAM · Android 16 · Auto Mesa Turnip 26):** **`29,7–30,0 fps`** out of the box bei **1080p Ausgewogen** (`1920×1200` → `1920×1080`, `68%` GPU @ `734 MHz`, `3,68 GB` PSS, `0/1000` AAudio-Aussetzer im 2+-Minuten-MIZOIL-Dauerlauf), **`29,2–30,0 fps`** bei **900p Ausgewogen** selbst unter anhaltendem `599–640 MHz`-Thermal-Clamp (`-41%` GPU-Framezeit ggü. `v0.3.1`) und **dauerhaft gelockte `30,0 fps`** über 1.200 Frames bei **720p Niedrig** (`thermal_pwrlevel=0`, hält `30,0 fps` selbst bei Worst-Case-`492 MHz`-`pwrlevel=6`-Drosselung).

## Performance, Thermik & Effizienz

Gemessen auf echter Android-ARM64-Hardware im 3D-Tankstellen- & MIZOIL-Taschenlampen-Gameplay (23,5-GB-PAK von SD-Karte auf dem Tab S8 Ultra; interner Speicher auf Odin3; `0/1000` AAudio-Aussetzer in jedem Profil):

| Gerät / SoC / Treiber | Auflösung & Preset | Dauer-FPS | Framezeit (`p50` / `p99`) | GPU-Last & Takt | Thermik-Status | RAM (PSS / RSS) |
|---|---|---|---|---|---|---|
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **720p Niedrig** (`1280×720`) | **59,7–59,8 fps** | `16,5 / 21,3 ms` | `59%` @ `1050 MHz` | `thermal_pwrlevel=0` (ungedrosselt) | — |
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **720p Ausgewogen** *(Standard ≥12 GB)* | **58,9–59,8 fps** | `16,5 / 19,8–21,8 ms` | `75–78%` @ `1050 MHz` | `thermal_pwrlevel=0` (ungedrosselt) | `3,35 GB` VRAM |
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **900p Ausgewogen** (`1600×896`) | **55,6–56,4 fps** | `17,7 / 19,0 ms` | `99%` @ `967 MHz` | `thermal_pwrlevel=2` (leicht) | — |
| **AYN Odin3** (SD 8 Elite · Adreno 830 · System) | **720p Hoch** *(Nativ 100%, 4 GB Tex)* | **50,3–50,5 fps** | `19,8 / 20,5 ms` | `99%` @ `1100 MHz` | `thermal_pwrlevel=0` (ungedrosselt) | — |
| **Galaxy Tab S8 Ultra** (SD 8 Gen 1 · Adreno 730 · Turnip 26) | **1080p Ausgewogen** *(Standard 8 GB ≥2400px)* | **29,7–30,0 fps** *(2+ Min Soak)* | `~33,3 ms` | `68%` @ `734 MHz` | Stabil (kein Thermal-Drop) | `3,68 GB` / `3,02 GB` |
| **Galaxy Tab S8 Ultra** (SD 8 Gen 1 · Adreno 730 · Turnip 26) | **900p Ausgewogen** (`1600×1000` → `1600×900`) | **29,2–30,0 fps** | `31,4 ms` GPU-Span | `599–640 MHz` | Hält ~30 fps trotz Dauer-Clamp | — |
| **Galaxy Tab S8 Ultra** (SD 8 Gen 1 · Adreno 730 · Turnip 26) | **720p Niedrig** (`1280×800`) | **30,0 fps gelockt** *(1.200/1.200)* | `33,3 / 33,7–34,3 ms` | `75–77%` @ `599–791 MHz` | `thermal_pwrlevel=0` (auch `30,0 fps` @ `492 MHz` `pwrlevel=6`) | `3,48 GB` / `2,90 GB` |

**Warum Thermik & Effizienz auf Mobil-SoCs stabil bleiben:**
- **Mobiles Thermal-CPU-Limit (`v0.3.5`, `w64_reported_cpus()`):** Meldet **`4` CPUs bei 30 FPS** (und max. `6` bei 60 FPS auf All-Big-8-Kern-Oryon-SoCs wie Snapdragon 8 Elite / Gen 5, `4/8` auf SD 8 Gen 1) — verhindert 8-Worker-All-Core-Boost und senkt Kernel-`sys`-CPU von `273% → 96%`.
- **Adaptiver `Sleep(0)`-Idle-Backoff & Zero-Spin 30-FPS-Pacer (`v0.3.5`):** Ersetzt enge `sched_yield()`-Busy-Spins durch `100–300 µs` Backoff + Zero-Spin-`clock_nanosleep` bei 30 FPS (`dxvk.numCompilerThreads = 2`, `60 Hz` Display-Hint) — senkt die Big-Core-Taktraten auf dem Galaxy Tab S8 Ultra von **`2496 MHz → 1209–1440 MHz` (`-42%` bis `-52%`)**.
- **Zero-Syscall-`_setjmp`/`_longjmp` & Lock-Free-Futex-Sync (`v0.3.2`):** Vermeidet Bionics `SYS_rt_sigprocmask`-Syscall bei jedem Win64-C++-EH-Eintritt und Fiber-Wechsel (`-79%` Kernel-`sys`-CPU `224% → 145%`, `3×` mehr CPU-Idle-Headroom `86% → 248%`).
- **Mobile-TBDR & Render-Pass-Aware Flush (`HP_DXVK_RP_SAFE_FLUSH=1`):** Verhindert Mid-Pass-GMEM-Splits (`rps: 88 → 51–62`, Color-Loads `64 → 29–36`, Depth-Loads `46 → 19–25`, Fullscreen-`LOAD_OP_DONT_CARE` `1 → 14–15`/Frame) und reduziert Speicherbandbreite sowie GPU-Abwärme (`-41%` GPU-Framezeit bei 900p Ausgewogen ggü. `v0.3.1`).

Vollständiges Verifizierungs-Log in [port/RECOMP_STATUS.md](port/RECOMP_STATUS.md).

## Architektur & Features
- **On-Device Cranelift ARM64 Lazy JIT (`jit/`, `re2jit-v4`):** `iced-x86`-Decoder + Cranelift-`0.138`-ARM64-Backend mit automatischem Splitting für RE-Engine-Megafunktionen (`MAX_INSNS = 4096`), voller `XMM0–XMM15`-NEON-Vektorisierung, Inline-`LOCK`/Atomics, fusionierten `CMP`/`TEST`-Sprüngen, standardmäßig aktivierter ARM64-x86-TSO-Speicherordnung (`SE64_JIT_TSO=3`), Per-Thread-L1-`CodeTable`-Cache, W^X-4-MiB-Slabs, Win64-SEH, Cross-Frame-`setjmp`/`longjmp` und persistentem Disk-Cache (inkl. automatischer Bereinigung alter Cache-Versionen).
- **Direct3D 11 → Vulkan (`gfx/dxvk/`, `gfx/hp_d3d11.cpp`):** DXVK-Native `1.9.2b` mit Mobil-TBDR-Optimierungen (`VK_ATTACHMENT_STORE_OP_NONE` für Read-Only-Depth, opakes Fullscreen-`LOAD_OP_DONT_CARE`, Subpass-Dependency-Optimierung, `NO_ROBUST`/`NO_INVPOS`, `d3d11.floatControls = False`, `d3d11.relaxedBarriers = True`, `dxgi.maxFrameLatency = 3`, monotoner `30/60-FPS`-Präzisions-Pacer, Adreno-UMA-Fallback, Mega-Compute-Guard, Zero-Copy-`ID3D11DeviceContext`-Fastpaths, `libadrenotools` mit Auto-Turnip 26 für Adreno 6xx & Legacy-Vulkan-`< 1.3`-Adreno-7xx, System-Vulkan für Adreno 7xx `>= 1.3`/8xx & Mali sowie Import eigener `.zip`/`.so`-Treiber).
- **Win64-Runtime (`runtime/src/`):** Big.LITTLE-Performance-Core-Erkennung (`w64_reported_cpus()`), lock-free Atomic+Futex-SRW-Locks, `H_EVENT` und rekursive `CRITICAL_SECTION`, echte Per-Thread-Win32-Message-Queues (`PostThreadMessageW`), echte `re2_config.ini`-INI-Persistenz (`game_overlay/` COW mit `DirectX11`-Guard), RAM-abhängige `SetupDi`/`D3DKMT`-VRAM-Meldung (`8,00 GB` ab 12 GB / `3,00 GB` auf 8 GB), WASAPI 48 kHz Stereo-Float → SDL3 AAudio, natives XInput-Gamepad + RE2-Touch-Overlay und asynchrone Offline-Spielstände (`ISteamRemoteStorage014`) unter `Android/media/ch.plum.re2recomp/saves/`.
- **Speicher, Presets & Lifecycle:** Automatische SD-Karten-Erkennung (`getExternalFilesDirs`) für das ~23,5 GB große `re_chunk_000.pak`, Ordner- & ZIP64-Import im zweisprachigen Launcher (EN/DE), Presets (`Niedrig / Ausgewogen / Hoch`), Skalierung (`540p / 720p / 900p / 1080p / Nativ`), isolierter `:game`-Prozess für saubere Neustarts ohne Force-Stop, 1-Tap-Diagnose-Log-Kopie sowie **Log für GitHub exportieren** via Android SAF (`ACTION_CREATE_DOCUMENT`).

## Benötigte PC-Dateien
Wähle in Steam den Beta-Branch **`dx11_non-rt`** (DirectX 11 ohne Raytracing) und importiere den PC-Ordner mit mindestens:
- `re2.exe` (~150,7 MB, DX11-Non-RT-Build)
- `re_chunk_000.pak` (~23,0 GB) + ggf. `patch_*.pak` & `re2_config_default.ini`

## Selbst bauen (Docker — Linux, macOS & Windows/WSL2)

### Option A: Clean-Room-Lazy-JIT-APK (ohne PC-Spieldaten)
```sh
./build.sh --lazy
```
Erzeugt eine 16-KiB-ausgerichtete, v2+v3-signierte Clean-Room-ARM64-APK (`0` geliftete Symbole) unter `out/ResidentEvil2-Android-Lazy-<version>.apk` inkl. `out/SHA256SUMS.txt`.

### Option B: Self-Build-ARM64-AOT-APK (mit automatischem Lazy-JIT-Fallback)
Kompiliert alle `.pdata`-Funktionen deiner legal erworbenen `re2.exe` (~314.000 Funktionen, per Streaming mit `< 2 GB` Host-RAM) vorab in ein ASLR-sicheres ARM64-AOT-Bundle (`re2jit-v4-aarch64-aot-c<caps>-t3-<sha16>.bin`) innerhalb deiner persönlichen APK — ohne Erststart- oder In-Game-JIT-Ruckler, während nicht vorerfasste Funktionen nahtlos auf den eingebetteten `re2jit-v4`-Lazy-JIT zurückfallen. **AOT-APKs niemals weitergeben:**

```sh
# Portables ARMv8-A AOT (läuft auf jedem ARM64-Android-Gerät):
./build.sh --aot "/pfad/zu/RESIDENT EVIL 2  BIOHAZARD RE2"
# Kurzform (Ordner, ZIP oder re2.exe):
./build.sh "/pfad/zu/RESIDENT EVIL 2  BIOHAZARD RE2"

# Optional: ARMv8.1+ LSE/FP16/DotProd für moderne Snapdragon 8 Gen 1/2/3/Elite aktivieren:
./build.sh --aot "/pfad/zu/RESIDENT EVIL 2  BIOHAZARD RE2" --caps 7
```
Erzeugt eine 16-KiB-ausgerichtete, v2+v3-signierte persönliche APK unter `out/ResidentEvil2-Android-AOT-<version>.apk` inkl. `out/SHA256SUMS.txt`. Temporäre `assets/aot/`-Dateien werden bei Build-Ende automatisch gelöscht, sodass der Checkout 100 % Clean-Room bleibt (`python3 tools/audit_clean_tree.py`).
