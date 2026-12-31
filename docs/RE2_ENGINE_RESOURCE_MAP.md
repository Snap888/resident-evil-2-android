# RE2.exe resource and texture-streaming map

This is a static-analysis note for the user-supplied Resident Evil 2 executable. The binary is intentionally not committed to this repository.

## Input identity

- File: **re2.exe**
- Size: 123,804,584 bytes
- SHA-256: 128ce3a6a98498cf1f693ece2e6ddcdbdd846cfdd744842750f43dfed0d00df1
- Format: PE32+ / x86-64
- Image base: 0x140000000
- SizeOfImage: 0x7731000
- Entry point: 0x143d8c82c
- .text: RVA 0x1000, virtual size 0x3e0fb47
- .pdata: RVA 0x7258000, size 0x2e6458

## Confirmed RE Engine metadata

The executable contains reflected engine types and method metadata for:

| Item | VA | RVA |
|---|---:|---:|
| via.render.TextureResource | 0x143fc4508 | 0x3fc4508 |
| getStreamingHandle | 0x143fc46c0 | 0x3fc46c0 |
| isStreaming | 0x143fc4830 | 0x3fc4830 |
| via.storage.CompressionService | 0x143ef8ec0 | 0x3ef8ec0 |
| beginDecompress | 0x143fb21b0 | 0x3fb21b0 |
| endDecompress | 0x143fb27f8 | 0x3fb27f8 |
| RangeDecompression | 0x143eddaf8 | 0x3eddaf8 |

Useful code locations identified from RIP-relative references and .pdata:

- TextureResource reflection-registration function: [0x1428912c0, 0x1428932bc). This contains type/method metadata registration, not the resource loader itself.
- A candidate reflection adapter at [0x1401d17a0, 0x1401d1837), whose relationship to CompressionService is not proven.
- endDecompress reflection wrapper begins at 0x1401d1840. These wrappers dispatch through an object/vtable; they are not proven decompression implementations and must not be patched as if they were.
- A function containing references to the RangeDecompression marker is [0x1424b26fb, 0x1424b3377). The references are used to build/hash the marker. This is a profiling/metadata clue, not proof that the function performs the decompression itself.

The CompressionService metadata contains multiple reflected overloads. The second beginDecompress occurrence is adjacent to the parameter labels compressedPtr, sizeCompressed, initDataPtr, and flag; the service also exposes CompressionServiceTicket and CompressionServiceTicketStatus metadata, plus beginCompress/endCompress. This strongly indicates an asynchronous ticket-based compression/decompression API. These are parameter-name clues only; exact C++ argument layout and ownership rules still require tracing the concrete implementation.

## Implementation implications

1. The supplied executable confirms that RE Engine has a TextureResource streaming abstraction and a CompressionService with begin/end decompression entry points.
2. getStreamingHandle is a promising source of stable per-resource identity. The metadata xref alone does not reveal a safe native interception point or prove that the handle maps one-to-one to immutable texture content.
3. beginDecompress / endDecompress are reflected service methods. Their generated wrappers dispatch virtually; a correct cache needs the concrete implementation, argument layout, output-buffer lifetime, cancellation behavior, and source-asset identity.
4. The D3D11 bridge (gfx/hp_d3d11.cpp) observes texture creation after the engine has prepared initial subresource data. Caching only there cannot truthfully claim to skip RE Engine decompression.
5. Do not add a binary patch against these addresses. The addresses are tied to this exact executable hash and the current evidence does not establish safe hook ABI/lifetime semantics.

## Reproducibility

Run the checked-in probe against a locally available copy:

    python3 tools/re2_resource_probe.py /path/to/re2.exe

The probe reads PE headers, hashes the input, finds the relevant reflected strings, scans .text for RIP-relative LEA references, and resolves containing function ranges through .pdata. It does not modify the executable.

## Next reverse-engineering target

Trace the concrete CompressionService implementation and the TextureResource.Streaming registration chain, then establish whether a streaming handle or archive-entry identity is available before decompression. Only after that can a persistent decoded-payload cache be keyed correctly and wired into the engine without changing image quality or aliasing mutable D3D11 resources.
## Second-pass call-chain trace (2026-12-28)

The reflected registration path was followed one layer farther. This narrows the interception target but still does not identify a safe decompression callback.

