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
- beginDecompress reflection wrapper: [0x1401d17a0, 0x1401d1837).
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
- The first overload registers the reflected wrapper at 0x1401d17a0. The wrapper reads a service/argument object through the incoming object at +0x30, calls helper 0x1402dd530, and writes the returned internal object into the incoming object at +0x38. The adjacent wrapper at 0x1401d1840 follows the same broad ticket-wrapper pattern through helper 0x1402dd5d0.
- These wrappers do not contain a decompression loop, codec dispatch, or destination-buffer copy. They are generated/reflection-facing adapters around internal service state. Hooking either wrapper would therefore cache a ticket/dispatch object, not the decoded texture payload.
- The helper path reaches a large engine service implementation (including 0x141ddccb0) and an indirect import thunk at 0x143d920af. The thunk jumps through the image IAT; the concrete target is resolved by the Windows loader and is not statically named in this executable's disassembly. This is a stronger next target than the reflection wrappers, but the import target and the object layout must be resolved before any interception.
- getStreamingHandle has xrefs in TextureResource reflection-registration functions [0x142885fc0, 0x142886654) and [0x1428b4510, 0x1428bec5e). Those xrefs establish reflected method registration, not the method body or the uniqueness/lifetime contract of its returned handle.

### Runtime interception constraint

The current lazy-JIT path does not expose a generic per-guest-function callback. w64_jit_dispatch/se_dispatch_bridge handles calls leaving guest PE code (imports, HLE sentinels, and native callbacks); guest-to-guest calls are compiled and dispatched directly by the JIT. Therefore adding an address check only to the native dispatch bridge would miss ordinary internal calls to these RE Engine methods. A correct hook needs either a verified import/service boundary that is actually reached, or a deliberate guest-code instrumentation mechanism with ABI, thread-safety, and cache-invalidation handling. No such hook has been installed.

### Decision

Do not implement decoded texture caching at the reflected wrapper layer. It would risk caching ticket objects, stale pointers, or incomplete asynchronous results. The existing .pak read cache remains the safe active optimization: it reuses compressed archive bytes and avoids repeat storage reads, but it does not bypass decompression. The next static target is the IAT slot behind 0x143d920af and the concrete implementation reached by the service helper, followed by validation of the TextureResource streaming-handle lifetime.
