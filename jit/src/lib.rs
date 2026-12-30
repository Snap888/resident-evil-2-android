//! Clean-room `libre2jit.a` entrypoint: on-device x86-64 -> ARM64/x86-64 Cranelift JIT
//! for multi-module Win64 PE images (zero copyrighted game bytes).

pub mod arena;
pub mod cache;
pub mod cpu;
pub mod decoder;
pub mod lower;
pub mod lower_ext;
pub mod memory;
pub mod sha256;

use crate::arena::{CodeTable, WxArena};
use crate::cache::{DiskCache, FLAG_EH};
use crate::cpu::*;
use crate::decoder::MappedPe;
use core::ffi::{c_char, c_void, CStr};
use std::cell::Cell;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock, RwLock};
use std::time::Instant;

struct JitEngine {
    images: RwLock<Vec<MappedPe>>,
    nt_table: CodeTable,
    arena: WxArena,
    // Serialize only compilations of the same guest function. Independent JIT misses
    // can decode/lower concurrently instead of blocking behind one global compiler lock.
    compile_locks: [Mutex<()>; 64],
    cache: RwLock<Option<DiskCache>>,
    compiled_count: AtomicU64,
    cache_loaded_count: AtomicU64,
}

impl JitEngine {
    fn new() -> Self {
        Self {
            images: RwLock::new(Vec::new()),
            nt_table: CodeTable::new(),
            arena: WxArena::new(),
            compile_locks: std::array::from_fn(|_| Mutex::new(())),
            cache: RwLock::new(None),
            compiled_count: AtomicU64::new(0),
            cache_loaded_count: AtomicU64::new(0),
        }
    }

    #[inline(always)]
    pub(crate) fn nt_fast_lookup(&self, target: u64) -> Option<(SeNtFn64, bool)> {
        if let Some(hit) = self.nt_table.get_tagged(target) {
            return Some(hit);
        }
        self.find_or_compile(target)
    }

    fn find_or_compile(&self, target: u64) -> Option<(SeNtFn64, bool)> {
        if let Some(hit) = self.nt_table.get_tagged(target) {
            return Some(hit);
        }

        // A stable address hash keeps duplicate requests for one function serialized,
        // while allowing unrelated guest functions to compile in parallel. Code emission
        // remains protected by WxArena and cache writes by DiskCache's own mutex.
        let stripe = (target.wrapping_mul(0x9E37_79B9_7F4A_7C15) >> 58) as usize;
        let _guard = self.compile_locks[stripe].lock().unwrap();
        if let Some(hit) = self.nt_table.get_tagged(target) {
            return Some(hit);
        }
        let compile_started = Instant::now();

        let imgs = self.images.read().unwrap();
        let pe = imgs.iter().find(|p| p.contains_code(target))?;
        let has_eh = pe.is_eh_entry(target);

        let decoded = match decoder::decode_function(pe, target, 0) {
            Ok(d) => d,
            Err(e) => {
                eprintln!("[jit] decode_err target=0x{target:x} err={e}");
                return None;
            }
        };

        let compiled = match lower::compile_function(&decoded, 0, true) {
            Ok(c) => c,
            Err(e) => {
                eprintln!("[jit] compile_err target=0x{target:x} err={e}");
                return None;
            }
        };

        // Persist unpatched template bytes + relocs to on-device cache before patching.
        if let Ok(cache_guard) = self.cache.read() {
            if let Some(ref dc) = *cache_guard {
                let flags = if has_eh { FLAG_EH } else { 0 };
                dc.append(target, flags, &compiled);
            }
        }

        let mut patched = compiled.bytes;
        if let Err(e) = lower::patch_relocs(&mut patched, &compiled.relocs) {
            eprintln!("[jit] reloc_err target=0x{target:x} err={e}");
            return None;
        }

        // Concurrent-safe W^X emit: never toggles PROT_EXEC off any page with live code.
        let ptr = match self.arena.emit_live(&patched) {
            Ok(p) => p,
            Err(e) => {
                eprintln!("[jit] arena_err target=0x{target:x} err={e}");
                return None;
            }
        };

        let func: SeNtFn64 = unsafe { core::mem::transmute(ptr) };
        self.nt_table.insert_tagged(target, func, has_eh);
        let n = self.compiled_count.fetch_add(1, Ordering::Relaxed) + 1;
        if n <= 8 || (n & (n - 1)) == 0 {
            eprintln!(
                "[jit] compiled count={n} target=0x{target:x} insns={} bytes={} eh={} compile_us={}",
                decoded.instructions.len(),
                patched.len(),
                has_eh as u8,
                compile_started.elapsed().as_micros()
            );
        }
        Some((func, has_eh))
    }
}