- The second beginDecompress metadata occurrence at 0x143fb2390 is referenced from the registration function [0x142856190, 0x14287df4f). The first occurrence at 0x143fb21b0 is referenced from [0x14289bf00, 0x1428b1054); the registration code for the first overload is also visible in [0x1428bec60, 0x1428c04c2).
- Disassembly of 0x1401d17a0 and 0x1401d1840 shows adapter-shaped code: each reads an object at incoming-argument offset +0x30, calls a helper (0x1402dd530 or 0x1402dd5d0), then stores the returned pointer at +0x38. This alone does not prove that the functions are CompressionService ticket wrappers.
- Neither adapter contains a visible decompression loop or codec dispatch. More importantly, their helper chain has not been tied to the compression service. Treating them as decompression entry points or as a decoded-payload cache boundary would be unjustified.
- The adapter helper 0x1402dd5d0 calls 0x141ddccb0, but cross-reference analysis found 519 direct callers of 0x141ddccb0, including clearly named AK MemoryMgr routines such as SetPoolName. Its code constructs/initializes a small memory-pool object and is not evidence of RE Engine decompression. The call at 0x1402dd592 / 0x1402dd62e goes through thunk 0x143d920af; PE import parsing confirms IAT RVA 0x3e11af8 is VCRUNTIME140.dll!memcpy (import index 15). These are generic memory-management/copy paths, not the CompressionService implementation.
- getStreamingHandle has xrefs in TextureResource reflection-registration functions [0x142885fc0, 0x142886654) and [0x1428b4510, 0x1428bec5e). Those xrefs establish reflected method registration, not the method body or the uniqueness/lifetime contract of its returned handle.

### Runtime interception constraint

The current lazy-JIT path does not expose a generic per-guest-function callback. w64_jit_dispatch/se_dispatch_bridge handles calls leaving guest PE code (imports, HLE sentinels, and native callbacks); guest-to-guest calls are compiled and dispatched directly by the JIT. Therefore adding an address check only to the native dispatch bridge would miss ordinary internal calls to these RE Engine methods. A correct hook needs either a verified import/service boundary that is actually reached, or a deliberate guest-code instrumentation mechanism with ABI, thread-safety, and cache-invalidation handling. No such hook has been installed.

### Decision

Do not implement decoded texture caching at the reflected wrapper layer. It would risk caching ticket objects, stale pointers, or incomplete asynchronous results. The existing .pak read cache remains the safe active optimization: it reuses compressed archive bytes and avoids repeat storage reads, but it does not bypass decompression. The previous helper-chain hypothesis is withdrawn. The next static target is to independently identify the actual reflected method function pointers in the CompressionService registration data (rather than assuming the nearby adapter addresses), then trace the concrete vtable implementation and the TextureResource streaming-handle lifetime.
## Correction from disassembly and PE import parsing (2026-12-28)

A second-pass disassembly exposed an overreach in the earlier interpretation: addresses 0x1401d17a0 and 0x1401d1840 were described as CompressionService wrappers, but the available evidence does not establish that association. Their helper path reaches generic AK memory-management code; 0x141ddccb0 is called from hundreds of sites, including AK MemoryMgr::SetPoolName. The IAT thunk at 0x143d920af is indeed VCRUNTIME140.dll!memcpy, but that only identifies the copy helper used in those generic routines.

The reflection metadata strings at 0x143fb21b0/0x143fb2390/0x143fb27f8 remain confirmed as strings/data in the executable. Their actual registered native function pointers have not yet been extracted reliably. No decompressor address, ABI, buffer ownership contract, or safe interception point is currently confirmed. Any earlier wording that implied the adapter/helper chain had reached the CompressionService implementation should be treated as superseded by this correction.

### Static evidence retained

- PE import directory: VCRUNTIME140.dll IAT begins at RVA 0x3e11a80; slot RVA 0x3e11af8 is import index 15, memcpy.
- 0x1401d17a0 range: [0x1401d17a0, 0x1401d1837); calls 0x1402dd530.
- 0x1401d1840 range: [0x1401d1840, 0x1401d18d7); calls 0x1402dd5d0.
- 0x141ddccb0 range: [0x141ddccb0, 0x141ddcd21); broad cross-reference set includes AK memory-pool setup callers.
- The safe implementation decision remains unchanged: do not add a decoded-texture cache or binary hook until the true native registration target, ABI, asynchronous completion semantics, and resource identity are proven.
## Secondary reflected-name table in writable data

A scan of the writable `.data` section found a string pool for the storage service. The namespace and type name are separate NUL-terminated entries, not one contiguous `via.storage.CompressionService` string:

- `via.storage`: VA `0x146195973` (RVA `0x6195973`).
- `CompressionService`: VA `0x1461959ab` (RVA `0x61959ab`).
- `beginCompress`: VA `0x1461e2a0d` (RVA `0x61e2a0d`).
- `rawTbl`: VA `0x1461e2a1b` (RVA `0x61e2a1b`).
- `algorithm`: VA `0x1461e2a22` (RVA `0x61e2a22`).
- `beginDecompress`: VA `0x1461e2a2c` (RVA `0x61e2a2c`).
- `compressedTbl`: VA `0x1461e2a3c` (RVA `0x61e2a3c`).
- `endCompress`: VA `0x1461e2a4a` (RVA `0x61e2a4a`).
- `endDecompress`: VA `0x1461e2a56` (RVA `0x61e2a56`).
- `isValidTicket`: VA `0x1461e2a64` (RVA `0x61e2a64`).

**Address correction:** earlier notes placed `beginCompress`, `endCompress`, and `isValidTicket` a few bytes before their actual string starts. The addresses above were recalculated from exact byte matches in the supplied PE image. They are string addresses only, never callable code addresses.

The adjacent parameter labels and ticket-method names support the interpretation that this is a reflected storage/compression API string pool. A targeted scan of aligned signed 32-bit relative fields in writable `.data` found two references into this string pool:

- Field VA `0x14610fe64` resolves (field address + 4 + signed displacement) to the `CompressionService` name at `0x1461959ab`.
- Field VA `0x146038704` resolves by the same rule to `rawTbl` at `0x1461e2a1b`.

Both fields sit in record-like data regions containing nearby small integer values and other relative offsets. This is the first concrete evidence of relative-offset metadata records pointing into the storage-service name pool. The record layout, index semantics, and relationship between these two records are not yet established. No aligned relative references to the other method-name strings were found by this targeted scan; that does not exclude unaligned references, hashes, indirect tables, or references outside `.data`.

The two referenced fields have a consistent 16-byte local shape when read as four little-endian 32-bit words:

| Field VA | word 0 | word 1 | word 2 | word 3 |
|---|---:|---:|---:|---:|
| `0x14610FE64` | `0x00085B43` (rel32 to `CompressionService`) | `0x00044A69` | `0` | `0` |
| `0x146038704` | `0x001AA313` (rel32 to `rawTbl`) | `0x0000AFD2` | `0` | `0` |

The second word behaves like a compact metadata identifier, not a native address. The full 32-bit identifier in the `CompressionService` record is `0x00044A69` (not `0x00004A69` or merely `0x4A69`). An exact 32-bit scan finds this value at the record's ID word (`0x14610FE68`) and again at `0x14661C678`. The second occurrence is embedded in a larger structured region and is a better lead for tracing how the type ID is consumed. The `rawTbl` identifier `0x0000AFD2` appears at `0x146038708`, `0x144B09878`, `0x14553EAD0`, `0x1463F3D78`, and `0x14648B998`; these occurrences span a standalone value, a parameter-ID sequence, and other structured records. Nearby structures include a sequential parameter-ID region around `0x1463F3D74` and an ID array around `0x14648B980`. These correlations support a generated reflection/metadata system with separate ID tables. They do not yet reveal the native method pointer binding, and the exact semantics of the IDs remain unproven.

The same scan confirms that the `CompressionService` name field at `0x14610FE64` is not itself reached by another aligned `.data` rel32 field. It is embedded in a larger generated metadata sequence with adjacent records (for example, the next 16-byte record begins at `0x14610FE74` and carries relative target `0x14614D487` plus identifier `0x44A70`). The method-name strings in the separate pool (`beginCompress`, `beginDecompress`, `endDecompress`, `isValidTicket`) have no aligned `.data` rel32 references to their exact string starts. This supports the interpretation that the name pool and the type/parameter records are distinct layers, but the method registration linkage is still unresolved.

A further `.data` rel32 scan found a nonzero parent reference at field VA `0x14602F4A8`: its displacement `0x00009258` resolves from field+4 to `0x146038704`, the relative-name field for `rawTbl`. The neighboring words in the parent record are `0x00009258, 0x00009259, 0, 0x0000DBA0`. This gives one concrete upstream reference into the parameter metadata area. The apparent zero-displacement hit at `0x146038700` is just a field whose field+4 equals the next word and is not treated as a meaningful pointer.

The full type identifier `0x00044A69` also occurs at `0x14661C678`; surrounding words are structured numeric metadata, not a direct executable pointer. No callable code pointer or method-table entry has been derived from this identifier yet.

The probe now prints the four 32-bit words following each discovered relative reference so future EXE revisions can compare record shape without manually dumping bytes. This is still read-only static analysis; no game executable or proprietary binary is added to the repository.

The name-pool strings are therefore no longer merely isolated labels: at least the type name and `rawTbl` parameter name are referenced by relative-offset fields. However, these are metadata references, not native function pointers. The table remains an incomplete descriptor lead, not a recovered method table or safe hook point.

### Cross-section xref audit correction (2026-12-28)