static ENGINE: OnceLock<JitEngine> = OnceLock::new();

fn engine() -> &'static JitEngine {
    ENGINE.get_or_init(JitEngine::new)
}

/* Sampled inclusive guest-function timings. One of every 256 JIT invocations is
 * timed; fixed atomic slots avoid allocating or taking a mutex on the hot path. */
struct JitProfileSlot {
    target: AtomicU64,
    count: AtomicU64,
    total_ns: AtomicU64,
    max_ns: AtomicU64,
}
impl JitProfileSlot {
    const fn new() -> Self {
        Self { target: AtomicU64::new(0), count: AtomicU64::new(0),
            total_ns: AtomicU64::new(0), max_ns: AtomicU64::new(0) }
    }
}
static JIT_PROFILE_ENABLED: OnceLock<bool> = OnceLock::new();
static JIT_PROFILE_SLOTS: OnceLock<[JitProfileSlot; 512]> = OnceLock::new();
thread_local! {
    // Per-thread sampling avoids a contended global atomic on every guest call.
    static JIT_PROFILE_CALLS: Cell<u32> = const { Cell::new(0) };
}
static JIT_PROFILE_SAMPLES: AtomicU64 = AtomicU64::new(0);

fn jit_profile_enabled() -> bool {
    *JIT_PROFILE_ENABLED.get_or_init(|| std::env::var_os("W64_JIT_PROFILE")
        .map(|v| v != "0").unwrap_or(false))
}
fn jit_profile_slots() -> &'static [JitProfileSlot; 512] {
    JIT_PROFILE_SLOTS.get_or_init(|| std::array::from_fn(|_| JitProfileSlot::new()))
}
fn jit_profile_begin(target: u64) -> Option<(&'static JitProfileSlot, Instant)> {
    if !jit_profile_enabled() {
        return None;
    }
    let sample_due = JIT_PROFILE_CALLS.with(|calls| {
        let n = calls.get();
        calls.set(n.wrapping_add(1));
        (n & 255) == 0
    });
    if !sample_due {
        return None;
    }
    let slot = &jit_profile_slots()[((target >> 4) as usize) & 511];
    let owner = slot.target.load(Ordering::Relaxed);
    if owner != target && (owner != 0 || slot.target.compare_exchange(
        0, target, Ordering::Relaxed, Ordering::Relaxed).is_err()) {
        return None;
    }
    Some((slot, Instant::now()))
}
fn jit_profile_end(sample: Option<(&'static JitProfileSlot, Instant)>) {
    let Some((slot, started)) = sample else { return; };
    let ns = started.elapsed().as_nanos().min(u64::MAX as u128) as u64;
    slot.total_ns.fetch_add(ns, Ordering::Relaxed);
    slot.count.fetch_add(1, Ordering::Relaxed);
    let mut old = slot.max_ns.load(Ordering::Relaxed);
    while old < ns && slot.max_ns.compare_exchange_weak(
        old, ns, Ordering::Relaxed, Ordering::Relaxed).is_err() {
        old = slot.max_ns.load(Ordering::Relaxed);
    }
    if JIT_PROFILE_SAMPLES.fetch_add(1, Ordering::Relaxed) + 1 == 1024 {
        let mut top = Vec::with_capacity(512);
        for s in jit_profile_slots() {
            let count = s.count.swap(0, Ordering::Relaxed);
            if count == 0 { continue; }
            top.push((s.total_ns.swap(0, Ordering::Relaxed),
                s.max_ns.swap(0, Ordering::Relaxed), count,
                s.target.load(Ordering::Relaxed)));
        }
        top.sort_unstable_by(|a, b| b.0.cmp(&a.0));
        eprintln!("[jit-profile] sampled_calls=1024 unique_slots={} top inclusive guest-function CPU costs:", top.len());
        for (total, max, count, target) in top.iter().take(12) {
            eprintln!("[jit-profile] target=0x{target:x} samples={count} total_ms={:.2} avg_us={} max_us={}",
                *total as f64 / 1_000_000.0, total / count / 1000, max / 1000);
        }
        JIT_PROFILE_SAMPLES.store(0, Ordering::Relaxed);
    }
}
#[inline]
unsafe fn invoke_jit_profiled(c: *mut SeCpu, target: u64, func: SeNtFn64, has_eh: bool) -> i32 {
    let sample = jit_profile_begin(target);
    let rc = memory::invoke_jit(c, target, func, has_eh);
    jit_profile_end(sample);
    rc
}
#[inline]
fn invoke_raw_profiled(c: *mut SeCpu, target: u64, func: SeNtFn64) -> i32 {
    let sample = jit_profile_begin(target);
    let rc = func(c);
    jit_profile_end(sample);
    rc
}

#[inline(always)]
pub(crate) fn nt_fast_lookup_global(entry: u64) -> Option<(SeNtFn64, bool)> {
    engine().nt_fast_lookup(entry)
}

// ============================================================================
// Clean-room C ABI (`runtime/src/w64_jit.h`)
// ============================================================================

#[no_mangle]
pub unsafe extern "C" fn w64_jit_lookup_host_pc(host_pc: usize, off_out: *mut usize) -> u64 {
    if let Some(eng) = ENGINE.get() {
        let (va, off) = eng.nt_table.lookup_host_pc(host_pc);
        if !off_out.is_null() {
            *off_out = off;
        }
        return va;
    }
    0
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_set_eh_hook(eh_call_fn: *mut c_void) {
    memory::EH_CALL_HOOK.store(eh_call_fn, Ordering::Release);
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_init(
    image_base: u64,
    image_bytes: *const u8,
    image_size: usize,
    cache_dir: *const c_char,
) -> i32 {
    if image_bytes.is_null() || image_size == 0 {
        return -1;
    }
    let eng = engine();
    let pe = MappedPe::from_memory(image_base, image_bytes, image_size);
    let pe_slice = core::slice::from_raw_parts(image_bytes, image_size);
    /* Hash the first executable (.text) section only so runtime IAT patching with
     * host ASLR data-import addresses never invalidates the persistent disk cache. */
    let mut hash_slice = pe_slice;
    if pe_slice.len() >= 0x40 {
        let pe_off = u32::from_le_bytes([pe_slice[0x3c], pe_slice[0x3d], pe_slice[0x3e], pe_slice[0x3f]]) as usize;
        if pe_off + 24 <= pe_slice.len() {
            let nsecs = u16::from_le_bytes([pe_slice[pe_off + 6], pe_slice[pe_off + 7]]) as usize;
            let opt_sz = u16::from_le_bytes([pe_slice[pe_off + 20], pe_slice[pe_off + 21]]) as usize;
            let sec_base = pe_off + 24 + opt_sz;
            for i in 0..nsecs {
                let so = sec_base + i * 40;
                if so + 40 > pe_slice.len() { break; }
                let ch = u32::from_le_bytes([pe_slice[so + 36], pe_slice[so + 37], pe_slice[so + 38], pe_slice[so + 39]]);
                if (ch & 0x2000_0000) != 0 {
                    let vs = u32::from_le_bytes([pe_slice[so + 8], pe_slice[so + 9], pe_slice[so + 10], pe_slice[so + 11]]) as usize;
                    let va = u32::from_le_bytes([pe_slice[so + 12], pe_slice[so + 13], pe_slice[so + 14], pe_slice[so + 15]]) as usize;
                    let end = va.saturating_add(vs).min(pe_slice.len());
                    if end > va {
                        hash_slice = &pe_slice[va..end];
                        break;
                    }
                }
            }
        }
    }
    let pe_sha16 = sha256::sha256_hex_prefix(hash_slice, 8);

    eng.nt_table.clear();
    let cache_dir_str = if !cache_dir.is_null() {
        CStr::from_ptr(cache_dir).to_str().unwrap_or("")
    } else {
        ""
    };
    let (dc, loaded) = DiskCache::open_and_load(
        cache_dir_str,
        &pe_sha16,
        image_size as u64,
        &eng.arena,
        &eng.nt_table,
    );
    eng.cache_loaded_count.store(loaded as u64, Ordering::Relaxed);
    *eng.cache.write().unwrap() = dc;

    eprintln!(
        "[jit] init base=0x{:x} size=0x{:x} code=0x{:x}..0x{:x} pdata={} eh={} cached={} sha16={}",
        pe.base,
        pe.size,
        pe.code_lo,
        pe.code_hi,
        pe.pdata.len(),
        pe.eh_funcs.len(),
        loaded,
        pe_sha16
    );
    let mut imgs = eng.images.write().unwrap();
    imgs.clear();
    imgs.push(pe);
    0
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_add_image(
    image_base: u64,
    image_bytes: *const u8,
    image_size: usize,
) -> i32 {
    if image_bytes.is_null() || image_size == 0 {
        return -1;
    }
    let eng = engine();
    let pe = MappedPe::from_memory(image_base, image_bytes, image_size);
    eprintln!(
        "[jit] add_image base=0x{:x} size=0x{:x} code=0x{:x}..0x{:x} pdata={} eh={}",
        pe.base,
        pe.size,
        pe.code_lo,
        pe.code_hi,
        pe.pdata.len(),
        pe.eh_funcs.len()
    );
    eng.images.write().unwrap().push(pe);
    0
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_call(c: *mut SeCpu, mut target: u64) -> i32 {
    if c.is_null() {
        return SE_TARGET;
    }
    let eng = engine();
    loop {
        let Some((func, has_eh)) = eng.nt_fast_lookup(target) else {
            if let Some(disp) = (*c).dispatch {
                return disp(c, target);
            }
            (*c).rip = target;
            (*c).error = SE_TARGET;
            return SE_TARGET;
        };
        let rc = invoke_jit_profiled(c, target, func, has_eh);
        if rc == SE_TAIL_PENDING && (*c).error == SE_OK {
            target = (*c).rip;
            continue;
        }
        return rc;
    }
}

/// Direct continuation entry (skips EH push since caller's landing pad is already active).
#[no_mangle]
pub unsafe extern "C" fn w64_jit_call_raw(c: *mut SeCpu, mut target: u64) -> i32 {
    if c.is_null() {
        return SE_TARGET;
    }
    let eng = engine();
    let Some((func, _)) = eng.nt_fast_lookup(target) else {
        (*c).rip = target;
        (*c).error = SE_TARGET;
        return SE_TARGET;
    };
    let mut rc = invoke_raw_profiled(c, target, func);
    while rc == SE_TAIL_PENDING && (*c).error == SE_OK {
        target = (*c).rip;
        let Some((f2, eh2)) = eng.nt_fast_lookup(target) else {
            if let Some(disp) = (*c).dispatch {
                return disp(c, target);
            }
            (*c).rip = target;
            (*c).error = SE_TARGET;
            return SE_TARGET;
        };
        rc = invoke_jit_profiled(c, target, f2, eh2);
    }
    rc
}

#[no_mangle]
pub extern "C" fn w64_jit_stats(compiled_out: *mut u64, cached_out: *mut u64) {
    let eng = engine();
    if !compiled_out.is_null() {
        unsafe { *compiled_out = eng.compiled_count.load(Ordering::Relaxed); }
    }
    if !cached_out.is_null() {
        unsafe { *cached_out = eng.cache_loaded_count.load(Ordering::Relaxed); }
    }
}

/// Flush buffered lazy-JIT cache records at lifecycle boundaries.
#[no_mangle]
pub extern "C" fn w64_jit_flush_cache() {
    let eng = engine();
    if let Ok(cache) = eng.cache.read() {
        if let Some(ref disk_cache) = *cache {
            disk_cache.flush();
        }
    }
}