An expanded scan across all PE sections found two instruction-aligned RIP-relative LEA references to the `.rdata` occurrence of the `beginCompress` string at `0x143FB1AE0`, both inside the same native function range `[0x1428BEC60, 0x1428C04C2)`. Disassembly shows the LEA at `0x1428BEDB9` passes the string address as an argument to a helper at `0x1425DBC40`; the surrounding function is identified by the available COFF symbol data as an AK `WriteBytesMem` routine and constructs several unrelated named serialization fields. This is not evidence of `via.storage.CompressionService` method registration. A second apparent xref at `0x141FB1DD0` was a byte-pattern false positive inside another instruction and is discarded. No instruction-aligned code references to the `.data` method-name entries (`beginCompress`, `beginDecompress`, `endCompress`, `endDecompress`, `isValidTicket`) were confirmed by this pass. The `endDecompress` address in `.rdata` also has no confirmed code xref. Therefore the cross-section scan has not recovered a CompressionService native method pointer or registration call.


### Next descriptor-recovery step

Recover the metadata structure that references this `.data` name table: identify nearby aligned pointer/relative-offset fields, find code that consumes the descriptor, and trace the registration call that binds each method name to its native entry point. Do not infer method pointer order from the string order alone; generated metadata may store overload arrays and callable thunks separately.


## PE structure and runtime-function inventory (2026-12-31)

A second pass parsed the PE directories, import tables, delay-import descriptors, and x64 exception directory from the exact SHA-256 above.

- PE timestamp: 2021-01-27 (raw COFF timestamp 1611744412).
- Seven sections: .text virtual size 0x3e0fb47 (~62.0 MiB), .rdata 0xa6f504 (~10.4 MiB), .data 0x29d6818 (~41.8 MiB), .pdata 0x2e6458 (3,040,344 bytes), plus _RDATA, .rsrc, and .reloc.
- The x64 exception directory contains **253,362 12-byte RUNTIME_FUNCTION entries**. Their function-span distribution is highly skewed: median 80 bytes, p90 327 bytes, p99 2,057 bytes, maximum 352,812 bytes. The summed spans are 62,678,873 bytes; do not interpret this as unique executable coverage because entries can be adjacent and unwind metadata does not describe every possible leaf/thunk in a universal way.
- The CodeView record identifies a PDB named runtime_il2cpp.pdb (age 1; embedded build path D:\ReEngine\ReEngine\bin\Master\runtime_il2cpp.pdb). The PDB itself is not present, so private/public symbol names cannot be recovered from this record alone.
- Ordinary import table: 35 DLL descriptors, 514 named imports, and 28 ordinal imports. Core graphics imports include d3d11.dll!D3D11CreateDevice and dxgi.dll!CreateDXGIFactory1. Other groups include Media Foundation, DInput8/XInput, WinHTTP/Winsock, HID/SetupAPI, Win32 window/input, CRT, and AMD AGS.
- Delay imports are steam_api64.dll and d3d12.dll. This is evidence that these modules are delay-loaded, not evidence that every launch calls them. AMD AGS has both DX11 and DX12 entry points, including UAV-overlap/depth-bounds and multi-draw extension APIs; preserve optional/fallback behavior rather than making AGS mandatory.

### Optimization implications

1. Use the 253,362 unwind entries as high-confidence function-boundary seeds for AOT analysis, but **do not eagerly compile every entry**. The size distribution includes tiny stubs and very large ranges; prioritize functions observed in runtime profiles, startup/resource-loading call chains, and frequently hit JIT blocks. Keep a bounded background precompile queue and a cold-function fallback to Lazy JIT.
2. Extend the existing AOT probe to report function-size buckets, overlapping/invalid ranges, chained unwind records, and coverage gaps. Validate that generated entry points preserve unwind/exception semantics before using these boundaries to generate executable code.
3. Keep D3D11 as the primary graphics import path in this executable. Treat D3D12 and Steam as delay-loaded compatibility surfaces; implement their loader/API contracts only where runtime traces show calls.
4. The binary's via.render.TextureResource / via.storage.CompressionService metadata remains the strongest route to a true pre-decompression texture cache. The current D3D11 cache still sees prepared initial data, so it can avoid duplicate resource creation/upload but cannot skip engine decompression. A safe persistent cache still needs a stable source-asset key, exact decompressor ABI, output lifetime, and cancellation semantics.
5. PAK-cache hit rates around 6–8% in the supplied runtime logs do not justify increasing its 96 MiB quota. Add read-size/byte/time and per-file locality telemetry first; then tune the 32 KiB–1 MiB admission window against observed RE2 read patterns. The existing two demand workers plus one idle-only readahead worker should remain bounded until queue wait and storage latency are measured.

These findings are static-analysis facts and implementation priorities, not runtime performance claims.
