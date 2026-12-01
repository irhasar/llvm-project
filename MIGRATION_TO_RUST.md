# Incremental migration of LLVM components to Rust

This document describes an experiment in porting LLVM components to Rust one at
a time, without a flag day and without making the Rust toolchain a hard
dependency of the build. The Phase 1 `lib/Support` slices are implemented and
verified, and Phase 2 started with `llvm/lib/Demangle/RustDemangle.cpp` and
`llvm/lib/Demangle/DLangDemangle.cpp`; the remaining phases below are the plan.

## Goals and non-goals

Goals:

* Replace individual, self-contained components with Rust implementations that
  are bit-for-bit compatible with the C++ they replace.
* Keep every step independently revertible, reviewable, and off by default.
* Keep the C++ ABI stable: callers of `llvm/Support/*.h` must not notice.
* Long-term, build a Rust-native LLVM core compatible at the textual IR,
  bitcode, object, debug-info, command-line, and LLVM-C levels. This is
  Track B; it uses C++ LLVM as the bootstrap and differential oracle and does
  not replace Track A or change the default build.

Non-goals (for now):

* Rewriting the IR, the code generator, or the target backends as part of
  Track A. Those are data-structure-heavy and dominated by C++ template use;
  they are the last candidates, not the first.
* A flag-day rewrite of the whole project. Track B is a gated, long-term
  clean-room effort, not a replacement for the incremental production path.
* Introducing Rust into the bootstrap path. Building LLVM with a Rust compiler
  remains optional.
* A mixed-language build for downstream consumers that do not opt in.

## Ground rules for the FFI boundary

1. Only `extern "C"` functions cross the boundary. No Rust `struct`, `enum`,
   `Result`, `Option`, `String`, or `Vec` appears in a signature.
2. Data is passed as `(pointer, length)` or fixed-size byte arrays. The C++
   caller owns all memory; Rust only reads inputs and writes caller-provided
   output buffers.
3. Panics abort. Crates are `no_std` where possible, built with
   `panic = "abort"`, and install an aborting `#[panic_handler]`. Unwinding
   across an FFI frame is never allowed.
4. No global mutable state, no thread-local storage, and no allocation unless
   the C++ side already allocated. This keeps the port compatible with LLVM's
   existing threading and allocator assumptions. The exceptions are write-once,
   relaxed atomic caches of the CPU feature checks used to pick
   runtime-dispatched paths (SSSE3, SHA-NI, BMI1/BMI2, AVX2, AVX-512); they are idempotent and
   thread-safe.
5. Symbol names are prefixed with the component: `llvm_<component>_<function>`.
6. Every crate carries the LLVM license header and
   `license = "Apache-2.0 WITH LLVM-exception"` in `Cargo.toml`.
7. Third-party crates are not pulled from crates.io at build time. If a
   dependency is unavoidable it is vendored under `third-party/` and reviewed
   like any other LLVM dependency.

## Build integration

`llvm/cmake/modules/AddRustLibrary.cmake` provides
`add_llvm_rust_staticlib(<target> <manifest>)`. It:

* locates `cargo` (or `LLVM_RUST_CARGO_EXECUTABLE`),
* builds the crate into the CMake binary tree with `--release --locked`,
* records a per-configuration `build-<CONFIG>.stamp` so Debug and Release do
  not share build freshness,
* records the staged archive hash separately, so unchanged content does not
  relink dependents,
* stages a restorable archive atomically: the copy goes to a temporary file
  and is renamed only after it completes, so an interrupted restore cannot
  leave a partial archive. A staging stamp records the copy run, so a
  byte-identical Cargo rebuild does not recopy on later builds; a Make target
  restores a deleted or truncated staged archive without rerunning Cargo. If
  the Cargo output is gone, the staged archive is accepted only when its hash
  matches the content stamp.
* exposes the archive as a `STATIC IMPORTED` target that components link,
* on Ninja, records the archive in `INTERFACE_LINK_DEPENDS` instead of adding a
  target-level dependency. CMake otherwise makes every C++ object in a
  consumer wait for Cargo; the link-only form lets Cargo overlap the C++
  compile. Makefile and IDE generators keep the target dependency.
* stages the archive from both `install-<component>` and
  `install-<component>-stripped`, and provides `<component>-rust` for direct
  `cmake --install` users. A static component archives its C++ objects without
  a final link, so build both `<component>` and `<component>-rust` before a
  direct component install.
* touches the content stamp when the archive hash is unchanged, so Make does
  not rehash the archive on every build after a Cargo run with identical output.

Crates live next to the component they replace
(`llvm/lib/<Component>/rust/<crate>/`), and their `Cargo.lock` is committed.
All crates use edition 2024 (`rust-version = "1.85"`) with `no_std`,
`panic = "abort"`, fat LTO and one codegen unit for the staticlib. Standalone
experiments may disable LTO; see the build-mode policy below.
`rust-toolchain.toml` pins stable Rust 1.100.0. CI runs the crate tests,
clippy, and rustfmt with both 1.100.0 and `nightly-2026-11-23`, so nightly
compatibility stays visible without making nightly the default.
Each component is gated behind its own `LLVM_ENABLE_RUST_<COMPONENT>` option,
defaulting to `OFF`.

Known limitation: cross-compiling needs an explicit `--target` mapping that the
helper does not implement yet. Until then, Rust ports are only built for
native configurations.

## Direction and build-mode policy

The crates are already pure Rust. The C ABI staticlib is only the integration
boundary with LLVM's C++ callers, not a temporary half-Rust implementation.
The direction is therefore not "pure Rust versus wrapper" inside a crate, but
"who calls the crate":

* LLVM C++ integration keeps the C ABI staticlib. Treat that boundary as
  permanent: C++ owns the public API, ABI, and memory; Rust owns the leaf
  algorithm.
* Pure Rust from the start is for new tools or libraries whose callers are all
  Rust. It is not a way to replace an existing C++ entry point.
* A later Rust-only caller is possible without rewriting the algorithm: keep
  the core in safe Rust and keep the C ABI adapter thin. Do not put logic in the
  C++ wrapper, and do not leak LLVM types into the core.
* Do not port a component until its ownership, error, and allocation rules fit
  the C ABI. Object readers, IR, and codegen are not leaf components.

Build modes by artifact:

| Artifact | Release profile | LTO | codegen-units | incremental |
| --- | --- | --- | --- | --- |
| LLVM staticlib | `opt-level=3`, `panic=abort` | fat | 1 | off |
| Small Rust standalone | `opt-level=3` | off | 1 | off |
| Large Rust standalone | `opt-level=3` | thin first, fat if measured | 1 | off |
| StringExtras staticlib | `opt-level=s` | fat | 1 | off |
| StringRef staticlib | `opt-level=s` | fat | 1 | off |
| Development/test | dev profile | off | default | on |

LTO on the staticlib reduced the measured archive from about 8.1 MiB to
5.05 MiB without changing measured runtime; disabling it makes the archive
larger. StringExtras and StringRef are the staticlibs at `opt-level=s`: at
`opt-level=3` their stripped stable tests grew by 4,088 and 4,096 bytes even
though the Rust FDEs were retained, while `s` returns them to parity (-8 and 0
bytes) and keeps every measured operation faster than C++.

For standalone binaries the opposite holds: LTO rebuilds the standard library
at link time and raised the VersionTuple build from about 0.23 s to 2.55 s
with no runtime gain. Do not use one profile for both artifact types.

Full LLVM LTO is not enabled yet. Individual Rust ports now provide a weak
`rust_eh_personality` for debug-assertion archives, but a whole-LLVM fat-LTO
link has not been measured. Thin LTO links and was measured on the
NativeFormatting archive. Keep full LLVM LTO off for builds that enable a Rust
port until the whole-program link is tested.

Archive size is not binary size. A Rust staticlib carries `core`,
`compiler_builtins`, and debug sections; the linker removes unused members from
the final binary. Compare final linked binaries and installed payloads first,
and report the archive separately. For release packaging, consider
`strip --strip-debug` on the Rust archive; it reduced the VersionTuple archive
from 5.05 MiB to 2.52 MiB and still linked a 25.6 KiB wrapper binary.
`compiler_builtins` is Rust's `libgcc`/`compiler-rt` equivalent and cannot be
dropped blindly.

The measurement gate follows that distinction: runtime, peak RSS, compile time,
and final linked binary remain per-component gates; archive and install payload
are recorded and reviewed separately. A component that is larger only as an
archive, but not in the final binary, is not rejected on the archive number
alone. Keep every `LLVM_ENABLE_RUST_*` option default `OFF` with the C++
fallback available.

## Track B: long-term Rust LLVM core

Track A stays the production path. Track B is a separate clean-room effort for
a Rust-native LLVM core; it must not change the default build, the existing
`LLVM_ENABLE_RUST_*` switches, or the C++ fallback.

Scope for the first Track B program is LLVM core: `llvm/lib` and `llvm/tools`,
starting with X86. LLD, compiler-rt, libc, libunwind, and upstream Clang/LLDB
are later or separate programs, not part of the first rewrite.

The compatibility contract is textual IR, bitcode, object files, DWARF,
command-line tools, and LLVM-C. Full C++ API/ABI compatibility is not promised;
if it becomes mandatory, the C ABI wrapper path is the supported answer.
Track B is Rust-native from the start: no C++ wrapper inside the core, arena
and index based IR instead of intrusive C++ pointers, `Result` based errors,
and `unsafe` isolated behind small audited modules. C++ LLVM remains the
differential oracle and the bootstrap.

Bootstrap is staged. C++ LLVM is stage 0 and builds the first Rust LLVM;
self-hosting `rustc` on Rust LLVM is a later gate, not a prerequisite. Do not
make the default `rustc` depend on Rust LLVM until stage 1 and stage 2 are
reproducible and pass the compatibility suite.

The first vertical slice is textual IR parse/print plus bitcode round-trip,
then object/MC and an X86 `llc` subset. Do not start with CodeGen or the target
backends. Restore or vendor the upstream `llvm/test` suite before making parity
claims; this fork does not carry `llvm/test` or `llvm/docs`.

Track B starts in a separate `llvm-rust/` workspace and runs as a 3-6 month
feasibility spike with explicit go/no-go gates. Detailed Track B instructions
live on the `rust-migration-track-b` branch.

## Phases

### Phase 0 - infrastructure and pilot (done)

* `AddRustLibrary.cmake`, `LLVM_ENABLE_RUST_SIPHASH`, and the first crate.
* `SipHash.cpp` dispatches to Rust behind the existing `LLVM_ABI` entry points.
* Differential and golden tests wired into the build.

### Phase 1 - pure leaf functions in lib/Support (in progress)

Done: `CRC.cpp` (`LLVM_ENABLE_RUST_CRC`, up to 104x faster than the C++ fallback),
`MD5.cpp` (`LLVM_ENABLE_RUST_MD5`), `SHA1.cpp` (`LLVM_ENABLE_RUST_SHA1`),
`SHA256.cpp` (`LLVM_ENABLE_RUST_SHA256`), `Base64.cpp`
(`LLVM_ENABLE_RUST_BASE64`), `ConvertUTF.cpp`
(`LLVM_ENABLE_RUST_CONVERTUTF`), `ConvertEBCDIC.cpp`
(`LLVM_ENABLE_RUST_CONVERTEBCDIC`), `xxhash.cpp`
(`LLVM_ENABLE_RUST_XXHASH`), `DJB.cpp` (`LLVM_ENABLE_RUST_DJB`),
`VersionTuple.cpp` (`LLVM_ENABLE_RUST_VERSIONTUPLE`),
`OptionStrCmp.cpp` (`LLVM_ENABLE_RUST_OPTIONSTRCMP`), the integer/hex core
of `NativeFormatting.cpp` (`LLVM_ENABLE_RUST_NATIVEFORMATTING`), Unicode
simple case folding (`LLVM_ENABLE_RUST_UNICODE`), and the StringExtras
camel/snake case conversions, tokenization, and its escaped/HTML/lowercase/percent printers
(`LLVM_ENABLE_RUST_STRINGEXTRAS`), plus `line_iterator::advance`
(`LLVM_ENABLE_RUST_LINEITERATOR`), the LEB128 size helpers
(`LLVM_ENABLE_RUST_LEB128`), allocation tokens
(`LLVM_ENABLE_RUST_ALLOCTOKEN`), and `StringRef` ASCII case conversion plus
`find_first_of`, `find_first_not_of`, `find_last_of`, `find_last_not_of`,
`edit_distance`, and `edit_distance_insensitive` (`LLVM_ENABLE_RUST_STRINGREF`).
Selection criteria: small, deterministic,
byte-buffer in / byte-buffer out, no LLVM types in the interface, existing unit
tests.

`Base64` needed one structural concession: `encodeBase64` is a template in the
public header, so its body cannot be swapped per translation unit without the
option's define leaking into every consumer. The template now resizes the
result string and calls the exported `llvm_base64_encode` symbol. `Base64.cpp`
always defines that symbol, using the original scalar loop when the Rust crate
is off and forwarding to the separately named `llvm_base64_encode_rust` when it
is on. Keeping the `LLVM_ABI`-annotated definition in C++ also keeps the symbol
exported from Windows DLL builds. The public API and the output are unchanged.
The cost when the option is off is one out-of-line call per `encodeBase64`
invocation instead of an inlined loop.

The Rust encoder uses an AVX-512 VBMI path when available: a 24-byte chunk is
loaded under a mask, spread into eight 64-bit lanes, and `vpmultishiftqb`
extracts the four 6-bit fields per lane. The AVX-512 decoder handles 64
characters into 48 bytes per iteration: `vpermi2b` maps ASCII to six-bit
values, `vpmaddubsw`/`vpmaddwd` pack four values into 24 bits, and `vpermb`
compacts the result. The translation, weight, and compaction constants are
hoisted out of the block loop. Any invalid byte falls back to the scalar
decoder, which reports the exact bad index and partial output. CPUs without AVX-512 use the
SSSE3 path (12 bytes into 16 characters per iteration), and the scalar loop is
the final fallback. The public wrapper
validates before sizing the output, so invalid input never allocates the
maximum decoded length and keeps the same partial output as the C++ loop. It
reproduces the C++ `=` placement rules and the same partial output on error.
On this Zen 4 host at `-O3` versus `-C opt-level=3`, encoding is at parity to
1.1x faster at 12 bytes, 2.0x at 48 bytes, 5.1x at 192 bytes, 8.5x at 768
bytes, 11.0x at 64 KiB, and 10.3x at 1 MiB. The differential target links
`LLVMSupport` and calls the real
`llvm::decodeBase64`, so its correctness sweep covers the public wrapper. The
throughput table times the public path, which is 3.0x to 72x faster for decode
across the same range.
`llvm/lib/Support/rust/base64/test/differential.cpp` carries the reference
implementations and both the single-pass and public-path throughput rows.

The NativeFormatting port replaces only the decimal/hex digit conversion in
`llvm/lib/Support/NativeFormatting.cpp`; the C++ wrapper keeps the
`raw_ostream` writes, sign handling, minimum-width padding, and the unchanged
`write_double` path. The crate exports two buffer-oriented C ABI functions:
`llvm_nativeformatting_format_decimal(value, grouping, out, cap)` and
`llvm_nativeformatting_format_hex(value, upper, prefix, width, out, cap)`.
Decimal conversion uses a two-digit lookup table, and hex conversion consumes
eight nibbles per iteration with a 256-entry byte-to-two-hex-digits table. The
C++ wrapper still allocates only a 128-byte stack buffer, so the option does not
change allocation behavior. The archive is part of the LLVMSupport install
component, `llvm-config --link-static --libs --system-libs support` emits
`-lllvm_nativeformatting`, and `LLVMConfig.cmake` exports the
`llvm_nativeformatting` imported target for CMake consumers.

Correctness coverage:

* Six crate tests cover zero, 32/64-bit edges, grouping, prefix/width, the
  short-buffer contract, and the safe `MaybeUninit` core against the C ABI
  adapter.
* `llvm-rust-nativeformatting-differential` checks the edge corpus and 200,000
  random values against an independent C++ reference: 0 mismatches.
* `llvm-nativeformatting-stable` checks the public C++ API with the option on
  and off, including `write_double`.

Measured on this Zen 4 host with `g++ -O3` against `-C opt-level=3`, generic
x86-64 on both sides, five pinned runs (`taskset -c 0`) over four million
full-width 64-bit values through the public C++ API, median (min-max) ns/op:

| Operation | C++ | Rust | Rust speedup |
|-----------|-----|------|--------------|
| Decimal integer | 34.65 (34.41-34.76) | 21.88 (21.53-24.07) | 1.58x |
| Grouped integer | 68.26 (68.06-72.83) | 27.50 (27.20-28.55) | 2.48x |
| Hex, width 16 | 13.14 (13.01-13.65) | 11.28 (11.26-11.80) | 1.17x |

The wall/user/sys columns sum the per-operation medians, and their ranges sum
the per-operation minima and maxima. Peak RSS is the maximum per-operation
peak, not a sum; sequential processes do not share a peak:

| Backend | Wall ms | User ms | Sys ms | Peak RSS MiB |
|---------|---------|---------|--------|--------------|
| C++ | 464.17 (461.95-484.96) | 462.26 (458.68-482.02) | 3.00 (0.00-4.01) | 3.62 (3.50-3.75) |
| Rust | 242.63 (239.93-257.65) | 240.56 (236.64-252.89) | 2.03 (1.00-5.00) | 3.75 (3.50-3.75) |

Compile rows are five pinned runs. C++ is the fallback build (option `OFF`)
and has no incremental cache, so its incremental row repeats the full compile;
the Rust total sums the crate build and the C++ wrapper compiled with the
option `ON`. Peak RSS in the total rows is the larger component peak, not a
sum:

| Backend | Mode | Wall ms | User ms | Sys ms | Peak RSS MiB | Object/archive bytes |
|---------|------|---------|---------|--------|--------------|----------------------|
| C++ | clean | 632.69 (629.96-649.06) | 548.93 (541.49-555.87) | 88.11 (80.95-100.14) | 128.13 (127.98-128.21) | 13,208 |
| C++ | incremental | 635.61 (632.57-655.84) | 539.80 (529.35-550.82) | 101.21 (90.17-104.91) | 128.02 (127.81-128.11) | 13,208 |
| Rust crate | clean | 205.67 (203.22-207.72) | 130.18 (123.39-135.19) | 78.50 (72.41-83.55) | 115.60 (115.56-115.68) | 5,056,024 |
| Rust crate | incremental | 177.63 (175.60-181.72) | 125.39 (121.52-131.89) | 53.94 (52.01-59.65) | 115.59 (115.51-115.68) | 5,056,024 |
| C++ wrapper (Rust ON) | clean | 622.39 (611.92-626.95) | 527.30 (516.38-535.37) | 89.43 (85.81-106.91) | 126.44 (126.28-126.50) | 13,352 |
| Rust total | clean | 828.06 (815.14-834.67) | 657.48 | 167.93 | 126.44 (126.28-126.50) | 5,056,024 + 13,352 |
| Rust total | incremental | 800.02 (787.52-808.67) | 652.69 | 143.36 | 126.44 (126.28-126.50) | 5,056,024 + 13,352 |

Those totals add separate process wall times. The Ninja graph does not
serialize them: with the link-only dependency, Cargo overlaps the C++ compile
and link. Rebuilding `llvm-min-tblgen` after touching `NativeFormatting.cpp`
and the crate, five runs pinned to CPU set 0-3, measured:

| Backend | Runs (s) | Median |
|---------|----------|--------|
| C++ | 1.044 / 1.041 / 0.999 / 1.014 / 1.021 | 1.021 |
| Rust | 1.012 / 0.984 / 1.040 / 1.015 / 1.024 | 1.015 |

That is parity and inside the 10% compile gate for this incremental consumer
rebuild. The process sum above is retained as the worst-case cost; a full
clean `LLVMSupport` rebuild was not run.

`AddRustLibrary` strips debug sections from the staged copy with
`strip --strip-debug`, reducing the 5,056,024-byte archive to 2,522,592 bytes.
The linked stable test grew from 1,564,480 to 1,576,248 bytes (+11,768 bytes,
+0.75%). A representative consumer, `llvm-min-tblgen`, grew from 1,796,632 to
1,805,496 bytes (+8,864 bytes, +0.49%) and does reference
`llvm_nativeformatting_format_decimal` and `llvm_nativeformatting_format_hex`.
The strict no-growth target still misses, so the port remains opt-in and is not
claimed as a gate-clearing result; the delta is inside the 2% justification
budget.

Rejected size and profile variants, recorded so they are not retried blindly:

* `-C opt-level=2`: stable test 1,573,024 bytes (+0.55%); 19.0 ns integer,
  30.7 ns grouped, 11.2 ns hex. Still faster than C++ (27.8/62.5/12.9 ns) but
  does not reach zero growth and gives up default throughput.
* `-C opt-level=s`: same 1,573,024-byte result; grouped throughput falls to
  about 32 ns, so `opt-level=2` is strictly better at that size.
* `-C opt-level=1`: 1,594,504 bytes (+1.92%); integer is only at parity
  (27.5 ns against 27.8 ns), so it misses the runtime gate.
* `--gc-sections` on both test links: 67,848 against 63,432 bytes (+6.96%
  relative). LLD ICF: 1,523,720 against 1,515,592 bytes (+0.54%). Neither
  removes the delta.
* Thin LTO: 1,599,488 bytes (+2.24%). No LTO: 2,442,744 bytes (+56%) and the
  link additionally needs a `rust_eh_personality` shim.
* A single-loop VersionTuple parser: 0.93x-0.97x against the C++ reference,
  slower than the unrolled parser that ships.

## Measurement policy

Throughput alone is not a migration result. Every new comparison records both
backends with the same optimization level and corpus:

- Compile: clean and incremental wall time, user/system CPU, peak RSS,
  object/archive bytes, and final linked binary bytes.
- Runtime: wall time, user/system CPU, peak RSS, throughput, and code size or
  instruction counts where relevant.
- Five or more repetitions, CPU affinity (`taskset -c 0`), warmup, and
  median/min-max. A large static Rust archive is reported separately from the
  linked binary because linker garbage collection removes most unused archive
  members.
- Toolchain caveat: `cargo build` uses the installed `rustc`'s bundled LLVM
  (currently 23.1.6), not the LLVM built from this repository. The C++ side is
  GCC 14.2. The repository's LLVM processes Rust-emitted IR only in the
  explicit `llc` experiments. The comparison is cross-compiler, not same-LLVM
  codegen.

`llvm/utils/rust-migration/bench_metrics.py` measures a command with `wait4`.
On Linux it builds and probes `measure_exec.c` in a temporary directory, a
small launcher that forks a distinct benchmark child, so `ru_maxrss` does not
include Python's pre-exec resident pages. The launcher is verified against
`/proc/self/status`: the floor is about 1.3-1.8 MiB instead of Python's ~15 MiB.
If the temporary directory is on a `noexec` mount, `auto` falls back to
`wait4` with a warning; `--rss-backend=launcher` fails instead of running
without measurements. The temporary directory is removed after every run.
Report the resulting RSS floor and median/min-max values for wall, user, and
system time.

```sh
python3 llvm/utils/rust-migration/bench_metrics.py \
  --label rust-runtime --repeat 5 -- \
  taskset -c 0 ./build/bin/llvm-rust-convertebcdic-differential \
  --no-checks --bench-backend=rust
```

The differential harnesses accept `--no-checks --bench-backend=cpp|rust` so
process CPU and RSS can be compared without running the fuzz checks in the
measured process. Artifact paths are resolved against `--cwd` when supplied.

Measured on this Zen 4 host, `g++ -O3` against `-C opt-level=3`, both on the
generic x86-64 target unless noted:

| Component       | Rust vs C++                                   |
|-----------------|-----------------------------------------------|
| CRC-32          | 103.7x vs the byte loop, 21.3x vs slicing-by-8 |
| SHA-1           | 1.9x (SHA-NI), 1.04-1.09x (scalar BMI2)       |
| SHA-256         | 4.1x (SHA-NI path)                            |
| Base64 encode   | 1.0-1.1x at 12 B, 2.0x at 48 B, 5.1x at 192 B, 8.5x at 768 B, 11.0x at 64 KiB, 10.3x at 1 MiB |
| Base64 decode   | 3.0x at 12 B, 4.2x at 48 B, 12x at 192 B, 32x at 768 B, 60x at 4 KiB, 72x at 64 KiB, 70x at 1 MiB |
| MD5             | 1.03x to 1.13x (LEA asm + BMI1/BMI2 path)     |
| ConvertUTF      | 3.2-74x UTF-8->UTF-16 ASCII, 2.1-37x UTF-8->UTF-32 ASCII, 1.8-25x UTF-16->UTF-8 ASCII; 10.5-13.4x large UTF-16->UTF-32 ASCII, 9.9-12.3x large UTF-32->UTF-16 ASCII; 1.2-1.5x mixed; 12x `isLegalUTF8String` |
| ConvertEBCDIC   | 1.70x UTF-8 output, 2.0x EBCDIC output, 6.3x on GOFF ASCII names |
| xxHash 64-bit   | 0.99x at 12 B, 1.1x at 48 B, 2.5x at 768 B, 3.5x at 1 MiB |
| xxHash 128-bit  | 1.04x at 12 B, 1.2x at 48 B, 2.3x at 768 B, 3.5x at 1 MiB |
| NativeFormatting| 1.58x decimal, 2.48x grouped, 1.17x hex (public path) |
| StringExtras    | 2.17x camel-to-snake, 1.62x snake-to-camel, 1.16x/1.27x getToken, 1.38x/1.30x split, 2.89x escaped, 2.25x HTML, 3.84x lowercase, 3.07x percent |
| line_iterator   | 1.57x short lines, 6.78x 4 KiB lines (AVX2 newline/NUL scan) |
| LEB128 sizes    | 2.69x ULEB128, 2.63x SLEB128 (branchless bit-length formula) |
| AllocToken      | 1.09x (SipHash-bound; power-of-two modulo fast path) |
| StringRef       | 1.34x lower, 1.25x upper, 9.74x `find_first_of` on long delimiter-free scans; 1.27x/2.36x/5.41x/11.52x `edit_distance` at 8/16/32/64 B; 31-373x `find` for 2-64 B needles; 15.9-129x case-insensitive `find`/`rfind`; 32.6-34.3x case-insensitive compare/prefix/suffix; 89-99x `rfind` on long misses/starts; 14-21x `compare_numeric` on long digit runs; 3.8-329x `count`; 16-18x integer parsing on 64 KiB zero runs |
| DivisionByConstantInfo | 5.8-6.2x signed, 10.0-11.2x unsigned, 10.1-10.9x widened, and 6.5-6.9x leading-zero unsigned; +4.0 KiB fully stripped because the `APInt` fallbacks remain |

MD5 initially lost to GCC at the generic target (0.83x). LLVM's reassociation
moved the round constant to the end of `a + f + x + t`, leaving three register
operands for the backend, while GCC folded `a + x + t` into one LEA
(base + index + displacement) and added `f` separately. The crate now emits
that LEA explicitly with a small `asm!` block, which brings the generic body to
parity, and adds a `#[target_feature(enable = "bmi1,bmi2")]` body selected by
CPUID so `rorx` and `andn` are used when the CPU has them. On this Zen 4 host
the dispatched body is 1.03x to 1.13x faster than the C++ reference; the
generic body is 0.99x to 1.07x (parity to slightly faster). The `asm!` path is
x86-64 only; other targets use the pure-Rust grouping. The crate tests
compare the generic and BMI bodies bit for bit.

The only remaining sub-1.0 rows are xxHash 64-bit at 12 bytes (0.99x-1.03x,
parity), UTF-16 -> UTF-8 mixed at 16-64 units (0.96x-1.01x), and the exact-size
UTF-32 -> UTF-16 path at 16 units (0.98x); these are small-input overhead. The
default SHA-NI path is 1.9x faster and the scalar SHA-1 path is now 1.04-1.09x.
SipHash is at parity under generic codegen (0.99x-1.03x) and 5-9% faster with
`-C target-cpu=native`.

The point of this phase is volume: prove that the plumbing works for many small
crates, and settle conventions (error reporting via return codes, output buffer
sizes, debug info) before touching anything structural.

### Phase 2 - demanglers (in progress)

The first Phase 2 port is `llvm/lib/Demangle/RustDemangle.cpp` behind
`LLVM_ENABLE_RUST_RUSTDEMANGLE` (default `OFF`). The crate lives in
`llvm/lib/Demangle/rust/rustdemangle` and follows the same rules as the
`lib/Support` ports: `no_std`, no dependencies, `panic = "abort"`, and a
committed `Cargo.lock`.

The Rust entry point is
`llvm_rustdemangle_demangle(input, input_len, uint8_t **output) -> isize`.
Unlike the byte-buffer ports, it owns the output allocation: it grows a buffer
with `realloc`, returns its length, and leaves the pointer for the C++ caller to
release with `std::free`. That matches the existing `llvm::rustDemangle`
contract, which returns a malloc'd NUL-terminated string. `RustDemangle.cpp`
becomes a thin wrapper when the option is on; the original C++ implementation
remains in the `#else` branch and is still the reference used by the
differential test.

Correctness coverage:

* `cargo test` runs four golden groups, a suffix-dot scan test, a punycode
  identifier, and a `.llvm.<hash>` suffix.
* `llvm-rust-rustdemangle-differential` demangles 205 real `libstd` symbols
  extracted from the toolchain's `libstd-*.rlib`, then 50,000 random byte
  strings and 50,000 mutations of the corpus. Both backends must agree on
  success, failure, and the exact output.
* `llvm-rustdemangle-stable` contains the same golden vectors and runs with the
  option on and off, so the C++ and Rust backends are checked against identical
  expected values.

The corpus and the differential test are the performance harness. Three
changes moved the port from slightly slower to consistently faster:

* Branchy ASCII classification in identifier and number parsing became three
  256-byte lookup tables (`CHAR_CLASS`, `BASE62_DIGITS`, `HEX_DIGITS`).
* The `.<suffix>` scan uses an eight-byte-at-a-time match instead of a byte
  loop, matching what `std::string_view::find` gets from `memchr`. On short
  symbols this scan was the largest remaining cost.
* Short inputs (at most 64 bytes) start with a 32-byte output buffer; the C++
  `OutputBuffer` hysteresis is kept once the buffer reaches 1 KiB.

Output growth reserves the terminator only once at the end, so the parser pays
one capacity compare per append instead of a growth check.

Measured on this Zen 4 host with `g++ -O3` against `-C opt-level=3`, generic
x86-64 on both sides:

| Corpus                         | Full string path | Pointer API |
|--------------------------------|------------------|-------------|
| 205 real `libstd` symbols      | 1.08x - 1.14x    | 1.07x - 1.17x |
| 50 shortest symbols            | 1.03x - 1.10x    | 1.03x - 1.09x |
| 50 longest symbols             | 1.11x - 1.14x    | 1.09x - 1.13x |

Each row is the best of five rounds, alternating the two backends, to keep CPU
frequency drift out of the comparison. The harness compiles the C++ backend
under `llvm::rustDemangleCpp`, so the Rust column calls the actual public
`llvm::rustDemangle` wrapper, including its prefix check and terminator write.
The pointer-API column applies `strlen` to both backends so both do the same
work; the full path times the same call plus the caller's string copy. Every
row is faster, including the short-symbol pointer API.

A local configure with only `LLVM_ENABLE_RUST_RUSTDEMANGLE=ON` produced
`LLVM_SYSTEM_LIBS = "-lrt -ldl -lm -lllvm_rustdemangle"`. The
`llvm-rust-rustdemangle-differential` and `llvm-rustdemangle-stable` targets
build without `LLVMSupport`, and `cmake --install --component LLVMDemangle`
installs both `libLLVMDemangle.a` and `libllvm_rustdemangle.a` after
`ninja -C build LLVMDemangle LLVMDemangle-rust`; the `install-LLVMDemangle`
and `install-LLVMDemangle-stripped` targets build that aggregate themselves.
Configuring the option `OFF` produces the original system-libs list and the
stable test still passes against the C++ backend.

The second Phase 2 port is `llvm/lib/Demangle/DLangDemangle.cpp`, gated by
`LLVM_ENABLE_RUST_DLANG` (default `OFF`). The crate lives in
`llvm/lib/Demangle/rust/dlangdemangle` and exports
`llvm_dlangdemangle_demangle(input, input_len, uint8_t **output) -> isize`; it
uses the same `realloc`-owned output and NUL-terminator contract as the Rust
demangler.
`DLangDemangle.cpp` keeps the original implementation under `#else`, which the
differential harness compiles as `llvm::dlangDemangleCpp`.

The differential test generates 448 valid symbols, 100,000 random byte strings,
100,000 mutations of the generated corpus, and 100,000 targeted back-reference
inputs. It compares raw `(pointer, length)` outputs, including bytes after an
embedded NUL, and also calls the public `dlangDemangleViaFFI` wrapper so its
terminator write is checked for every input. It reports 0 mismatches on all
300,000 fuzz inputs and on the corpus; mismatch diagnostics print full byte
sequences rather than stopping at the first NUL.
`llvm-dlang-stable` runs the golden vectors with the option on and off. Measured
on the same Zen 4 host with `g++ -O3` and `-C opt-level=3` on generic x86-64,
best of five rounds, the public wrapper is 1.17x to 1.20x faster on the full
string path (including the caller's std::string copy), 1.21x to 1.26x faster on
the pointer API, and 1.18x to 1.29x faster on long qualified names with repeated
back references. The first NUL is found once with `memchr` and cached lazily, so
NUL-free names do not rescan for back references. A successful parse that stops
at NUL is accepted even when the explicit input length has trailing bytes,
matching the C++ C-string check.

The CMake targets build only `LLVMDemangle` and the Rust archive. With the
option on, `llvm-config --system-libs` gains `-lllvm_dlangdemangle`, and
`cmake --install --component LLVMDemangle` installs `libllvm_dlangdemangle.a`
next to `libLLVMDemangle.a` after `ninja -C build LLVMDemangle
LLVMDemangle-rust`; the `install-LLVMDemangle` and
`install-LLVMDemangle-stripped` targets build that aggregate themselves. An
install-only downstream consumer links and runs
without the build tree (with the fork's usual placeholders for uninstalled LLVM
libraries); toolchain-only installs omit the archive with `LLVMDemangle`.
Configuring `LLVM_ENABLE_RUST_DLANG=OFF` keeps the
original C++ body and still passes `llvm-dlang-stable`.

### Phase 3 - object file readers

`llvm/lib/Object` needs structured data across the boundary. This is where a
handle-based C ABI (`llvm_object_open` returning an opaque pointer) has to be
designed and reviewed. Expect a longer design phase than implementation phase.

### Phase 4 - standalone tools

Tools such as `llvm-objdump` and `llvm-readobj` are process-level programs. They
can be rewritten as Rust binaries with no ABI concerns at all, and they are the
cheapest place to gain whole-program safety wins.

## Verification protocol

Every port must pass all of the following before it can ship enabled:

1. Unit tests with published or generated vectors inside the crate.
2. Differential fuzzing against the C++ implementation: random inputs across
   all length classes, including zero-length and non-multiple-of-block sizes.
3. End-to-end golden tests through the public C++ header, built twice (C++ and
   Rust backends) and compared byte-for-byte.
4. The full existing test suite in both configurations, with the option `ON`
   and `OFF`.
5. Performance measured on the same machine and input distribution; a
   regression above 5% needs an explicit justification.
6. Binary size delta for a representative consumer; above 2% needs a
   justification.
7. No new mandatory dependency when the option is `OFF`.

## Pilot results: SipHash

Implementation: `llvm/lib/Support/rust/siphash` (`no_std`, zero dependencies,
64- and 128-bit outputs, C ABI matching `llvm::getSipHash_2_4_{64,128}`).

Correctness:

* 16 published SipHash-2-4 vectors match.
* 262,656 randomized differential cases (lengths 0..512, random keys and data)
  are bit-identical to `third-party/siphash` for both output sizes.
* The golden test over `getStableSipHash` and
  `getPointerAuthStableSipHash` passes when `LLVMSupport` is built with either
  backend, and the two binaries produce identical results.

Performance. Measured on one x86-64 container (AMD EPYC 9B14, Zen 4,
`rustc 1.100.0`, GCC 14.2), 64-bit output, alternating A/B runs, minimum of 12
rounds per configuration:

Same optimization level, generic codegen (C++: `g++ -O3`; Rust:
`-C opt-level=3`):

| input bytes | C++ ns/op | Rust ns/op | ratio |
| ----------- | --------- | ---------- | ----- |
| 8           | 11.23     | 11.27      | 1.00x |
| 16          | 14.47     | 14.44      | 1.00x |
| 32          | 20.59     | 20.34      | 1.01x |
| 64          | 32.52     | 32.16      | 1.01x |
| 256         | 103.73    | 103.77     | 1.00x |
| 1024        | 389.40    | 388.36     | 1.00x |
| 4096        | 1524.60   | 1523.62    | 1.00x |
| 65536       | 24401.3   | 24371.4    | 1.00x |

Same flags, host-tuned codegen (C++: `g++ -O3 -march=native`; Rust:
`-C target-cpu=native -C opt-level=3`):

| input bytes | C++ ns/op | Rust ns/op | ratio |
| ----------- | --------- | ---------- | ----- |
| 8           | 12.32     | 11.26      | 1.09x |
| 16          | 14.72     | 13.71      | 1.07x |
| 32          | 20.86     | 19.16      | 1.09x |
| 64          | 32.56     | 30.81      | 1.06x |
| 256         | 103.56    | 98.56      | 1.05x |
| 1024        | 387.81    | 369.47     | 1.05x |
| 4096        | 1526.31   | 1449.31    | 1.05x |
| 65536       | 24347.5   | 23127.2    | 1.05x |

With identical target flags the Rust port is 5-9% faster at every size,
including 4 KiB. With generic codegen the two are at parity at every size
(1.00x-1.01x). Comparing `g++ -O2` against `-C opt-level=3` is not a fair
fight and makes Rust look faster on short inputs than it is; the tables above
use the same optimization level on both sides.

The old long-input gap was a scheduling-model artifact, not an algorithmic
one. `GenericX86Model` in `X86Schedule.td` sets `CompleteModel = 0` and
provides no instruction schedules, so the machine scheduler had no latency
data for the rotate chain and emitted a schedule that stalled roughly two
cycles per 8-byte block on this core. The fix is to interleave the two
independent halves of the round in the source: `v0 += v1` is issued together
with `v2 += v3`, and likewise for the two rotates and the two XORs. That gives
the generic scheduler independent work without a target model, and the 4 KiB
ratio is now 1.00x. Selecting a real model (`-C target-cpu=native`, or a
specific `-C target-cpu=znver4`) still makes Rust 5-9% faster. Measured and
rejected alternatives, none of which help: enabling BMI2 alone (`rorx` with
the generic model), disabling the machine scheduler, forcing source-order
scheduling, `-pre-RA-sched=list-ilp` (partial, 0.90x), manual two-block
unrolling, a rolled inner loop, and `-O2` instead of `-O3`.

Because `-C target-cpu=native` emits code for the build host, it is not a safe
default for binaries that ship to other machines. `LLVM_RUST_FLAGS` exposes
the knob:

```sh
cmake -S llvm -B build -DLLVM_ENABLE_RUST_SIPHASH=ON \
      -DLLVM_RUST_FLAGS=-Ctarget-cpu=native
```

Size: the stripped golden-test binary grows by 48 bytes (14,600 -> 14,648).
`libLLVMSupport.a` shrinks slightly (5,917,856 -> 5,914,912 bytes) because the
C++ SipHash body is replaced by a call into the Rust archive.

Build cost: the crate builds in well under a second; configurations with the
option `OFF` do not invoke cargo at all.

## Second port: CRC-32

Implementation: `llvm/lib/Support/rust/crc`, behind `LLVM_ENABLE_RUST_CRC`.
`llvm::crc32(uint32_t, ArrayRef<uint8_t>)` forwards to the crate; `JamCRC`
keeps its C++ code and inherits the speedup.

Correctness:

* Check value `0xCBF43926` for `"123456789"`.
* 830 differential cases (lengths 0..700 with random seeds, plus every
  incremental split of a 128-byte buffer) are bit-identical to the C++ code.
* The golden test over `llvm::crc32` and `JamCRC` passes with either backend,
  and the two binaries print identical values.
* `cargo test` covers the same properties against a bit-at-a-time oracle.

Performance. `llvm-crc-differential` prints this table; numbers below are from
the CMake build on the same machine (AMD EPYC 9B14, GCC 14.2 at `-O3`,
`rustc 1.100.1`), ns per call:

| bytes | C++ byte-wise | C++ slicing-by-8 | Rust | vs byte-wise | vs slicing-by-8 |
| ----- | ------------- | ---------------- | ---- | ------------ | --------------- |
| 16    | 38.3          | 8.3              | 7.5  | 5.07x        | 1.10x           |
| 64    | 151.3         | 31.6             | 24.2 | 6.26x        | 1.31x           |
| 256   | 603.1         | 124.2            | 65.1 | 9.27x        | 1.91x           |
| 1024  | 2410.3        | 494.6            | 84.7 | 28.46x       | 5.84x           |
| 4096  | 9642.0        | 1976.4           | 155.9| 61.85x       | 12.68x          |
| 65536 | 154196.9      | 31616.0          | 1486.2| 103.75x     | 21.27x          |

From 128 bytes up, a PCLMUL carry-less-multiply fold is selected through CPUID.
From 256 bytes, CPUs with AVX-512F, AVX-512BW, AVX-512DQ, VPCLMULQDQ and GFNI
use two 512-bit accumulators, i.e. eight 128-bit lanes, each folding every
eighth block with `x^1024` constants. From 8 KiB they use four accumulators and
sixteen lanes with `x^2048` constants. GFNI reverses the bits of all 64 bytes in
one instruction; a byte shuffle then fixes the per-block byte order. Other
PCLMUL CPUs use four SSE accumulators, and shorter inputs use one. The lanes are
combined with the appropriate `x^(128 * n)` constants, and a compile-time table
reduces the final 160-bit value. Below 128 bytes, and on CPUs without PCLMUL or
SSSE3, the slicing-by-32 fallback is used. All paths are bit-identical; `cargo
test` compares the SSE PCLMUL and AVX-512 paths directly against the slicing
path across the thresholds and for a range of tail lengths.

The fallback keeps 32 bytes per iteration with 32 slicing tables, then 16, 8,
4 and 1 byte steps. All tables are generated at compile time by `const fn`, so
there is no runtime initialization and no build script.

One codegen trap is worth recording. With AVX2 enabled, LLVM's SLP vectorizer
turns the eight independent table lookups into `vpgatherdd`, which is much
slower than eight scalar loads; enabling `-C target-cpu=native` made the Rust
port 3x slower than the generic build. Reading the tables through
`read_volatile` blocks that transformation and is neutral on targets without
gathers. The same applies to any table-driven code in future crates: verify the
native build, not just the generic one.

## Third port: MD5

Implementation: `llvm/lib/Support/rust/md5`, behind `LLVM_ENABLE_RUST_MD5`.
Only the compression function (`MD5::body`) is replaced; the buffering,
padding and `MD5Result` handling stay in C++, so the class layout and the
ABI are untouched. The crate also exports a one-shot `llvm_md5_hash` that the
tests use.

Correctness:

* RFC 1321 vectors and 701 differential cases (lengths 0..700 over random
  data) are bit-identical to the C++ implementation.
* The golden test over `llvm::MD5::hash`, `MD5Result::digest`, `low()` and
  `high()` passes with either backend and prints identical values.
* `cargo test` checks every length from 0 to 4095 against a loop-based
  RFC 1321 oracle, plus the raw block interface.

Performance, ns per call, default path on this Zen 4 host (the BMI1/BMI2
body is selected by CPUID; the generic body is 0.99x-1.07x):

| bytes | C++    | Rust    | ratio |
| ----- | ------ | ------- | ----- |
| 16    | 111.37 | 100.98  | 1.10x |
| 64    | 207.86 | 185.19  | 1.12x |
| 256   | 489.88 | 455.10  | 1.08x |
| 1024  | 1619.78| 1534.31 | 1.06x |
| 4096  | 6135.86| 5852.95 | 1.05x |
| 65536 | 96489.4| 92283.2 | 1.05x |

With matched target flags (`g++ -O3 -march=native` and
`-C target-cpu=native`) Rust is 1.06-1.13x faster.

The first generic build was slower (0.83x). The cause is visible in the
instruction mix: each MD5 step is `a + f(b,c,d) + m + t`, and GCC fuses those
additions into LEA (82 `add` + 116 `lea` per block), while LLVM's generic x86
model emitted plain adds (232 `add`) and needed a `mov` in front of every
`rol`. The crate now computes `a + m + t` with an explicit LEA `asm!` block,
which removes the generic-target gap, and adds a
`#[target_feature(enable = "bmi1,bmi2")]` body selected by CPUID so `rorx`
and `andn` are used when the CPU has them. The generic body is now
0.99x-1.07x (parity to slightly faster); the dispatched body is 1.05x-1.12x
on this host and 1.03x-1.13x with matched native flags. The `asm!` path is
x86-64 only; other targets use the pure-Rust grouping, and the crate tests
compare the generic and BMI bodies bit for bit.

The port no longer misses the 5% performance gate. It remains behind the
default-off `LLVM_ENABLE_RUST_MD5` option like every other component, but it
does not need a tuned `LLVM_RUST_FLAGS`.

## Fourth port: SHA-1

Implementation: `llvm/lib/Support/rust/sha1`, behind `LLVM_ENABLE_RUST_SHA1`.
`SHA1::hashBlock()` forwards to `llvm_sha1_block`; the bulk path in `update()`
forwards whole blocks to `llvm_sha1_blocks`. Buffering, padding and the public
class layout stay in C++, so the ABI is unchanged.

Correctness:

* FIPS 180-4 vectors, including the one-million-`a` message.
* `cargo test` checks every length from 0 to 4095 against a loop-based
  reference, and the SHA-NI path against the scalar path on 2000 random
  blocks.
* The differential test checks 3 published vectors and 701 lengths against the
  C++ compression function copied verbatim from `SHA1.cpp`.
* The golden test over `llvm::SHA1::hash` passes with either backend and also
  checks that `update()` in odd-sized chunks matches the one-shot hash.

Performance, ns per call, generic codegen (`g++ -O3` vs `-C opt-level=3`, no
`-march=native`, AMD EPYC 9B14, rustc 1.102.0-nightly):

| bytes | C++ | Rust scalar | Rust auto | scalar vs C++ | auto vs C++ |
| ----- | --- | ----------- | --------- | ------------- | ----------- |
| 16    | 106.3 | 97.5      | 59.6      | 1.09x         | 1.78x       |
| 64    | 190.1 | 175.9     | 104.7     | 1.08x         | 1.82x       |
| 256   | 439.1 | 415.6     | 238.5     | 1.06x         | 1.84x       |
| 1024  | 1446.3 | 1375.3   | 774.4     | 1.05x         | 1.87x       |
| 4096  | 5461.4 | 5223.8   | 2917.6    | 1.05x         | 1.87x       |
| 65536 | 86000.5 | 82520.6 | 45777.4   | 1.04x         | 1.88x       |

The scalar port uses a BMI2-dispatched block loop when available; it is now
1.04-1.09x faster than the C++ reference on this host. The default (auto) path
is 1.77-1.87x faster because it dispatches at runtime to the x86 SHA extensions.

## Fifth port: SHA-256

Implementation: `llvm/lib/Support/rust/sha256`, behind `LLVM_ENABLE_RUST_SHA256`.
Only the compression function is replaced, using the same 16-word rolling
schedule and variable rotation as `SHA256.cpp`; buffering and padding stay in
C++.

Correctness: the same protocol as SHA-1 (FIPS 180-4 vectors, every length from
0 to 4095 against an independent oracle, 701 differential lengths against the
C++ code, golden values through `llvm::SHA256::hash`, incremental chunks, and
2000 random blocks comparing SHA-NI with scalar).

Performance, same machine and flags:

| bytes | C++ | Rust scalar | Rust auto | scalar vs C++ | auto vs C++ |
| ----- | --- | ----------- | --------- | ------------- | ----------- |
| 16    | 229.4 | 202.5     | 62.5      | 1.13x         | 3.67x       |
| 64    | 423.1 | 393.8     | 109.5     | 1.07x         | 3.86x       |
| 256   | 1003.6 | 962.5    | 250.2     | 1.04x         | 4.01x       |
| 1024  | 3327.3 | 3224.1   | 812.3     | 1.03x         | 4.10x       |
| 4096  | 12586.6 | 12306.0 | 3062.6    | 1.02x         | 4.11x       |
| 65536 | 198934.3 | 194453.7 | 48043.9 | 1.02x         | 4.14x       |

Unlike MD5, the scalar SHA-256 port already beats the C++ baseline on generic
codegen (2-13%). The default path is 3.7-4.1x faster.

### Runtime SHA-NI dispatch

Both crates contain a second compression function written with the x86 SHA
intrinsics (`sha256rnds2`, `sha256msg1/2`, `sha1rnds4`, `sha1nexte`,
`sha1msg1/2`). It is compiled with `#[target_feature(enable = "sha,sse2,ssse3,
sse4.1")]` and is only called after a CPUID check (SSSE3 and SSE4.1 in leaf 1,
SHA in leaf 7). The result is cached in a relaxed `AtomicU8`; a CPU without
SHA-NI runs the scalar code, so the archive stays usable on baseline x86-64 and
on other architectures.

This is the first place where the Rust port wins for a reason other than
instruction selection: the win comes from dispatching to hardware that the C++
baseline never uses. `llvm_sha{1,256}_hash_scalar` and
`llvm_sha{1,256}_has_sha_ni` are exported so the differential test can report
the scalar and accelerated numbers separately and state whether the host has
SHA-NI.

## Codegen investigation: the original MD5 generic regression

The original MD5 generic regression is not specific to Rust. It is the
difference between GCC and LLVM for the same algorithm on baseline x86-64, and
it is visible pass by pass. The crate now avoids it with the explicit LEA
described above; this section records the underlying difference and the
opt-in `X86FixupLEAs` fold that came out of the investigation.

Dumping the machine pipeline of the MD5 crate (`-C llvm-args=-print-after-all`)
and following `body_raw` gives:

| target | after ISel | after two-address | final asm |
| ------ | ---------- | ----------------- | --------- |
| `generic`   | 736 (64 `rol`)  | 868 | 646 (29 `lea`, 231 `add`, 64 `rol`) |
| `x86-64-v3` | 736 (64 `rorx`) | 773 | 650 (19 `lea`, 241 `add`, 64 `rorx`) |
| `znver4`    | 736 (64 `rorx`) | 773 | 593 (65 `lea`, 131 `add`, 64 `rorx`) |

Three separate effects:

1. `rol` versus `rorx` is decided during instruction selection and needs BMI2.
   A two-operand `rol` forces a copy whenever the input is still live, which is
   why the two-address pass grows the function from 736 to 868 instructions on
   `generic` but only to 773 with `rorx`.
2. `x86-64-v3` and `znver4` produce byte-identical machine code after the
   two-address pass. They first differ in the machine scheduler and diverge from
   there through register allocation. `x86-fixup-leas` then rewrites 34 LEAs back
   into ADDs in the generic and `x86-64-v3` runs but only 2 in the `znver4` run.
   This is why `-C target-feature=+bmi2` alone does not help: it buys `rorx` but
   not the register allocation that keeps the LEAs.
3. GCC fuses `add(add(x, y), imm)` into `lea imm(x, y)` (82 `add` + 116 `lea`
   per MD5 block) while LLVM emits 231 plain adds and only 29 LEAs. That fusion
   accounts for most of the remaining ~10% instruction-count gap.

So there is no single flag to flip. The `generic` model needs LEA fusion for
arithmetic chains to match GCC; the `znver4` model already has it.

A targeted improvement would be a post-RA fold in `X86FixupLEAs`: when an
`ADD32ri`/`ADD64ri32` reads the result of a `LEA` with a zero displacement, the
register is dead after the add and EFLAGS is dead, merge the immediate into the
LEA displacement and delete the add. That is worth about 64 instructions per MD5
block on baseline x86-64. It is not implemented here: it changes shared codegen
for every x86 target, and this fork does not carry `llvm/test`, so there is no
CodeGen suite to check it against.

### Follow-up: the immediate-into-LEA fold

The proposal above was implemented and measured. On rustc 1.102.0-nightly,
`-C target-cpu=generic` reproduces the reported shape exactly: `body_raw`
contains 29 `lea`, 232 `add` and 64 `rol`. All 29 LEAs are immediately followed
by `add $imm, <same register>`:

    leal (%r8,%rdi), %r11d
    addl $-176418897, %r11d

The fold lives in `X86FixupLEAs` behind a hidden, default-off option
(`-x86-fold-add-into-lea`), so it cannot change default codegen. It rewrites
the pair into one `leal imm(%r8,%rdi), %r11d` when:

* the ADD is `ADD32ri{,8}` or `ADD64ri{32,8}` with a physical two-address
  destination, and the preceding non-debug instruction is a width-matched LEA
  that defines the same register;
* the LEA has a base or index, and displacement plus immediate is representable
  (`int32` for 64-bit LEAs, wrapping for 32-bit LEAs);
* the flags written by the ADD are dead: no instruction reads EFLAGS before
  one that redefines it, and reaching the end of the block counts as live.

The measured saving in CI is 27 ADDs (234 -> 207 across the whole crate IR)
with the LEA count unchanged at 30. Two of the 29 pairs stay because the scan
stops at the end of the block, where EFLAGS counts as live. That is about 4% of
`body_raw`, not the 64 implied by the earlier estimate. It does not close the
~10% gap to GCC,
because most GCC LEAs are not folds of an existing LEA: GCC forms LEA directly
from add trees, while LLVM only forms LEA for addressing modes. Closing that
gap needs a DAG combine that selects LEA for arithmetic add chains on targets
where a three-operand LEA is cheap; that is a much larger change than this
peephole.

This fork has no CodeGen test suite, so the fold is validated by the
`codegen-lea` CI job: it builds `llc`, emits the MD5 crate's IR, compiles it
with and without the flag, requires the ADD count to drop, links both objects
against a harness and requires identical digests, and runs a pair of MIR tests
that pin the carry-preserving INC case. It is opt-in
because it changes shared x86 codegen and because the Rust ports no longer need
it to win: the default SHA-NI path is 1.8-4.1x faster than the C++ baseline.


## Sixth port: ConvertUTF

Implementation: `llvm/lib/Support/rust/convertutf`, behind
`LLVM_ENABLE_RUST_CONVERTUTF`. This is the first whole-file port rather than a
single compression body. `ConvertUTF.cpp` keeps the public signatures and
forwards all twelve exported entry points to `llvm_convertutf_*`; the static
tables and the C++ fallback bodies are compiled only when the option is off, so
the Rust build does not carry dead C++ code. `ConvertUTFWrapper.cpp` is
unchanged and continues to call the same C++ API.

The Rust code is a direct translation of the Unicode 6.3 rules, including the
`sourceExhausted` / `targetExhausted` / `sourceIllegal` pointer positions and
the maximal-subpart replacement used by `ConvertUTF8toUTF32` in lenient mode.
On top of that it adds ASCII fast paths: `ConvertUTF8toUTF16` and
`ConvertUTF8toUTF32` write ASCII directly, the UTF-16/UTF-32 directions consume
a leading ASCII run before entering the scalar loop, and UTF-32 -> UTF-16
writes four ASCII units per 64-bit store. On AVX-512 BW CPUs blocks of 64 ASCII
units are widened or packed with `vpmovzxbw`, `vpmovzxbd`, and `vpmovwb` before
the scalar loop runs. The C++ wrapper sends UTF-16 <-> UTF-32 inputs of at
least 256 units to dedicated `*_large` entry points; those consume the ASCII
prefix with 16-unit AVX-512 blocks and then hand the remaining mixed suffix to
the scalar path. Small and mixed inputs keep the original path and parity. `isLegalUTF8String` scans ASCII eight bytes at a time,
which matters for JSON and command-line parsing.

`test/differential.cpp` compiles the original `ConvertUTF.cpp` (without the
option define) next to the Rust archive and compares result codes, source and
target offsets, and every output element for all target capacities, both
conversion flags, valid and malformed UTF-8, UTF-16 with unpaired surrogates,
and UTF-32 values above U+10FFFF. Its boundary cases call the scalar entry
point at 255 units and the `*_large` entry point at 256, 257, and 512 units.
The public API's real dispatch at those sizes is covered separately by
`stable.cpp` through `LLVMSupport`: the static Linux test target wraps the
four Rust scalar/large symbols with `--wrap`, counts which one the public
wrapper calls, and fails unless 255 units reaches the scalar entry point four
times and 256, 257, and 512 units reach the large entry point four times. The
large converters call a private scalar helper rather than the exported scalar
symbol, so `--wrap` observes only calls made by the public wrapper. The
differential also exhaustively compares the helper functions over every one-
and two-byte sequence, every three-byte sequence starting with `E0`-`EF`, and a
sampled set of four-byte sequences. `test/stable.cpp` is the golden test that runs against
`LLVMSupport` with the option both on and off; it exercises the public
`ConvertUTF16toUTF32` and `ConvertUTF32toUTF16` API at 255, 256, 257, and 512
units, including target exhaustion, and checks the selected backend where the
linker supports `--wrap`.

Measured on this Zen 4 host, `g++ -O3` against `-C opt-level=3`:

| Conversion              | ASCII          | Mixed          |
|-------------------------|----------------|----------------|
| UTF-8 -> UTF-16         | 3.2x - 74x     | 1.06x - 1.24x  |
| UTF-8 -> UTF-32         | 2.1x - 37x     | 1.33x - 1.52x  |
| UTF-16 -> UTF-8         | 1.75x - 25x    | 1.00x - 1.05x  |
| UTF-32 -> UTF-8         | 1.31x - 1.37x  | 1.04x - 1.09x  |
| UTF-16 -> UTF-32        | 1.3x small, 10.5x - 13.4x at 256+ | 1.00x - 1.06x  |
| UTF-32 -> UTF-16        | 1.4x small, 9.9x - 12.3x at 256+ | 1.00x - 1.01x  |
| `isLegalUTF8String`     | 2.3x at 16 B, 6x - 12x from 64 B | 1.5x - 2.2x |

The UTF-32 -> UTF-16 direction now has a guaranteed-capacity loop that skips
the per-code-point target checks when the caller provided two UTF-16 slots per
input code point, an out-of-line ASCII block that writes four UTF-16 units per
64-bit store, and a single 32-bit store for each surrogate pair. ASCII input is
1.45x-1.61x faster than C++; mixed BMP/supplementary input is at parity
(1.00-1.01x) from 256 units upward. The mixed column above gives two UTF-16
slots per code point. A second benchmark with an exact-size target (5 slots
per 4 code points) exercises the checked path: it is 0.94x-0.98x at 16-64
units and 0.99x-1.00x from 256 units upward. The only other sub-1.0 row is
UTF-16 -> UTF-8 mixed at 16 units (0.99x); these are small-input overhead, and
every large-input row is at or above parity. The helper functions are
bit-identical to the C++ implementation; the exhaustive check covers the
`findMaximalSubpart` table directly.

## Seventh port: xxHash

`xxhash.cpp` exposes `llvm::xxh3_64bits` and `llvm::xxh3_128bits`. Both are
pure byte-buffer functions with a fixed 192-byte secret, so the crate can
implement them behind the same two `LLVM_ABI` entry points. The scalar paths
are a direct translation of the C++ code; the public 128-bit result is returned
as two `uint64_t` values through an out parameter, which avoids relying on the
platform ABI for a two-field struct return.

On x86-64 the long-input path (`len > 240`) has an AVX2 implementation selected
at runtime. It processes four 64-bit accumulators per iteration, using
`_mm256_mul_epu32` for the 32x32->64 product and a shifted multiply for the
scramble step. The C++ implementation only has a scalar x86-64 path and a NEON
path, so this is the source of the large-input win. CPUID is serializing and
costs microseconds in virtualized guests; the first version called it on every
hash and lost badly at 768-4096 bytes. The crate now caches the result in a
relaxed `AtomicU8`, so the check is paid once per process.

On little-endian AArch64 the crate mirrors the C++ NEON loops with
`uint64x2_t` accumulate and scramble functions; NEON is baseline on AArch64, so
the path is selected without a runtime check. The crate cross-compiles for
`aarch64-unknown-linux-gnu` and the `neon_matches_scalar` test checks it
against the scalar path on AArch64. No ARM hardware was available here, so the
throughput table below is x86-64 only; the NEON code is a direct translation
of the already-tested C++ NEON loop rather than an unmeasured scalar fallback.

`test/differential.cpp` compiles `xxhash.cpp` as a separate translation unit
without `LLVM_RUST_XXHASH`, so the reference is always the C++ code. It checks
every length from 0 to 2048, 20,000 random lengths, and 4 KiB, 64 KiB, and
1 MiB inputs for both variants. It also calls the explicit `*_scalar` Rust
entry points, so the scalar fallback is checked on hosts where AVX2 or NEON
dispatch is active. `test/stable.cpp` checks published vectors and a
deterministic 768/1024/4096-byte pattern through the public API, so it runs
with the Rust option both on and off.

Measured on this Zen 4 host, `g++ -O3` against `-C opt-level=3`, generic
x86-64 target, AVX2 detected at runtime:

| Bytes  | 64-bit | 128-bit |
|--------|--------|---------|
| 12     | 0.99x  | 1.04x   |
| 48     | 1.06x  | 1.19x   |
| 192    | 1.17x  | 1.18x   |
| 768    | 2.54x  | 2.28x   |
| 4096   | 3.46x  | 3.28x   |
| 65536  | 3.72x  | 3.74x   |
| 1 MiB  | 3.53x  | 3.50x   |

The 12-byte 64-bit row is parity (0.99x); from 48 bytes upward Rust is faster,
and the AVX2 long path is 3.5x faster at 1 MiB. The 128-bit long path uses the
same AVX2 accumulate/scramble loops and gets the same win.

A local configure with only `LLVM_ENABLE_RUST_XXHASH=ON` produced
`LLVM_SYSTEM_LIBS = "-lrt -ldl -lm -lllvm_xxhash"`, so `llvm-config
--system-libs` carries the companion archive. The
`llvm-rust-xxhash-differential` CMake target built and ran, and the
`llvm-xxhash-stable` object compiled; `LLVMSupport` itself was not built. The
AArch64 differential was cross-compiled and run under `qemu-aarch64
--check-only`, where it matched the C++ NEON path bit for bit. The CI
`aarch64` job runs the crate tests, including `neon_matches_scalar`, under
`qemu-aarch64`.

## Eighth port: ConvertEBCDIC

`ConvertEBCDIC.cpp` exposes two byte-buffer functions:
`ConverterEBCDIC::convertToEBCDIC` and `convertToUTF8`. The Rust crate keeps
the same `SmallVectorImpl<char>`-owned output contract: the C++ wrapper sizes
the vector for one output byte per input byte, the crate writes through the
`(pointer, capacity)` pair, and the wrapper shrinks to the returned length.
If a high EBCDIC byte needs a two-byte UTF-8 sequence and the first call reports
that the output is too small, the wrapper retries with twice the input size.
This keeps GOFF's `SmallString<256>` ASCII-only symbol names inline instead of
allocating a 2x buffer up front. The crate reports both a status and the number
of bytes written, so failed UTF-8 input leaves the same partial output as the
C++ loop.

The hot path assumes the wrapper's sizing and drops the per-byte capacity check
when the full worst-case buffer is available. On AVX-512 VBMI CPUs a 16-64 byte
block is translated with `vpermi2b` table lookups. EBCDIC-to-UTF-8 also uses
`vpermb` and `vcompressb` to expand high bytes into two-byte sequences in
place, while UTF-8-to-EBCDIC rejects any block containing a non-ASCII byte and
falls back to the scalar loop. The UTF-8-to-EBCDIC path keeps the C++
validation rules for `C2`/`C3` sequences and rejects truncated or malformed
input with the same `std::errc` mapping.

`test/differential.cpp` compares both directions against the original C++
implementation compiled under `ConverterEBCDICCpp`, over golden inputs and
100,000 random byte strings. `test/stable.cpp` checks the public wrapper with
the option both on and off, including that a 256-byte EBCDIC ASCII name stays
inside a `SmallVector<char, 256>`. The standalone test targets carry a tiny
`SmallVector` growth stub and do not link `LLVMSupport`, so the port can be
checked without a full support build. CI runs `check-llvm-rust-convertebcdic`
for the Rust matrix. Measured on this Zen 4 host with `g++ -O3` and
`-C opt-level=3` on generic x86-64, best of five rounds:

| Case | Rust vs C++ |
|------|-------------|
| EBCDIC -> UTF-8, 16-64 B | 1.70x |
| UTF-8 -> EBCDIC, 16-64 B | 2.0x |
| GOFF ASCII names, 129-256 B | 6.3x |

The option is `LLVM_ENABLE_RUST_CONVERTEBCDIC` (default `OFF`). A local
configure adds `llvm_convertebcdic` to `LLVM_SYSTEM_LIBS`; the standalone
tests build without `LLVMSupport`, so no large LLVM target was rebuilt for the
measurement.

## Ninth port: DJB

`DJB.cpp` exposes the inline `llvm::djbHash` and the out-of-line
`llvm::caseFoldingDjbHash`. Only the latter is replaced; the public header and
the inline hash stay unchanged. With `LLVM_ENABLE_RUST_DJB` on, the C++ entry
point calls `llvm_djb_case_folding_hash(data, length, seed)` across the C ABI;
the original body remains under `#else` and is the differential reference.

The Rust ASCII path folds through a 256-byte table and uses the same
`h * 33 + c` recurrence. The table version is what makes the common
debug-info path fast: a branchy `is_ascii_uppercase` version was only 1.02x to
1.07x, while the table is 1.60x to 1.67x. Non-ASCII input decodes one code
point with the same lenient rules as `ConvertUTF`, applies the generated
simple-case-fold table, re-encodes to UTF-8, and hashes the folded bytes.

`test/differential.cpp` compares against the C++ translation unit without
`LLVM_RUST_DJB` over all legal Unicode scalar values, all single-byte inputs,
and 200,000 random valid UTF-8 names: 1,312,339 inputs, 0 mismatches.
`test/stable.cpp` checks published and computed vectors with the option on and
off, including embedded NULs. The CMake differential target builds only the
Rust archive and the reference sources; it does not build `LLVMSupport`.

Measured on this Zen 4 host, `g++ -O3` against `-C opt-level=3`:

| Case | Rust vs C++ |
|------|-------------|
| ASCII DWARF-style names | 1.60-1.67x |
| Non-ASCII names | 1.38-1.65x |

The linked stable test shrinks from 30,376 to 20,640 bytes; the `staticlib`
archive itself is 5,058,270 bytes because it carries `compiler_builtins`
bitcode, and linker GC removes it from the final binary. The C++ reference
object is 3,224 bytes.

One caveat is deliberate: C++ `chopOneUTF32` passes a one-element UTF-32
output buffer to `ConvertUTF8toUTF32`, which writes a second replacement
character past that buffer when a valid code point is followed by a truncated
sequence. That malformed multi-byte input is undefined behaviour in the
reference, so the differential harness does not use it as an oracle. The Rust
port returns U+FFFD for each malformed sequence and never writes out of bounds.
All valid UTF-8 and all single-byte inputs are bit-identical.

## Tenth port: VersionTuple

`VersionTuple.cpp` keeps the class, its constructors, `getAsString`,
`operator<<`, and `withMajorReplaced` in C++. With
`LLVM_ENABLE_RUST_VERSIONTUPLE` on, only `VersionTuple::tryParse` is replaced
by a call to `llvm_versiontuple_try_parse(data, length, *fields)`. The Rust
function returns 0 on success and fills five `uint32_t` components plus a flags
word; the C++ wrapper selects the matching constructor and leaves the object
untouched on failure.

The parser is one index-based loop over the input. It uses wrapping `u32`
arithmetic, matches the original component limits (`build < 2^20`,
`subbuild < 2^10`), and masks minor and subminor to 31 bits so oversized values
truncate exactly like the C++ bitfields. The C ABI struct is `#[repr(C)]` and
contains only `uint32_t`, so no Rust layout assumptions cross the boundary.

The differential target links `LLVMSupport` and measures the public
`VersionTuple::tryParse` path. `test/reference.cpp` carries the original parse
loop as a free function so it does not collide with the public method. The
corpus covers valid boundaries, invalid separators and trailing bytes,
oversized components, and 300,000 random ASCII strings: 300,093 inputs, 0
mismatches. `test/stable.cpp` checks every component presence flag and that a
failed parse leaves the destination unchanged.

Measured on this Zen 4 host with `g++ -O3` and `-C opt-level=3`, five-component
versions. Both rows construct the public `VersionTuple` and consume all five
components, so the compiler cannot drop the Rust tuple's unused fields:

| Backend | ns/parse, median (min-max) |
|---------|----------------------------|
| C++ | 15.75 (15.50-16.04) |
| Rust public wrapper | 14.75 (14.47-15.48) |

The raw C ABI parser alone is about 11.5 ns, but the public wrapper must still
build the `VersionTuple`. Across five runs the speedup is 1.02x to 1.09x, with
a median of 1.07x. The median clears the 1.05x runtime gate, but one run was
under it, so this is a narrow win rather than a comfortable margin. It remains
opt-in because the archive-size and compile-resource gates still fail. The
differential target now links `LLVMSupport`, so the public path and the golden
stable binary are exercised by the same build.

## Eleventh port: OptionStrCmp

`OptionStrCmp.cpp` is gated by `LLVM_ENABLE_RUST_OPTIONSTRCMP`. The public
`StrCmpOptionName` becomes a call to `llvm_optionstrcmp_name`, which receives
two `(pointer, length)` pairs and a fallback flag. `StrCmpOptionPrefixes`
remains in C++ and calls the wrapper for each pair, so `ArrayRef` iteration and
layout never cross the boundary.

The Rust loop lowercases ASCII in place, compares unsigned bytes, handles the
prefix case with the C++ rule that a shorter string sorts after its extension,
and applies case-sensitive ordering only when the fallback flag is set. Every
pair of single bytes is covered, including high bytes; the differential corpus
also includes the option-name corpus under both fallback settings, prefix
arrays of unequal length, and 300,000 random pairs. Result: 449,588 inputs, 0
mismatches. `test/stable.cpp` checks the public API with the option on and off.

Measured on this Zen 4 host with `g++ -O3` and `-C opt-level=3`, alternating
runs over 205 option names:

| Backend | ns/compare |
|---------|------------|
| C++ | 6.23 |
| Rust public wrapper | 5.00 |
| Rust direct C ABI | 4.74 |

The public wrapper is 1.25x faster than C++. The C++ path creates two
`StringRef::substr` temporaries and calls the out-of-line
`StringRef::compare_insensitive`; the Rust path does one pass over the bytes
and needs no intermediate string objects.

## Twelfth port: Unicode case folding

Implementation: `llvm/lib/Support/rust/unicode`, behind
`LLVM_ENABLE_RUST_UNICODE` (default `OFF`). The generated
`UnicodeCaseFold.cpp` stays untouched; with the option on, LLVMSupport compiles
`UnicodeCaseFoldRust.cpp` instead, and
`llvm::sys::unicode::foldCharSimple` is a C-ABI call to
`llvm_unicode_fold_char_simple`.

The generated C++ function is a long chain of comparisons. The Rust crate
replaces it with 691 sorted ranges and a binary search. Starts are `u8`
offsets from 256-code-point block bases, selected by a packed 5-bit block
index; lengths are `u8`. The common delta of 1 is a bit in a 87-byte bitset,
and the remaining 146 deltas use a sparse `i32` table indexed by `u16` range
numbers. The ASCII range is handled before the search, negative values and
values above the last range are identity, and the table stores only
non-identity mappings. The table was generated by evaluating the C++ fallback
for every code point; the differential test detects any later drift. The crate
has no dependencies and uses the same `no_std`, aborting panic handler and
one-codegen-unit profile as the other ports. LTO is disabled: it did not
improve this table-driven function and was the peak-RSS bottleneck.

`add_llvm_rust_staticlib` now has a `PRUNE_ARCHIVE` mode. The Unicode port uses
it to remove `core` and `compiler_builtins` members that the default release
object never references. Pruning is conditional: the script inspects the
retained object's undefined symbols and keeps the complete archive when any of
them is outside a small libc/panic allowlist. That keeps overflow checks and
debug assertions linkable, where the object references `core`'s overflow and
bounds panic routines, instead of producing an archive that only links with
the default release flags. Pruning runs before stripping, so an incremental
rebuild strips the retained six-kilobyte object rather than the full archive.
The default staged archive drops from 5,054,122 bytes to 6,304 bytes; the
overflow-checked configuration keeps the complete archive.

A full archive pulls in `core` references to `rust_eh_personality`.
`UnicodeCaseFoldRust.cpp` provides a weak definition when the compiler supports
it; the crate uses `panic=abort`, so no unwind path reaches the stub, and a
real Rust runtime still overrides it. `llvm-rust-unicode-overflow-stable`
builds the crate with `-Coverflow-checks=yes`, runs the same pruning script,
links the public C++ API, and checks the golden cases.

`UnicodeCaseFoldRust.cpp` includes only `Compiler.h` and repeats the
`LLVM_ABI` declaration. Including `Unicode.h` made the one-line wrapper take
354 ms by itself, which was the only reason the compile-time gate failed.

Correctness coverage:

* Four crate tests cover ASCII, identity, known non-ASCII mappings, table
  ordering, and range endpoints.
* `llvm-rust-unicode-differential` compiles the original C++ fallback and
  compares it with the Rust entry point for every integer from -1 through
  0x110000: 0 mismatches.
* `llvm-unicode-stable` checks the public C++ API with the option on, including
  the DWARF-adjacent dotless-I cases and the highest assigned fold range. The
  target links `LLVMSupport`, so it is built with the option both `ON` and
  `OFF`.
* `llvm-rust-unicode-overflow-stable` configures the crate with overflow checks,
  links the public C++ API against the resulting archive, and runs the golden
  checks. A separate `-DLLVM_RUST_FLAGS=-Coverflow-checks=yes` configure also
  links `llvm-unicode-stable`.
* A static CMake consumer built with `find_package(LLVM CONFIG)` links
  `LLVMSupport` without adding a library search path. `LLVMConfig` imports
  `llvm_unicode` because `UNICODE` is in `LLVM_CONFIG_RUST_SUPPORT_PORTS`; the
  build-tree and installed-package configurations both resolve the archive to
  an absolute path.

Measured on this Zen 4 host with `g++ -O3` against `-C opt-level=3`, five
pinned runs (`taskset -c 0`) over five million uniformly random Unicode code
points through the public C++ API, median (min-max) ns/code point:

| Backend | ns/code point | Rust speedup |
|---------|---------------|--------------|
| C++ | 40.47 (38.82-46.04) | 1.00x |
| Rust | 18.68 (18.37-18.95) | **2.17x** |

The random corpus is mostly non-ASCII, which is the expensive path for the
generated comparison chain; ASCII input takes the early `A-Z` branch on both
sides. The table is 2,877 bytes of `.rodata`. The pruned staged archive is
6,304 bytes; `llvm-min-tblgen` is byte-identical with the option on and off
(1,796,632 bytes). `llvm-unicode-stable` is 16,408 bytes with Rust versus
20,288 bytes with C++ (-3,880 bytes). Compile and peak RSS also clear the
resource gate: C++ is 418.98 ms and 95.93 MiB, while the Rust crate plus
wrapper is 141.77 ms and 94.31 MiB (0.34x wall, -1.7% peak RSS). Incremental
rebuilds, including the copy, prune, strip, and wrapper compile, are 336.84 ms
and 94.32 MiB against 414.38 ms and 96.00 MiB for the C++ recompile (0.81x
wall, -1.8% peak RSS). The option stays opt-in by policy, but this port is a
gate-clearing result.

## Thirteenth port: StringExtras case conversion, tokenization, and print helpers

Implementation: `llvm/lib/Support/rust/stringextras`, behind
`LLVM_ENABLE_RUST_STRINGEXTRAS` (default `OFF`). The public functions remain
`llvm::convertToSnakeFromCamelCase` and
`llvm::convertToCamelFromSnakeCase`; only their bodies change. The C++ wrapper
lives in `llvm/lib/Support/StringExtrasRust.cpp`, is compiled only when the
option is on, and includes only `StringRef` and `std::string`. Keeping it out
of `StringExtras.cpp` prevents the other StringExtras functions from pulling
`raw_ostream` into a consumer that only uses case conversion. The wrapper
allocates the result string, and the Rust crate receives `(pointer, length)`
and an output buffer. Short snake-case inputs use a 128-byte stack buffer so
the wrapper does not zero-fill a `2 * size` string before Rust overwrites it;
camel inputs without underscores are copied and fixed in C++ without entering
the converter. This keeps `StringRef`, `std::string`, and allocator ownership
in C++.

`getToken` and `SplitString` also move to the crate. The Rust side builds a
256-bit delimiter table once, finds the leading delimiter run and the token in
one pass, and `SplitString` writes `(start, length)` ranges directly. The C++
wrapper allocates the range buffer, constructs `StringRef`s over the original
input, and keeps the fallback loop for an undersized range buffer. Delimiters
are matched as raw bytes, including embedded NULs.

The print helpers `printEscapedString`, `printHTMLEscaped`,
`printLowerCase`, and `printPercentEncoded` also move to the crate. Their
public signatures still stream into `raw_ostream`; the wrapper sizes a
worst-case buffer, lets Rust write the exact bytes, and issues one
`raw_ostream::write` instead of one insertion per byte. The option-off bodies
keep the original loops unchanged.

The C++ fallback stays in `StringExtras.cpp` under
`#if !defined(LLVM_RUST_STRINGEXTRAS)` for case conversion and per-function
`#else` branches for the print helpers, and keeps the original `<cctype>`
bodies unchanged, so an option-off build is byte-identical to the pre-port
binary.
The Rust path and the differential oracle use LLVM's C-locale ASCII helpers;
the differential test runs in the C locale, where the original fallback has
the same byte rules. High bytes are left unchanged, and the differential test
checks every single byte with a portable oracle.

The crate uses `no_std`, the aborting panic handler, fat LTO, and one codegen
unit, matching the staticlib policy. `PRUNE_ARCHIVE` and `STRIP_DEBUG` reduce
the staged archive to 5,444 bytes; the full crate archive is 5,049,984 bytes.
The staged archive is installed with `LLVMSupport`, and
`llvm-config --link-static --system-libs support` emits
`-lllvm_stringextras`; a `g++` consumer linked through `llvm-config` prints
`http_server FooBar`.

`StringExtrasRust.cpp` also defines a weak `rust_eh_personality`. A Rust
archive built with `-Cdebug-assertions=yes` can reference core panic routines
that need this symbol; the crate uses `panic=abort`, so unwinding never
reaches it. The definition is weak so a real Rust runtime still wins, and
another Rust port's weak definition is harmless. The
`check-llvm-rust-stringextras-debug` target builds an archive with debug
assertions and overflow checks and links it with the StringExtras wrapper
alone, without `LLVMSupport`, so a StringExtras-only configuration is
exercised independently. The target encodes `LLVM_RUST_FLAGS`, any ambient
`CARGO_ENCODED_RUSTFLAGS`, and the check flags into
`CARGO_ENCODED_RUSTFLAGS`; Cargo cannot ignore the check flags when the
ambient encoded variable is set. Its build, content, and staging stamps follow
the same `RustStageArchive.cmake` pattern as the other crates, so Make does not
repeat staging after a byte-identical Cargo rebuild. The same check is part of
the Rust CI differential job.

Correctness coverage:

* Seven crate tests cover capital runs, digit-to-capital boundaries, leading and
  trailing underscores, empty input, high bytes, a short output buffer, the
  escaped/HTML/lowercase/percent rules, and tokenization with embedded NULs.
* `llvm-rust-stringextras-differential` compares the public Rust path against
  an exact C++ reference over 621,736 inputs, including every single byte,
  100,000 random mixed-case strings, 20,000 random binary strings, 4,095,
  4,096, 4,097, and 8,193-byte inputs that cross the printer chunk boundary,
  plus the same lengths built from bytes that expand in the escaped, HTML,
  and percent printers; all four print helpers and `getToken`/`SplitString`
  with five delimiter sets: 0 mismatches.
* `llvm-stringextras-stable` checks the public API with the option on and off;
  `check-llvm-rust-stringextras` runs both the differential and golden tests,
  and `check-llvm-rust-stringextras-debug` runs the debug-assertion link check.
* With the option off, the `StringExtras.cpp` object and the
  `llvm-stringextras-stable` binary are byte-identical to the pre-port
  baseline; this was checked by rebuilding the baseline source at the same
  path and comparing the outputs.

Measured on this Zen 4 host with `g++ -O3` against `-C opt-level=s`, five pinned
runs (`taskset -c 0`) over the differential corpus through the public C++ API,
median ns/call:

| Operation | C++ median (min–max) | Rust median (min–max) | Rust speedup |
|-----------|----------------------|-----------------------|--------------|
| Camel to snake | 196.66 (192.90–198.05) | 90.43 (90.23–91.18) | **2.17x** |
| Snake to camel | 33.56 (33.35–33.76) | 20.77 (20.66–20.84) | **1.62x** |
| Escaped string | 170.80 (168.98–171.35) | 59.14 (59.03–60.01) | **2.89x** |
| HTML escaped | 117.26 (116.66–119.91) | 52.18 (51.78–52.38) | **2.25x** |
| Lowercase | 122.96 (121.79–124.70) | 32.03 (31.78–32.32) | **3.84x** |
| Percent encoded | 187.24 (186.85–189.94) | 60.91 (60.56–61.42) | **3.07x** |
| `getToken` plain | 20.02 (19.96–20.11) | 17.33 (17.21–17.72) | **1.16x** |
| `getToken` delimited | 16.87 (16.80–17.10) | 13.29 (13.22–13.45) | **1.27x** |
| `SplitString` plain | 26.94 (26.84–28.64) | 19.58 (19.53–19.69) | **1.38x** |
| `SplitString` delimited | 41.78 (41.66–41.90) | 32.12 (31.97–33.81) | **1.30x** |

The C++ numbers come from the separately compiled reference target; the Rust
numbers time the public wrapper, including its allocation and resize.
`getToken` and `SplitString` each have two rows. The plain rows use only the
subset of the corpus that contains no space, comma, or semicolon. The delimited
rows insert `" ,;"` every seven bytes into each input and add 64-, 255-, 256-,
257-, 4,095-, 4,096-, 4,097-, and 8,193-byte multi-token strings, so they cover
inputs that split into several tokens. The two corpora are timed separately
and are not averaged together.

The Rust snake path computes the lower-case byte and ASCII class with checked
slice access, a rolling three-byte window, and an `iter_mut()` output cursor.
There is no unchecked load or store, no one-past-the-end write, and no
`MaybeUninit` slot left uninitialized on the error path. The camel wrapper
handles the common no-underscore case without a Rust call and uses branchless
ASCII upper-casing for the first byte.

The staged Rust archive is 5,444 bytes. The unstripped public stable test is
1,581,520 bytes with Rust versus 1,580,664 bytes with C++. After `strip`, the
final linked binary is 1,231,312 bytes with Rust versus 1,231,320 bytes with
C++ (-8 bytes), so the linked-binary gate is met while the `.eh_frame` unwind
metadata for Rust frames stays in place for `PrintStackTrace` and DWARF
profilers. The C++ stable test pulls the rest of `StringExtras.cpp` and its
`raw_ostream` users into the link; the minimal Rust wrapper does not. Compile
rows are
medians of five pinned runs, using the CMake Release compile command and
`cargo build --release --locked`. The Rust rows include the
`StringExtras.cpp` object that `LLVMSupport` still compiles with the option
on, not only the crate and wrapper. Peak RSS is the larger process peak, not a
sum:

| Backend | Wall ms | User ms | Sys ms | Peak RSS MiB | Object/archive bytes |
|---------|---------|---------|--------|--------------|----------------------|
| C++ (option OFF) | 560 | 470 | 90 | 116.23 | 12,560 |
| `StringExtras.cpp` (option ON) | 540 | 450 | 80 | 114.09 | 9,072 |
| Rust crate | 170 | 90 | 70 | 111.50 | 5,049,984 |
| Rust wrapper (option ON) | 370 | 290 | 60 | 83.88 | 4,760 |
| Rust serial sum | 1,080 | 830 | 210 | 114.09 | 5,444 staged |

The serial sum is 1,080 ms because the three Rust-side processes do not share
a cache entry. That is not the build cost the compile gate measures: the
actual incremental Ninja build of `LLVMSupport` plus
`llvm-stringextras-stable`, with all three files and the links included, is
**860 ms (860-880)** for Rust against **880 ms (873-905)** for C++ option off
(0.98x). The peak RSS is 113.8 MiB against 116.23 MiB (-2.1%). The option
remains opt-in under the migration policy.

## Fourteenth port: line_iterator advance

Implementation: `llvm/lib/Support/rust/lineiterator`, behind
`LLVM_ENABLE_RUST_LINEITERATOR` (default `OFF`). The public class layout and
the `LineIterator.h` interface are unchanged; only `line_iterator::advance`
changes. The C++ wrapper passes the current line end, the buffer's terminating
NUL, `CommentMarker`, `SkipBlanks`, and the current line number to Rust. Rust
returns the next line range and the updated line number, or EOF. Blank-line
handling, comment skipping, CRLF, lone CR bytes, and line numbering follow the
C++ control flow exactly.

The line measurement scans for `\n` or the terminating NUL with 32-byte AVX2
blocks selected by CPUID, then strips a preceding `\r` when the terminator was
`\n`. A lone `\r` is content, matching `isAtLineEnd`. Short lines use the
scalar tail. The C++ fallback body remains under `#ifndef
LLVM_RUST_LINEITERATOR`, so an option-off build is unchanged.

Correctness and performance:

* One crate test covers CRLF, blank lines, comments, and embedded cases.
* `llvm-rust-lineiterator-differential` compares 80,076 generated cases across
  `SkipBlanks` and comment modes against an exact copy of the C++ advance
  logic: 0 mismatches.
* `llvm-lineiterator-stable` checks the public API through `LLVMSupport`.
* Over 20,000 lines of 80 bytes the Rust path is 1.57x faster; over 4,000
  lines of 4 KiB with CRLF it is 6.78x faster. Both numbers include collecting
  the lines into `std::string` on both sides.
* The staged archive is 3,042 bytes; the full crate archive is 5,047,856
  bytes. `LineIterator.cpp` is 3,496 bytes with the option on. The stable test
  is 1,594,792 bytes. No full LLVM build was run.

## Fifteenth port: LEB128 size helpers

Implementation: `llvm/lib/Support/rust/leb128`, behind
`LLVM_ENABLE_RUST_LEB128` (default `OFF`). `LEB128.cpp` only defines
`getULEB128Size` and `getSLEB128Size`; the inline decode/encode helpers in
`LEB128.h` are unchanged. The C++ entry points keep their signatures and call
the Rust functions when the option is on.

The Rust implementation replaces the byte-at-a-time loops with bit-length
arithmetic. ULEB128 size is `ceil(bit_length(Value | 1) / 7)`. SLEB128 size is
`ceil((bit_length(Value ^ (Value >> 63)) + 1) / 7)`, which accounts for the
sign bit and returns 1 for zero. The option-off loops remain verbatim.

Correctness and performance:

* One crate test compares 200,000 random values and boundary values against
  the original loops.
* `llvm-rust-leb128-differential` checks 2,000,024 values, including all
  boundaries around 7-bit, 14-bit, 32-bit, and 64-bit transitions: 0
  mismatches.
* `llvm-leb128-stable` checks the public API through `LLVMSupport`.
* On this host ULEB128 size is 2.69x faster (7.108 ns to 2.644 ns) and SLEB128
  size is 2.63x faster (7.878 ns to 2.996 ns), including the C ABI call.
* The staged archive is 1,492 bytes; the full crate archive is 5,046,218
  bytes. `LEB128.cpp` is 1,696 bytes with the option on. The stable test is
  16,184 bytes. No full LLVM build was run.

## Sixteenth port: allocation tokens

Implementation: `llvm/lib/Support/rust/alloctoken`, behind
`LLVM_ENABLE_RUST_ALLOCTOKEN` (default `OFF`). All out-of-line functions in
`AllocToken.cpp` dispatch to Rust when the option is on: mode-name lookup,
canonical mode names, and stateless token calculation. The C++ class layout
and public header are unchanged.

The Rust crate contains an inlined, bit-compatible SipHash-2-4 using LLVM's
fixed stable key, so the token calculation does not make the extra
`getStableSipHash` and `getSipHash_2_4_64` calls used by the C++ path. It also
uses a mask instead of a 64-bit modulo when `MaxTokens` is a power of two;
the remainder path is unchanged for other sizes. Stateful modes still return
`nullopt`.

Correctness and performance:

* Crate test covers the three stateless modes, `MaxTokens == 0` and
  `MaxTokens == 1`, and stateful modes.
* `llvm-rust-alloctoken-differential` checks 240,384 token and mode-name
  comparisons: 0 mismatches.
* `llvm-alloctoken-stable` exercises the public API through `LLVMSupport`.
* On this host the full token path is 1.09x faster (33.89 ns to 30.97 ns).
  The gain is modest because SipHash dominates; the modulo fast path removes
  the only cheap win available without changing the ABI-stable hash.
* The staged archive is 6,840 bytes; the full crate archive is 5,054,238
  bytes. `AllocToken.cpp` is 2,448 bytes with the option on. The stable test
  is 16,784 bytes. No full LLVM build was run.

## Static linking of the optional Rust archives

`LLVMSupport` links its enabled Rust archives privately, so a static
downstream link must see those archives after `libLLVMSupport.a`. The
`LLVM_CONFIG_RUST_SUPPORT_PORTS` list now includes `STRINGEXTRAS`,
`LINEITERATOR`, `LEB128`, and `ALLOCTOKEN`; `llvm-config --link-static
--libs --system-libs support` emits all four:

```text
-lllvm_siphash ... -lllvm_stringextras -lllvm_lineiterator -lllvm_leb128
-lllvm_alloctoken
```

`LLVMConfig.cmake` recreates each archive as an imported target from the
recorded `LLVM_CONFIG_RUST_IMPORTED_TARGETS` metadata, so both the build-tree
and installed packages resolve the private dependency. A `g++` consumer using
`line_iterator`, `getULEB128Size`, and `getAllocToken` linked through
`llvm-config` and through a `find_package(LLVM CONFIG)` build-tree package;
both print `lines=2 uleb=3 token=2835`.

The release archives for `line_iterator`, LEB128, and AllocToken reference only
`abort` (plus `memcpy` where needed), so no Rust panic runtime is pulled in.
Their `.eh_frame` sections stay in the archive: `panic=abort` disables panic
unwinding, not stack walking, and LLVM's `PrintStackTrace`/DWARF profilers need
the Rust FDEs. `AllocToken.cpp`, `LineIterator.cpp`, and the StringExtras
wrappers keep a weak `rust_eh_personality` for debug-assertion archives. A
printer-only StringExtras link that omits `StringExtrasRust.cpp` was checked
against the debug-assertion archive: the weak provider in `StringExtras.cpp`
resolves the core panic reference.

`AddRustLibrary.cmake` is now a dependency of every Rust build stamp, so a
configured prune/strip recipe change invalidates an existing Make build's
archive instead of leaving the old archive staged. This was checked with a
Unix Makefiles tree: changing `strip_args` to remove `.eh_frame` restaged the
LEB128 archive without `.eh_frame`, and restoring the recipe restaged it with
the section present again.

## Seventeenth port: StringRef case conversion and character-set searches

`llvm/lib/Support/rust/stringref` ports `StringRef::lower`, `StringRef::upper`,
`StringRef::find_first_of`, `find_first_not_of`, `find_last_of`, and
`find_last_not_of` behind `LLVM_ENABLE_RUST_STRINGREF` (default `OFF`).
`StringRef.h` and the class layout are unchanged. The lower/upper wrappers
allocate the result `std::string` in C++ and let Rust fill the bytes; the search
methods return an index or `StringRef::npos`. With the option off,
`StringRef.cpp` compiles the original `map_iterator`, `std::string_view`, and
`std::bitset` bodies unchanged. Lower and upper share the internal
`llvm_stringref_case_convert` entry point with an `upper` flag.

The crate is `no_std`, has no dependencies, and uses `panic = "abort"`. Lower
and upper convert 32-byte AVX2 blocks selected by CPUID and XGETBV, with a
scalar tail; bytes outside `A-Z`/`a-z` are unchanged. `find_first_of` builds a
256-bit bitmap for character sets larger than eight bytes. Small sets use a
16-byte scalar prologue, then AVX2 32-byte blocks, and a scalar tail. The
prologue keeps short or early matches from paying SIMD setup. The SSE2 case and
search blocks were removed so the linked binary stays within the size gate;
non-AVX2 hosts use the scalar tails.

The phase 9 extension adds the complement and reverse searches. For small sets,
`find_first_not_of` reuses the same compare masks and inverts the movemask;
`find_last_of` and `find_last_not_of` check the final byte scalar before
entering AVX2, then walk 32-byte AVX2 blocks backwards and take the highest set
bit. Sets larger than eight bytes stay on the bitmap scalar loop, matching the
original complexity. `find_last_of` and `find_last_not_of` preserve the C++
`From` contract: `From` is an exclusive upper bound, so `From == 0` returns
`npos` and `From == npos` starts at the last byte. The final-byte check keeps a
64-byte early hit from paying AVX2 setup. The char overloads pass a one-byte set
to the same Rust entry points.
The `extern "C"` entry points are thin pointer adapters; the search cores take
`&[u8]`, check their own boundaries, and contain the SIMD unsafe blocks.

`test/differential.cpp` compares the public methods with exact C++ references
over 1,011,212 checks on 5,006 inputs, including all 256 byte values, embedded
NULs, empty strings, eight character sets (empty, ASCII, NUL, high bytes, and
mixed sets), and five `From` positions for every character-set search. It also
checks the char overloads of `find_first_not_of` and `find_last_not_of`.
`test/stable.cpp` checks golden vectors with the option on and off. A weak
`rust_eh_personality` definition in `StringRef.cpp` covers checked Rust builds
that retain core panic routines even though `panic = "abort"` never unwinds.

Five pinned runs on this Zen 4 host compare the exact C++ bodies (`map_iterator`
with `toLower`/`toUpper`, and the `std::bitset` search) with the Rust public
methods:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `lower` | 60.45 (57.33-91.28) | 56.08 (51.32-60.79) | 1.08x |
| `upper` | 59.41 (57.06-61.87) | 52.98 (49.14-55.74) | 1.12x |
| `find_first_of` | 19,010.43 (18,767.52-20,997.17) | 1,986.02 (1,978.26-3,583.70) | 9.57x |
| `find_first_not_of` | 18,847.19 (18,805.25-21,154.04) | 799.47 (788.50-1,116.54) | 23.57x |
| `find_last_of` | 20,664.89 (20,609.55-20,735.89) | 979.41 (965.74-1,171.08) | 21.10x |
| `find_last_not_of` | 20,638.42 (20,598.72-20,854.34) | 984.03 (969.09-1,149.08) | 20.97x |
| `find_first_of` early | 2.59 (2.59-2.64) | 4.62 (4.62-5.29) | 0.56x |
| `find_first_not_of` early | 3.02 (2.73-3.11) | 5.05 (4.89-6.36) | 0.60x |
| `find_last_of` early | 2.42 (2.41-2.89) | 5.02 (5.01-5.15) | 0.48x |
| `find_last_not_of` early | 2.41 (2.41-2.42) | 4.25 (4.25-7.70) | 0.57x |
| `find_last_of` 64B early | 2.77 (2.72-4.91) | 5.41 (5.03-5.71) | 0.51x |
| `find_last_not_of` 64B early | 2.62 (2.62-2.63) | 4.51 (4.51-4.51) | 0.58x |
| `find_last_of` 64B miss | 39.23 (39.19-45.00) | 9.04 (9.02-14.93) | 4.34x |
| `find_last_not_of` 64B miss | 39.20 (39.20-39.23) | 9.01 (9.01-9.04) | 4.35x |
| `find_last_of` 63B prefix early | 2.65 (2.65-2.65) | 4.70 (4.67-5.59) | 0.56x |
| `find_last_not_of` 63B prefix early | 2.65 (2.64-2.69) | 4.66 (4.66-4.78) | 0.57x |
| `find_last_of` 32-63B miss | 29.76 (29.73-30.06) | 31.95 (31.57-34.95) | 0.93x |
| `find_last_not_of` 32-63B miss | 29.75 (29.75-29.75) | 32.45 (32.40-32.56) | 0.92x |
| `find_first_not_of` char | 2.05 (2.04-3.50) | 5.32 (5.32-5.32) | 0.39x |
| `find_last_not_of` char | 1.80 (1.80-1.80) | 4.94 (4.94-5.07) | 0.36x |

The full search rows scan 4 KiB and 64 KiB strings. `find_first_of` has no
delimiter until the final byte; the not-of and reverse rows scan all-space
strings, so they exercise the full AVX2 block paths rather than an early match.
The not-of and reverse rows are 21-24x faster; the 9.57x `find_first_of` row is
the earlier phase's delimiter scan re-measured with the expanded benchmark.
The `early` and `char` rows use 1-64 byte strings with the hit at the first or
last byte, so the C ABI call dominates: Rust is 0.3-0.7x there, an absolute
difference of about 2-3 ns per call. The 64B early rows return after the
final-byte check, before AVX2, so they measure the C ABI plus one scalar
compare. The 64B miss rows run both AVX2 blocks and no scalar tail. The 63B
prefix rows use a 64-byte path with `From == 63` and the hit at byte 62, matching
the bounded `StringRef` path lookup; they also return before AVX2. The 32-63B
miss rows never enter AVX2; the final byte is checked once and the scalar tail
starts below it, so the failed byte is not tested twice. The short rows are
included so that setup cost is not hidden by the bulk numbers. Compile time, peak
RSS, object/archive bytes, and linked bytes are in the resource table below. Runtime process rows compare three separate
executables: the option-off C++ fallback, the option-on binary running its C++
path, and the option-on binary running its Rust path. That isolates both the
linked-code RSS impact of enabling the port and the backend loop; the
`--bench-backend` flag alone on one binary cannot do that. The crate uses `opt-level = "s"` to keep the linked size within the gate.
The staged archive is 7,632 bytes with `PRUNE_ARCHIVE` and `STRIP_DEBUG`. With
all other Rust ports held equal, the stripped stable binary is 1,575,264 bytes
with the option off and 1,571,392 bytes with it on (3,872 bytes smaller); the
unstripped binary is 1,580,776 versus 1,576,904 (3,872 bytes smaller). The
contents differ because the implementations differ. The size win comes from
dropping the SSE2 case/search blocks and sharing the lower/upper ABI.
`llvm-config --system-libs support` emits `-lllvm_stringref`; the archive
installs with the `LLVMSupport` component. Build-tree and installed
`find_package(LLVM)` consumers link `LLVMSupport` without adding a library
search directory. `STRINGREF` is listed in `LLVM_CONFIG_RUST_SUPPORT_PORTS`, so
`LLVMConfig.cmake` creates the `llvm_stringref` imported target in both
packages.

```sh
(cd llvm/lib/Support/rust/stringref &&
  cargo fmt --check && cargo clippy --all-targets -- -D warnings && cargo test &&
  cargo build --release --locked)

ninja -C build check-llvm-rust-stringref
```

## Eighteenth port: StringRef edit distance

`llvm/lib/Support/rust/stringref` also ports `StringRef::edit_distance` and
`StringRef::edit_distance_insensitive` behind `LLVM_ENABLE_RUST_STRINGREF`.
The public header, class layout, default arguments, and the C++ option-off
bodies are unchanged. With the option on, both methods call the same
`llvm_stringref_edit_distance` entry point with an `insensitive` flag; the
original C++ dynamic-programming instantiation is not linked in that
configuration.

The core keeps the exact `AllowReplacements` and `MaxEditDistance` contract.
For a shorter side of at most eight bytes it uses an 8-bit Myers bit-vector;
up to 64 bytes it uses a 64-bit Myers bit-vector for replacements and a
bit-parallel LCS recurrence for `AllowReplacements == false`. The 8-bit path
avoids the 2 KiB mask array for option-name-sized inputs. Inputs longer than
64 bytes use a scalar row DP allocated with `malloc`; allocation failure aborts,
matching LLVM's allocation-failure behavior. `MaxEditDistance` returns
`MaxEditDistance + 1` once the exact distance exceeds the limit, and the
size-difference shortcut is preserved. Insensitive comparison folds only
`A-Z`, matching `llvm::toLower`.

`test/differential.cpp` now compares the public methods with an independent
C++ row DP over 1,151,212 checks, including random lengths up to 80 bytes,
both replacement modes, insensitive mode, and seven `MaxEditDistance` values.
`test/stable.cpp` adds golden checks for empty input, `kitten`/`sitting`, the
no-replacement path, insensitive input, a bounded search, and 65-byte inputs
that exercise the scalar fallback. Nine crate tests compare all paths with a
row-DP oracle, including random 65-200 byte inputs. `cargo fmt`, `cargo clippy
--all-targets -- -D warnings`, and `cargo test` pass.

Five pinned runs on this Zen 4 host compare the exact C++ row DP (the same
`SmallVector<unsigned, 64>` shape as the option-off body) with the public Rust
methods through the C++ wrapper:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `edit_distance` 8 B | 91.20 (87.94-121.48) | 71.56 (71.24-78.65) | 1.27x (1.23-1.54) |
| `edit_distance` 16 B | 341.59 (338.06-364.22) | 146.95 (143.52-149.19) | 2.36x (2.30-2.44) |
| `edit_distance` 32 B | 1,498.38 (1,476.73-1,665.78) | 275.89 (272.96-278.84) | 5.41x (5.35-6.04) |
| `edit_distance` 64 B | 6,276.06 (6,269.34-6,291.59) | 545.21 (544.23-550.92) | 11.52x (11.39-11.53) |
| no replacements, 32 B | 1,173.66 (1,169.61-1,199.72) | 197.63 (196.88-201.83) | 5.96x (5.80-6.01) |
| insensitive, 32 B | 2,150.19 (2,145.83-2,187.29) | 275.24 (273.44-303.53) | 7.84x (7.16-7.91) |
| `MaxEditDistance=2`, 32 B | 696.44 (694.18-753.62) | 1,455.60 (1,453.49-1,470.47) | 0.48x (0.47-0.52) |

The 8 B row is the call-bound case; the gain grows with the quadratic C++ row
cost. The bounded `MaxEditDistance` row is the exception: C++ early-exits as
soon as a row minimum exceeds the bound, while the Rust port has to preserve
that exact early-exit result, so it uses the scalar row path and is 0.48x
there. The unbounded rows, which are the common `edit_distance` calls, are
1.27-11.52x faster. Edit-only runtime process rows, measured with
`--bench=edit --bench-backend=cpp|rust`, five pinned runs: C++ 1,581.57 ms and
4.12 MiB peak RSS (range 4.12-4.38); Rust 384.95 ms and 4.25 MiB (range
4.12-4.38). Peak RSS is page-granular and the ranges overlap; the maximum is
identical. The whole edit benchmark's Rust runtime is 4.11x shorter.

The C++ fallback removal is what keeps the final linked binary inside the size
gate: the stripped `llvm-stringref-stable` is 1,556,080 bytes with Rust and
1,556,136 bytes with C++ (56 bytes smaller), and the stripped Rust archive is
2,485,918 bytes. The scalar fallback above 64 bytes is not part of the speed
claim; typical command-line, option, and FileCheck inputs fit the bit-vector
paths. A clean `LLVMSupport` build from empty directories measures 54,715.72 ms
and 321.49 MiB peak RSS with Rust against 55,122.06 ms and 321.59 MiB with the
C++ fallback, so the compile and RSS gates pass.

## Nineteenth port: StringRef find

`llvm/lib/Support/rust/stringref` now also ports
`StringRef::find(StringRef, From)` behind `LLVM_ENABLE_RUST_STRINGREF`. The
C++ body, including its Boyer-Moore-Horspool table, is not compiled when the
option is on; the option-off body and preprocessed source remain unchanged.
The Rust core preserves all edge cases: `From > size()` returns `npos`, an
empty needle returns `From`, a needle longer than the remaining haystack
returns `npos`, and one-byte needles use the platform `memchr`.

The common path scans for the first needle byte with `memchr`, checks the last
needle byte, then compares the slice. The first-byte scan reuses the same libc
`memchr` as C++, so one-byte searches stay at parity; the gain comes from
replacing the C++ naive two-byte loop and the byte-at-a-time bad-character
loop with a vectorized candidate scan.

`test/differential.cpp` adds 3,000 find cases and 255,000 checks, covering
empty, one-byte, two-byte, 16/64/127/255/256/1024-byte needles, embedded NULs,
high bytes, hits at the start/middle/end, misses, mutated last bytes, and
`From` values at 0, 1, half, size, and size+1. The full corpus is now
1,406,212 checks with zero mismatches with the option on and off. The stable
test adds empty, hit, miss, `From == size`, `From > size`, and 64-byte
goldens. Ten crate tests pass.

Five pinned runs on this Zen 4 host, C++ `ref_find` versus the Rust wrapper:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| 1-byte miss, 64 KiB | 620.87 (614.27-622.08) | 623.00 (620.42-630.24) | 0.99x (0.99-1.00) |
| 1-byte hit, 64 KiB | 619.80 (611.64-634.48) | 625.51 (624.66-639.23) | 0.99x (0.97-0.99) |
| 2-byte miss, 64 KiB | 19,702.72 (19,425.61-21,096.00) | 620.15 (618.95-640.52) | 31.80x (30.67-33.41) |
| 2-byte hit, 64 KiB | 19,711.43 (19,372.56-20,494.89) | 618.45 (616.52-702.67) | 31.42x (29.17-32.93) |
| 16-byte miss, 64 KiB | 230,958.96 (211,749.95-234,421.33) | 624.46 (624.27-628.76) | 367.32x (339.09-375.51) |
| 16-byte hit, 64 KiB | 216,961.81 (213,076.98-235,378.56) | 627.35 (622.25-687.04) | 341.45x (325.25-373.02) |
| 64-byte miss, 64 KiB | 229,492.20 (221,440.48-238,437.87) | 624.96 (618.33-680.44) | 371.15x (325.44-377.35) |
| 64-byte hit, 64 KiB | 236,887.39 (232,749.17-252,266.59) | 629.99 (624.44-637.20) | 372.92x (371.15-400.43) |
| 2-byte miss, 4 KiB | 1,212.86 (1,208.33-1,287.58) | 32.25 (32.20-32.40) | 37.62x (37.39-39.99) |

The one-byte rows are call-bound parity because both sides call `memchr`; the
multi-byte rows are the reason for the port. Find-only process rows over ten
pinned runs are C++ 1,948.74 ms and 4.25 MiB median peak RSS (range
4.12-4.50), Rust 14.28 ms and 4.38 MiB (range 4.25-4.50); the peak maximum is
equal and the median difference is one page. The expanded stable binary is
1,556,104 bytes with Rust and 1,560,232 with C++ (4,128 bytes smaller), the
stripped Rust archive is 2,486,782 bytes, and a clean `LLVMSupport` build from
empty directories is 54,274.43 ms / 321.49 MiB with Rust versus 54,389.05 ms /
321.56 MiB with C++. Option-off preprocessed `StringRef.cpp` is identical to
the phase-10 baseline.

## Twentieth port: case-insensitive StringRef searches

The same crate now ports `find_insensitive(char)`,
`find_insensitive(StringRef)`, `rfind_insensitive(char)`, and
`rfind_insensitive(StringRef)` behind `LLVM_ENABLE_RUST_STRINGREF`. The four
naive C++ bodies are not compiled when the option is on; option-off
preprocessed `StringRef.cpp` remains identical to the phase-19 baseline.

Direct character searches fold the target byte and scan both cases with
`memchr`; fixed-string searches scan the first byte's two cases in one forward
pass before comparing each candidate, so a dense single-case haystack stays
linear instead of rescanning the suffix for the absent case. Reverse searches
reuse the existing AVX2 `find_last_of` path through a two-byte case-folded set.
Empty needles preserve the C++ quirks: `find_insensitive("", From)` returns
`From` even past the end, and `rfind_insensitive("")` returns `size()`.
Embedded NULs and high bytes fold only `A-Z`, matching `toLower`.

The differential corpus now has 1,950,212 checks and zero mismatches with the
option on and off, including 3,000 case-insensitive cases over every byte
value, seven target characters, six `From` values including `npos`, and
needles of 0/1/2/3/16/64/255/1024 bytes. Dense near-miss regressions run once
for 64 KiB and 1 MiB lowercase and 1 MiB uppercase inputs rather than inside
the 3,000-case loop. The stable test adds forward, reverse,
empty, miss, and past-the-end goldens. Eleven crate tests pass.

Five pinned runs on this Zen 4 host, exact C++ references versus the Rust
wrappers:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `find_insensitive` char miss, 64 KiB | 40,905.24 (40,518.86-42,064.40) | 1,239.15 (1,219.71-1,256.60) | 32.83x (32.55-34.49) |
| `find_insensitive` char hit, 64 KiB | 41,140.98 (40,577.74-43,157.60) | 1,230.49 (1,220.90-1,276.73) | 33.70x (31.80-34.67) |
| `find_insensitive` 2 B miss, 64 KiB | 142,657.58 (137,161.29-156,213.59) | 1,236.91 (1,227.96-1,241.61) | 115.26x (110.89-125.82) |
| `find_insensitive` 2 B hit, 64 KiB | 158,853.70 (155,888.97-165,927.49) | 1,231.99 (1,226.42-1,240.90) | 129.18x (125.63-134.28) |
| `find_insensitive` 16 B miss, 64 KiB | 158,166.11 (139,472.61-169,136.48) | 1,230.62 (1,227.27-1,301.85) | 128.64x (113.34-130.74) |
| `find_insensitive` 16 B hit, 64 KiB | 156,912.20 (156,547.06-179,229.81) | 1,252.51 (1,246.03-1,395.43) | 125.55x (117.40-128.44) |
| `rfind_insensitive` char miss, 64 KiB | 39,214.76 (38,723.55-41,846.65) | 2,435.82 (2,418.33-2,478.74) | 16.10x (15.99-16.88) |
| `rfind_insensitive` char hit, 64 KiB | 38,885.34 (38,762.04-44,701.62) | 2,451.52 (2,436.74-2,814.38) | 15.85x (15.82-16.33) |
| `rfind_insensitive` 2 B miss, 64 KiB | 141,650.89 (137,338.14-152,914.60) | 2,475.04 (2,451.68-2,525.42) | 56.54x (55.49-60.68) |
| `rfind_insensitive` 2 B hit, 64 KiB | 139,338.42 (138,504.65-151,866.76) | 2,450.37 (2,446.84-2,517.89) | 56.67x (55.01-62.07) |
| `rfind_insensitive` 16 B miss, 64 KiB | 140,183.74 (138,572.76-142,547.86) | 2,472.63 (2,444.43-2,498.97) | 56.69x (56.22-57.11) |
| `rfind_insensitive` 16 B hit, 64 KiB | 139,040.40 (137,339.92-142,190.68) | 2,557.47 (2,473.16-2,607.55) | 55.53x (53.62-55.78) |

The dense near-miss regression added after the review measures 1 MiB of `a`
with literal `ab`: C++ 5,551,002.88 ns versus Rust 3,205,205.98 ns (1.73x),
and 1 MiB of `A` with `ab`: C++ 5,527,732.93 ns versus Rust 3,295,486.06 ns
(1.68x). A 1 MiB first-byte miss (`z` against `a`) is 26.38x faster. These
are single focused runs, not the five-run table above.

Insensitive-only process rows over five pinned runs are C++ 2,686.60 ms and
5.38 MiB median peak RSS (range 5.38-5.62), Rust 49.19 ms and 5.50 MiB (range
5.38-5.62); the peak maxima are equal. The stable binary is 1,556,336 bytes
with Rust and 1,560,232 with C++ (3,896 bytes smaller), the stripped Rust
archive is 2,489,562 bytes, and a clean `LLVMSupport` build is 53,154.43 ms /
321.98 MiB with Rust versus 53,262.61 ms / 321.89 MiB with C++.

## Twenty-first port: case-insensitive StringRef comparison

The crate now ports `StringRef::compare_insensitive`,
`StringRef::starts_with_insensitive`, and `StringRef::ends_with_insensitive`
behind `LLVM_ENABLE_RUST_STRINGREF`. The scalar C++ `ascii_strncasecmp` loop
and its three callers are not compiled when the option is on. Starts/ends
reuse the Rust compare entry point on a prefix/suffix slice, so the three
operations share one AVX2 fold-and-compare loop.

The comparison folds only `A-Z`; high bytes and NULs are untouched, and the
`-1/0/1` result and length tie-break match C++ exactly. The differential
corpus grows to 1,822,206 checks with zero mismatches on and off, including
4,000 compare cases, prefix/suffix hits and misses, mutated last bytes, every
byte value, and case-folded random inputs. The stable test adds compare,
prefix, suffix, empty, and too-long goldens. Twelve crate tests pass.

Five pinned runs on this Zen 4 host, exact C++ references versus the Rust
wrappers:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `compare_insensitive` equal, 64 KiB | 62,211.07 (61,029.11-63,126.74) | 1,899.46 (1,880.07-2,180.97) | 32.70x (28.94-32.80) |
| `compare_insensitive` diff last, 64 KiB | 62,603.91 (61,704.55-63,271.16) | 1,862.56 (1,849.04-1,994.22) | 33.38x (31.73-33.76) |
| `starts_with_insensitive`, 64 KiB | 62,955.82 (61,118.08-65,589.21) | 1,903.28 (1,861.22-2,064.05) | 32.84x (30.50-34.46) |
| `starts_with_insensitive` miss, 64 KiB | 62,049.68 (61,895.38-68,191.48) | 1,930.73 (1,843.87-2,930.47) | 33.24x (23.27-34.37) |
| `ends_with_insensitive`, 64 KiB | 61,146.52 (61,027.93-71,728.07) | 1,885.04 (1,857.53-1,920.67) | 32.62x (31.84-38.27) |
| `ends_with_insensitive` miss, 64 KiB | 63,919.10 (61,438.95-65,491.43) | 1,862.18 (1,843.58-1,867.88) | 34.32x (32.89-35.33) |

Compare-only process rows over five pinned runs are C++ 757.82 ms and 5.27
MiB median peak RSS (range 5.15-5.28), Rust 27.12 ms and 5.28 MiB (range
5.28-5.41); the ranges overlap and the difference is one page.

The fully stripped (`strip --strip-all`) stable binary is 1,218,928 bytes with
Rust and 1,218,992 with C++ (64 bytes smaller); with only debug symbols
stripped it is 1,560,496 versus 1,560,232 (264 bytes, 0.017%, larger) because
of Rust symbol and unwind metadata. The stripped Rust archive is 2,490,618
bytes. Two clean `LLVMSupport` samples from empty directories span 53,793.43-
56,839.39 ms with Rust and 53,068.48-54,376.07 ms with C++, with RSS
321.87-322.04 versus 321.73-321.93 MiB; the ranges overlap. Option-off
preprocessed `StringRef.cpp` remains identical to the phase-20 baseline.

## Twenty-second port: reverse StringRef search

`StringRef::rfind(StringRef)` is now ported behind
`LLVM_ENABLE_RUST_STRINGREF`. The C++ `std::string_view::rfind` call is not
compiled when the option is on. Rust scans backwards for the first byte with
the existing AVX2 `find_last_of` path and checks the full needle at each
candidate; one-byte needles use that path directly. Empty needles return
`size()`, longer needles return `npos`, and overlapping candidates are checked
in reverse order, matching C++ exactly.

The differential corpus grows to 1,825,206 checks with zero mismatches on and
off, including 3,000 reverse-search cases with random haystacks, needles from
0 to 299 bytes, forced suffix/prefix hits, all byte values, and lengths beyond
the haystack. The stable test adds last-occurrence, empty, missing, and
too-long goldens. Thirteen crate tests pass.

Five pinned runs on this Zen 4 host, exact C++ references versus the Rust
wrappers:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `rfind` 1 B miss, 64 KiB | 179,520.84 (174,371.38-194,829.25) | 1,992.39 (1,825.17-3,356.57) | 89.33x (53.52-105.00) |
| `rfind` 2 B miss, 64 KiB | 177,328.81 (174,944.98-196,416.24) | 1,896.66 (1,840.87-2,102.78) | 94.00x (92.73-96.33) |
| `rfind` 16 B miss, 64 KiB | 177,075.92 (175,018.41-194,011.04) | 1,895.87 (1,843.60-2,135.64) | 95.00x (82.91-100.16) |
| `rfind` 2 B hit at end, 64 KiB | 5.43 (5.19-5.67) | 6.14 (6.14-6.50) | 0.88x (0.80-0.92) |
| `rfind` 16 B hit at start, 64 KiB | 195,480.16 (194,046.30-196,951.67) | 1,954.11 (1,844.67-2,522.45) | 99.30x (77.50-106.77) |

The hit-at-end row is call-bound: C++ returns without scanning, while the Rust
wrapper pays one FFI call. Keep it visible as the documented exception; every
row that scans the haystack is 89-99x faster.

Reverse-only process rows over five pinned runs are C++ 1,591.30 ms and 5.34
MiB median peak RSS (range 5.21-5.46), Rust 20.27 ms and 5.47 MiB (range
5.46-5.59); the RSS ranges overlap at one page.

Fully stripped, the stable binary remains 64 bytes smaller than C++
(1,218,992 off, 1,218,928 on); with debug symbols only stripped it is 1,560,536
versus 1,560,232 (304 bytes, 0.019%, larger). The stripped Rust archive is
2,491,818 bytes. A clean `LLVMSupport` sample is C++ 55,050.46 ms / 321.96 MiB
versus Rust 55,288.27 ms / 322.08 MiB (0.4% wall, 0.12 MiB), and option-off
preprocessed `StringRef.cpp` remains identical to the phase-21 baseline.

## Twenty-third port: numeric StringRef comparison

`StringRef::compare_numeric` is now ported behind
`LLVM_ENABLE_RUST_STRINGREF`; the scalar C++ loop is not compiled when the
option is on. Rust finds digit-run ends with an AVX2 `0`-`9` mask, compares
equal-length runs with a slice comparison, and preserves the C++ rules: the
longer digit run wins, equal runs fall through to the next character, and the
final tie-break is length. The run limits are the full string lengths, so a
digit run that continues past the shorter string still produces the same
result as C++.

The differential corpus grows to 1,829,206 checks with zero mismatches on and
off, including 4,000 numeric cases with random digit/letter mixes, forced long
runs, equal and differing last digits, and length differences. The stable test
adds longer-run, shorter-run, equal, leading-zero, and length goldens. Fourteen
crate tests pass.

Five pinned runs on this Zen 4 host, exact C++ references versus the Rust
wrappers:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `compare_numeric` equal digits, 64 KiB | 50,356.20 (49,930.77-52,359.36) | 3,593.79 (3,582.48-3,606.09) | 14.01x (13.89-14.52) |
| `compare_numeric` diff last digit, 64 KiB | 50,981.68 (49,563.93-51,205.50) | 3,564.49 (3,547.16-3,577.04) | 14.25x (13.90-14.38) |
| `compare_numeric` longer digits, 64 KiB | 49,402.41 (49,025.47-51,520.73) | 2,373.18 (2,367.70-2,394.48) | 20.77x (20.56-21.76) |

Numeric-only process rows over five pinned runs are C++ 306.90 ms and 5.40
MiB median peak RSS (range 5.40-5.53), Rust 24.14 ms and 5.62 MiB (range
5.53-5.75); the RSS ranges touch at one page.

Fully stripped, the stable binary remains 64 bytes smaller than C++
(1,218,992 off, 1,218,928 on); with debug symbols only stripped it is 1,560,592
versus 1,560,232 (360 bytes, 0.023%, larger). The stripped Rust archive is
2,493,270 bytes. A clean `LLVMSupport` sample is C++ 53,999.46 ms / 322.03 MiB
versus Rust 53,826.29 ms / 322.20 MiB; option-off preprocessed `StringRef.cpp`
remains identical to the phase-22 baseline.

## Twenty-fourth port: non-overlapping StringRef count

`StringRef::count` is now ported behind `LLVM_ENABLE_RUST_STRINGREF`; the C++
body that calls `find` repeatedly is not compiled when the option is on. Rust
uses a hybrid: a missing first byte returns zero after one `memchr` scan,
sparse candidates use the existing `find` loop, and dense candidates switch to
a single scalar pass. Two-byte needles use an unaligned `u16` comparison to
avoid per-candidate slice work. All results are non-overlapping and preserve
the C++ legacy rule that an empty needle counts zero.

The differential corpus grows to 1,850,206 checks with zero mismatches on and
off, including 3,000 count cases with haystacks up to 8 KiB and needles of
0/1/2/3/16/64/255 bytes. The stable test adds overlapping, empty, missing, and
too-long goldens. Fifteen crate tests pass.

Five pinned runs on this Zen 4 host, exact C++ references versus the Rust
wrappers:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `count` 2 B miss, 64 KiB | 20,803.14 (19,629.13-25,512.67) | 628.34 (619.66-636.20) | 33.12x (31.14-40.10) |
| `count` 2 B hit, 64 KiB | 94,214.52 (92,854.94-99,207.84) | 22,218.24 (19,509.95-33,733.72) | 4.24x (2.94-5.08) |
| `count` 16 B miss, 64 KiB | 206,989.11 (204,502.75-207,458.96) | 629.98 (619.91-678.05) | 329.23x (305.27-329.89) |
| `count` 16 B hit, 64 KiB | 46,728.26 (45,445.91-50,885.72) | 12,288.06 (12,138.45-15,794.61) | 3.80x (3.19-4.14) |

Count-only process rows over five pinned runs are C++ 726.17 ms and 5.75 MiB
median peak RSS (range 5.62-5.75), Rust 71.28 ms and 5.88 MiB (range
5.75-6.00); the RSS ranges touch at one page.

Fully stripped, the stable binary remains 64 bytes smaller than C++
(1,218,992 off, 1,218,928 on); with debug symbols only stripped it is 1,560,640
versus 1,560,232 (408 bytes, 0.026%, larger). The stripped Rust archive is
2,494,542 bytes. A clean `LLVMSupport` sample is C++ 53,969.07 ms / 321.93 MiB
versus Rust 53,659.80 ms / 322.06 MiB; option-off preprocessed `StringRef.cpp`
remains identical to the phase-23 baseline.

## Twenty-fifth port: unsigned and signed integer parsing

`getAutoSenseRadix`, `consumeUnsignedInteger`, and `consumeSignedInteger` are
now ported behind `LLVM_ENABLE_RUST_STRINGREF`; `getAsUnsignedInteger` and
`getAsSignedInteger` call the Rust consumers and keep their whole-string check
in C++. Rust preserves the C++ autosense prefixes (`0x`, `0b`, `0o`, leading
zero octal), leaves the input unchanged on overflow, and reproduces the
wrapped result the C++ loop would have produced. Radix 10 and 16 consume eight
digits per iteration, with a `u64` "00000000" fast path; overflow falls back to
the scalar loop at the same digit so the failure result is unchanged.

The differential corpus grows to 1,950,206 checks with zero mismatches on and
off, including 4,000 parse cases over radices 0/2/8/10/16/36, signs, prefixes,
invalid characters, 0-255 byte inputs, and overflow. The stable test adds
`0x2a`, `42x`, `-42`, and `0b101` goldens. Seventeen crate tests pass.

Five pinned runs on this Zen 4 host, exact C++ references versus the Rust
wrappers:

| Operation | C++ ns | Rust ns | Speedup |
|-----------|--------|---------|---------|
| `getAsUnsignedInteger` dec zeros, 64 KiB | 135,103.73 (135,033.10-135,475.11) | 7,645.28 (7,594.93-7,834.70) | 17.66x (17.24-17.83) |
| `getAsUnsignedInteger` hex zeros, 64 KiB | 135,307.17 (134,854.39-135,676.42) | 8,268.66 (7,762.66-9,216.31) | 16.40x (14.72-17.40) |
| `getAsSignedInteger` dec zeros, 64 KiB | 134,982.59 (134,966.61-135,892.87) | 7,637.65 (7,601.49-7,820.34) | 17.67x (17.31-17.88) |

Parse-only process rows over five pinned runs are C++ 816.48 ms and 5.75 MiB
median peak RSS (range 5.75-5.88), Rust 53.37 ms and 6.00 MiB (range
5.75-6.12); the RSS ranges touch at one page.

Fully stripped, the stable binary remains 64 bytes smaller than C++
(1,218,992 off, 1,218,928 on); with debug symbols only stripped it is 1,560,632
versus 1,560,232 (400 bytes, 0.026%, larger). The stripped Rust archive is
2,497,386 bytes. A clean `LLVMSupport` sample is C++ 53,980.84 ms / 322.04 MiB
versus Rust 53,816.50 ms / 322.11 MiB; option-off preprocessed `StringRef.cpp`
remains identical to the phase-24 baseline.

## Twenty-sixth port: signed division-by-constant magic

`SignedDivisionByConstantInfo::get` now uses a Rust fast path for widths 3
through 64 behind `LLVM_ENABLE_RUST_DIVISION`. The Rust code reproduces the
Hacker's Delight loop with `u64` arithmetic and explicit width masking; widths
above 64 and any rejected edge case fall back to the existing `APInt` body, so
the public layout and results are unchanged. `UnsignedDivisionByConstantInfo`
is not ported in this phase.

The differential corpus is 18,600 random divisors covering every width from 3
to 64, with zero mismatches on and off. The stable test covers 32-bit `3` and
`7` and 64-bit `3`; the crate has two unit tests. Five pinned runs on this Zen
4 host, C++ `APInt` reference versus the Rust fast path:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 32 | 404.47 (386.48-524.77) | 68.87 (67.27-89.99) | 5.83x (5.36-6.62) |
| 64 | 914.82 (815.34-1081.58) | 132.46 (129.58-135.89) | 6.91x (6.21-7.96) |

The combined differential process takes 50.25 ms with 4.00 MiB peak RSS over
five runs; it includes the C++ reference checks and benchmark.

Fully stripped, the stable binary grows by 3,236 bytes (1,223,104 off,
1,223,040 on, 0.265%) because the `APInt` fallback remains; with debug symbols
stripped only it grows by 440 bytes (1,564,904 versus 1,564,464, 0.028%). The
stripped Rust archive is 1,566 bytes. A clean `LLVMSupport` sample is C++
53,998.40 ms / 322.07 MiB versus Rust 53,735.94 ms / 322.04 MiB; option-off
preprocessed `DivisionByConstantInfo.cpp` remains identical to the phase-25
baseline. This phase trades 3.2 KiB for a 5.8-6.9x speedup on the common
32/64-bit path.

## Twenty-seventh port: unsigned division-by-constant magic

`UnsignedDivisionByConstantInfo::get` now has a Rust fast path for widths 2
through 64 with `LeadingZeros == 0`, `AllowWidenOptimization == false`, and
either even-divisor mode. Nonzero leading-zero requests, widening, and widths
above 64 fall back to the existing `APInt` body, so the public layout and
results are unchanged. The Rust implementation keeps the add indicator, pre-
and post-shifts, and the even-divisor pre-shift rule.

The differential corpus grows to 37,500 checks: 18,600 signed and 18,900
unsigned divisors over every width, with zero mismatches on and off. The
stable test adds unsigned `3` and `7`; the crate has three unit tests. Five
pinned runs on this Zen 4 host, C++ `APInt` reference versus the Rust fast
path:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| signed 32 | 410.36 (404.93-461.04) | 65.22 (64.82-68.82) | 6.30x (6.25-6.70) |
| signed 64 | 945.84 (893.22-960.76) | 133.95 (132.41-135.62) | 7.06x (6.59-7.26) |
| unsigned 32 | 928.88 (891.46-992.85) | 86.86 (85.01-93.57) | 10.49x (10.39-11.19) |
| unsigned 64 | 1,912.45 (1,896.04-1,930.74) | 161.95 (161.44-179.76) | 11.78x (10.74-11.81) |

The combined differential process takes 158.27 ms with 4.00 MiB peak RSS over
five runs; it includes the C++ reference checks and benchmark.

Fully stripped, the stable binary grows by 4,644 bytes (1,223,104 off,
1,223,040 on, 0.380%) because both `APInt` fallbacks remain; with debug symbols
stripped only it grows by 488 bytes (1,564,952 versus 1,564,464, 0.031%). The
stripped Rust archive is 2,928 bytes. A clean `LLVMSupport` sample is C++
54,852.93 ms / 322.04 MiB versus Rust 54,954.62 ms / 321.98 MiB; option-off
preprocessed `DivisionByConstantInfo.cpp` remains identical to the phase-26
baseline.

## Twenty-eighth port: widened unsigned division magic

The unsigned fast path now also covers `AllowWidenOptimization == true` for
widths 2 through 64 with `LeadingZeros == 0`. When the add case needs a
doubled magic constant, Rust computes the 2W-bit value in `u128` and returns
it as two 64-bit halves; C++ assembles the `APInt` with the original bit
width. Nonzero leading-zero requests and widths above 64 still fall back to
the existing `APInt` body, so the public layout is unchanged.

The differential corpus stays at 37,500 checks, now varying both even-divisor
and widen modes; there are zero mismatches on and off. The stable test adds a
widen case. Five pinned runs on this Zen 4 host, C++ `APInt` reference versus
the Rust fast path:

| Case | C++ ns | Rust ns | Speedup |
|------|--------|---------|---------|
| signed 32 | 429.03 (419.89-432.22) | 64.47 (64.10-65.34) | 6.64x (6.51-6.73) |
| signed 64 | 915.25 (881.77-1,043.12) | 130.85 (127.83-136.39) | 6.82x (6.67-8.16) |
| unsigned 32 | 915.04 (911.07-934.64) | 88.35 (88.12-90.31) | 10.38x (10.09-10.46) |
| unsigned 64 | 1,942.05 (1,897.96-2,003.11) | 167.10 (167.04-171.17) | 11.62x (11.18-11.83) |
| widen 32 | 939.25 (929.18-962.10) | 92.56 (91.80-95.67) | 10.12x (9.88-10.39) |
| widen 64 | 1,962.37 (1,943.53-2,064.63) | 175.00 (173.82-184.07) | 11.20x (11.16-11.42) |

The combined differential process takes 237.77 ms with 4.00 MiB peak RSS over
five runs; it includes the C++ reference checks and benchmark.

Fully stripped, the stable binary grows by 4,032 bytes (1,227,136 versus
1,223,104, 0.330%) because the `APInt` fallbacks remain; with debug symbols
stripped only it grows by 4,584 bytes (1,569,048 versus 1,564,464, 0.293%).
The stripped Rust archive is 3,432 bytes. A clean `LLVMSupport` sample is C++
53,840.84 ms / 321.91 MiB versus Rust 53,967.12 ms / 321.99 MiB; option-off
preprocessed `DivisionByConstantInfo.cpp` remains identical to the phase-27
baseline.

## Twenty-ninth port: unsigned division with leading zeros

The unsigned fast path now handles every valid `LeadingZeros` value for
widths 2 through 64, not just zero. The previous Rust port computed `NC` from
an unmasked 64-bit subtraction, which only matched `APInt` when the leading
zeros were zero; the subtraction is now masked to the divisor width before the
remainder, matching `APInt` for all leading-zero values. Nonzero leading-zero
cases and widths above 64 still fall back to the `APInt` body when Rust
rejects an input, so the public layout is unchanged.

The differential corpus is 36,876 checks across widths, leading-zero values,
even-divisor mode, and widen mode, with zero mismatches on and off. The stable
test covers signed, unsigned, and widen. Five pinned runs on this Zen 4 host,
C++ `APInt` reference versus the Rust fast path:

| Case | C++ ns | Rust ns | Speedup |
|------|--------|---------|---------|
| signed 32 | 384.21 (379.93-391.50) | 67.32 (66.09-68.38) | 5.76x (5.62-5.82) |
| signed 64 | 853.27 (847.27-894.78) | 137.74 (136.40-169.04) | 6.16x (5.14-6.50) |
| unsigned 32 | 883.77 (878.59-926.09) | 87.66 (87.60-93.44) | 10.02x (9.46-10.56) |
| unsigned 64 | 1,898.00 (1,878.44-1,914.22) | 168.77 (167.32-170.21) | 11.23x (11.15-11.39) |
| widen 32 | 931.72 (912.76-941.21) | 91.32 (90.56-100.51) | 10.07x (9.12-10.34) |
| widen 64 | 1,925.12 (1,915.29-1,992.17) | 175.27 (173.89-195.58) | 10.93x (10.19-11.12) |
| leading 32 | 882.20 (802.63-967.63) | 127.35 (126.42-132.71) | 6.92x (6.30-7.29) |
| leading 64 | 1,967.68 (1,961.07-2,024.77) | 308.50 (302.82-313.17) | 6.49x (6.26-6.58) |

The combined differential process takes 318.63 ms with 4.00 MiB peak RSS over
five runs; it includes the C++ reference checks and benchmark.

Fully stripped, the stable binary grows by 4,032 bytes (1,227,136 versus
1,223,104, 0.330%) because the `APInt` fallbacks remain; with debug symbols
stripped only it grows by 4,584 bytes (1,569,048 versus 1,564,464, 0.293%).
The stripped Rust archive is 3,440 bytes. A clean `LLVMSupport` sample is C++
53,960.55 ms / 321.85 MiB versus Rust 53,841.85 ms / 322.02 MiB; option-off
preprocessed `DivisionByConstantInfo.cpp` remains identical to the phase-28
baseline.

## Thirtieth port: integer fast path for `StringRef::getAsDouble`

`StringRef::getAsDouble` now tries a Rust fast path before constructing an
`APFloat`. The path accepts an optional sign followed by decimal digits,
returns exact zero for arbitrarily long all-zero literals, and converts values
up to 2^53 directly from `u64`; anything else, including fractions,
exponents, hex, whitespace, and larger integers, falls through to the existing
`APFloat` parser. This is deliberately a fast path rather than a replacement
for the full decimal parser.

The differential corpus is 5,026 checks over short integers, signed zero,
2^53 boundaries, 64 KiB zero runs, and 5,000 random 53-bit integers, with zero
mismatches against `APFloat` on and off. The StringRef check target also runs
the existing differential and stable tests. Five pinned runs on this Zen 4
host, C++ `APFloat` reference versus the Rust fast path:

| Case | C++ ns | Rust ns | Speedup |
|------|--------|---------|---------|
| 64 KiB zeros | 20,282.15 (19,715.37-20,998.76) | 2,554.05 (2,527.93-2,582.93) | 7.96x (7.72-8.31) |
| small integer | 134.75 (134.54-139.85) | 14.27 (14.26-14.98) | 9.43x (8.99-9.81) |
| negative 2^53-1 | 145.89 (145.68-154.60) | 21.50 (21.49-21.85) | 6.79x (6.67-7.19) |

The combined differential process takes 50.71 ms with 4.75 MiB peak RSS over
five runs. `.text` grows by 2,684 bytes (0.226%), while the fully stripped
file size is 64 bytes smaller because of section layout; with debug symbols
stripped only it grows by 456 bytes (1,560,688 versus 1,560,232, 0.029%).
The stripped StringRef Rust archive is 2,498,312 bytes in total. A clean
`LLVMSupport` sample is C++ 54,723.50 ms / 322.07 MiB versus Rust 54,465.64 ms
/ 321.86 MiB; option-off preprocessed `StringRef.cpp` remains identical to the
phase-29 baseline.

## Thirty-first port: integer-valued decimal fast path for `getAsDouble`

The Rust `getAsDouble` fast path now accepts decimal and exponent syntax whose
value is an exactly representable integer, not just bare digit strings. It
parses an optional sign, digits, an optional fraction, and an optional
exponent, trims fractional trailing zeros, and only succeeds when the scaled
value fits in 2^53. Arbitrarily long all-zero literals still return exact zero.
Fractions that are not integral, malformed input, and larger magnitudes fall
back to `APFloat`, so this remains a fast path rather than a full decimal
parser.

The differential corpus is 5,036 checks, including `123.000`, `1.23e2`,
`1.2300e2`, `100e-2`, `0.000e999`, signed zero, 2^53 boundaries, 64 KiB zero
runs, and 5,000 random 53-bit integers, with zero mismatches on and off. Five
pinned runs on this Zen 4 host:

| Case | C++ ns | Rust ns | Speedup |
|------|--------|---------|---------|
| 64 KiB zeros | 19,792.29 (19,538.23-19,931.38) | 2,415.97 (2,413.49-2,467.67) | 8.14x (8.06-8.23) |
| small integer | 139.47 (133.76-144.22) | 15.15 (15.15-16.27) | 8.86x (8.83-9.52) |
| negative 2^53-1 | 143.40 (140.71-172.99) | 23.84 (23.56-23.86) | 6.08x (5.90-7.25) |
| `123.000` | 130.72 (127.05-159.18) | 18.77 (18.77-19.01) | 6.96x (6.77-8.48) |
| `1.23e2` | 129.21 (126.25-131.01) | 13.71 (13.54-13.98) | 9.42x (9.04-9.60) |

The combined differential process takes 51.01 ms with 4.71 MiB peak RSS over
five runs. Fully stripped, the stable binary grows by 8,128 bytes (1,227,120
versus 1,218,992, 0.667%) and with debug symbols stripped only by 8,648 bytes
(1,568,880 versus 1,560,232, 0.554%); `.text` grows by 3,396 bytes. The
stripped StringRef Rust archive is 2,499,032 bytes in total. A clean
`LLVMSupport` sample is C++ 54,043.83 ms / 321.79 MiB versus Rust 53,743.01 ms
/ 322.08 MiB; option-off preprocessed `StringRef.cpp` remains identical to the
phase-30 baseline.

## Thirty-second port: APInt base-10 formatting

`APInt::toString` now routes base-10 formatting for widths 65 through 512 to a
new Rust crate behind `LLVM_ENABLE_RUST_APINT`. Rust converts little-endian
64-bit limbs in place, divides by 10^9 using `u128` intermediates, formats the
chunks, trims leading zeros, and applies three-digit separators. Signed
negation, prefixes, and the single-word path stay in C++; widths above 512 and
the non-decimal radices keep the existing `APInt` body, so the public layout
and API are unchanged.

The differential corpus is 9,600 checks over widths 65, 66, 96, 127, 128,
129, 191, 256, 257, 384, 511, and 512, with signed/unsigned and separators
varied, zero mismatches on and off. Five pinned runs on this Zen 4 host:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 128 | 873.71 (785.71-1,366.86) | 142.43 (138.12-193.76) | 5.89x (5.60-9.90) |
| 256 | 2,713.01 (2,556.43-3,724.04) | 308.92 (299.52-378.01) | 8.62x (8.50-9.85) |
| 512 | 9,274.00 (9,134.40-12,588.36) | 864.14 (860.07-966.10) | 10.60x (9.88-14.64) |

The combined differential process takes 63.97 ms with 4.00 MiB peak RSS over
five runs. The same test binary grows by 8,096 bytes fully stripped (1,227,104
versus 1,219,008, 0.664%) and by 8,728 bytes with debug symbols stripped only
(1,569,672 versus 1,560,944, 0.559%); `.text` grows by 5,328 bytes. The
stripped Rust archive is 4,414 bytes. A clean `LLVMSupport` sample is C++
54,207.91 ms / 321.84 MiB versus Rust 54,115.43 ms / 322.09 MiB; option-off
preprocessed `APInt.cpp` remains identical to the phase-31 baseline.

## Thirty-third port: APInt base-10 parsing

`StringRef::consumeInteger` now parses base-10 input into wide `APInt` values
through the Rust APInt crate. Rust consumes up to nine digits per step,
multiplies the destination limbs by the matching power of ten, and adds the
chunk with `u128` carry propagation. Leading-zero trimming, width estimation,
sign handling, prefixes, and every non-decimal radix remain in C++; overflow or
invalid input falls back to the existing `APInt` loop. The change covers
`consumeInteger` and therefore `getAsInteger`.

The differential corpus is 10,608 checks: 1,000 random decimal strings up to
300 digits, invalid suffixes, leading zeros, empty input, and the APInt
formatting cases, with zero mismatches on and off. Five pinned runs on this Zen
4 host:

| Digits | C++ ns | Rust ns | Speedup |
|--------|--------|---------|---------|
| 100 | 6,897.76 (6,887.87-7,099.65) | 175.01 (170.57-188.44) | 39.51x (36.60-41.39) |
| 300 | 79,384.05 (77,921.40-80,711.67) | 751.66 (737.21-758.45) | 105.67x (103.67-109.48) |
| 512 | 335,797.59 (322,039.61-343,023.13) | 1,774.77 (1,746.07-1,782.02) | 188.44x (181.13-196.16) |

The differential process takes 913.32 ms with 4.12 MiB peak RSS over five
runs, dominated by the C++ reference parse. The same test binary grows by 8,096
bytes fully stripped (1,231,216 versus 1,223,120, 0.662%) and by 8,792 bytes
with debug symbols stripped only (1,574,280 versus 1,565,488, 0.562%); `.text`
grows by 6,100 bytes. The stripped Rust archive is 5,472 bytes. A clean
`LLVMSupport` sample is C++ 53,932.18 ms / 322.03 MiB versus Rust 54,229.78 ms
/ 322.08 MiB, within run-to-run noise; option-off preprocessed `StringRef.cpp`
remains identical to the phase-32 baseline.

## Thirty-fourth port: APInt base-36 formatting

`APInt::toString` now sends both radix 10 and radix 36 through the Rust APInt
formatter for widths 65 through 512. Rust uses a const-generic specialization
for each radix: base 10 divides by 10^9 in nine-digit chunks, and base 36
divides by 36^12 in twelve-digit chunks. This keeps the divisor a compile-time
constant, avoiding a runtime `u128` division helper and the large runtime
archive it pulls in. Grouping is three digits for radix 10 and four for radix
36; upper-case output is supported. Signed negation, prefixes, the single-word
path, widths above 512, and the remaining radices stay in C++.

The differential corpus is 15,408 checks over widths 65-512, signed and
unsigned values, separators, upper/lower case, base 10, base 36, and the
base-10 parsing cases, with zero mismatches on and off. Five pinned runs on
this Zen 4 host:

| Case | C++ ns | Rust ns | Speedup |
|------|--------|---------|---------|
| radix 10, 128 bits | 800.23 (769.97-1,190.99) | 147.88 (144.22-156.01) | 5.41x (4.94-8.26) |
| radix 10, 256 bits | 2,609.74 (2,579.96-3,063.82) | 304.19 (301.84-369.11) | 8.58x (8.30-8.65) |
| radix 10, 512 bits | 9,142.95 (9,098.30-10,648.92) | 896.99 (894.82-983.24) | 10.21x (9.95-10.83) |
| radix 36, 256 bits | 1,602.40 (1,596.60-1,621.12) | 208.18 (206.10-215.72) | 7.67x (7.43-7.87) |
| radix 36, 512 bits | 5,818.88 (5,784.98-5,854.35) | 497.20 (494.56-509.19) | 11.70x (11.47-11.77) |

The differential process takes 940.90 ms with 4.25 MiB peak RSS over five
runs. The same test binary grows by 12,192 bytes fully stripped (1,235,312
versus 1,223,120, 0.997%) and by 12,824 bytes with debug symbols stripped only
(1,578,352 versus 1,565,528, 0.819%); `.text` grows by 8,468 bytes. The
stripped Rust archive is 7,712 bytes. Option-off preprocessed `APInt.cpp`
remains identical to the phase-33 baseline.

## Thirty-fifth port: APInt base-36 parsing

`StringRef::consumeInteger` and therefore `getAsInteger` now parse radix-36
input through the Rust APInt crate as well as radix 10. Rust consumes up to
twelve base-36 digits per chunk, multiplies the destination limbs by the
matching power of 36, and adds the chunk with `u128` carry propagation.
Leading-zero trimming, width estimation, signs, prefixes, overflow, and all
other radices stay in C++; invalid input falls back to the existing APInt loop.

The differential corpus is 15,916 checks: 1,000 random decimal strings up to
300 digits, 500 random base-36 strings up to 300 digits, invalid suffixes,
leading zeros, empty input, mixed case, and the formatting cases, with zero
mismatches on and off. Five pinned runs on this Zen 4 host:

| Digits | C++ ns | Rust ns | Speedup |
|--------|--------|---------|---------|
| 100 | 10,534.46 (10,439.42-14,025.94) | 261.18 (253.62-435.61) | 39.97x (32.20-43.54) |
| 300 | 161,995.16 (159,771.90-163,001.86) | 947.03 (941.20-952.72) | 170.94x (168.28-173.19) |
| 512 | 722,964.60 (712,391.49-750,563.64) | 2,201.80 (2,153.15-2,277.99) | 332.17x (319.39-334.43) |

The differential process takes 2,749.53 ms with 4.12 MiB peak RSS over five
runs, dominated by the C++ reference. The same test binary grows by 8,096
bytes fully stripped (1,235,312 versus 1,227,216, 0.660%) and by 8,720 bytes
with debug symbols stripped only (1,578,640 versus 1,569,920, 0.556%); `.text`
grows by 8,504 bytes. The stripped Rust archive is 7,502 bytes. Option-off
preprocessed `StringRef.cpp` remains identical to the phase-34 baseline.

## Thirty-sixth port: APInt power-of-two parsing

`StringRef::consumeInteger` and `getAsInteger` now parse binary, octal, and
hexadecimal input through the Rust APInt crate as well. Rust consumes up to 63
binary digits, 21 octal digits, or 15 hexadecimal digits per chunk, multiplies
the destination limbs by the matching power of the radix, and adds the chunk
with `u128` carry propagation. The chunk sizes keep every multiplier in a
`u64`, so the base-10 and base-36 paths keep their previous code shape.
Leading-zero trimming, width estimation, signs, prefixes, overflow, and all
other radices stay in C++; invalid input falls back to the existing APInt loop.

The differential corpus is 16,516 checks: random decimal, base-36, binary,
octal, and hexadecimal strings up to 300 digits, invalid suffixes, leading
zeros, empty input, mixed case, and the formatting cases, with zero mismatches
on and off. Five pinned runs on this Zen 4 host:

| Radix | Digits | C++ ns | Rust ns | Speedup |
|-------|--------|--------|---------|---------|
| 2 | 100 | 1,013.16 (1,011.34-1,091.47) | 176.56 (167.40-189.74) | 5.82x (5.40-6.05) |
| 2 | 512 | 8,184.42 (7,995.18-8,685.60) | 734.85 (731.07-745.71) | 11.15x (10.88-11.71) |
| 8 | 100 | 1,295.32 (1,288.29-1,331.97) | 185.72 (184.53-189.00) | 7.01x (6.85-7.17) |
| 8 | 512 | 17,919.64 (17,833.47-18,088.86) | 1,079.04 (1,076.58-1,139.04) | 16.64x (15.67-16.77) |
| 16 | 100 | 1,574.32 (1,468.74-1,596.67) | 200.53 (194.43-207.81) | 7.80x (7.55-8.05) |
| 16 | 512 | 24,636.70 (24,257.29-28,014.79) | 1,559.12 (1,502.17-2,629.70) | 15.80x (10.65-17.65) |

The differential process takes 2,931.65 ms with 4.12 MiB peak RSS over five
runs, dominated by the C++ references. The same test binary grows by 4,000
bytes fully stripped (1,239,408 versus 1,235,408, 0.324%) and by 4,624 bytes
with debug symbols stripped only (1,582,936 versus 1,578,312, 0.293%); `.text`
grows by 8,512 bytes. The stripped Rust archive is 7,830 bytes. Option-off
preprocessed `StringRef.cpp` remains identical to the phase-35 baseline.

## Thirty-seventh port: APInt formatting up to 4096 bits

`APInt::toString` now routes radix 10 and radix 36 through Rust up to 4096
bits instead of stopping at 512. The Rust formatter keeps a 64-word limb copy
and a 2048-byte reversed-digit buffer, so widths 1024, 2048, and 4096 avoid the
C++ divide-and-remainder loop. Widths above 4096, signed negation, prefixes,
and the single-word path remain in C++. A crate test formats a 2048-bit value
to cover the enlarged buffer directly.

The differential corpus is 20,116 checks over widths 65-4096, signed and
unsigned values, separators, upper/lower case, base 10, base 36, and all parsing
cases, with zero mismatches on and off. Five pinned runs on this Zen 4 host:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 1024 | 34,028.70 (33,974.77-34,499.88) | 2,991.20 (2,976.32-3,016.19) | 11.43x (11.37-11.44) |
| 2048 | 133,964.42 (133,222.83-134,286.47) | 10,680.06 (10,654.31-10,736.68) | 12.49x (12.46-12.59) |
| 4096 | 550,678.45 (549,968.08-554,657.28) | 40,726.10 (40,646.09-43,727.24) | 13.54x (12.59-13.65) |

The differential process takes 5,293.75 ms with 4.12 MiB peak RSS over five
runs. The test binary size is unchanged from phase 36: it is 4,000 bytes
larger than the option-off build fully stripped (1,239,408 versus 1,235,408,
0.324%) and 4,624 bytes larger with debug symbols stripped only (1,582,968
versus 1,578,344, 0.293%); `.text` grows by 8,512 bytes. The stripped Rust
archive is 7,830 bytes. Option-off preprocessed `APInt.cpp` remains identical
to the phase-36 baseline.

## Thirty-eighth port: APInt fromString

The `APInt(unsigned, StringRef, radix)` constructor now parses through Rust for
radices 2, 8, 10, 16, and 36. C++ keeps the sign, width assertions, single-word
assignment, two's-complement negation, and invalid-character fallback. Rust
writes the parsed limbs into a caller-owned buffer, so the constructor avoids
the per-digit `APInt` multiply that the old fixed-width loop performed.

The differential corpus is 20,616 checks: 500 constructor cases across all
five radices plus the existing parse, format, and large-width cases, with zero
mismatches on and off. Five pinned runs on this Zen 4 host:

| Radix | Digits | C++ ns | Rust ns | Speedup |
|-------|--------|--------|---------|---------|
| 10 | 100 | 213,167.71 (212,784.78-233,058.30) | 720.71 (707.39-725.49) | 298.17x (293.61-323.37) |
| 10 | 512 | 1,184,740.26 (1,161,640.07-1,208,909.86) | 3,238.73 (3,190.49-3,291.41) | 360.64x (355.00-373.54) |
| 36 | 100 | 226,518.53 (223,541.02-226,981.24) | 587.44 (579.00-598.72) | 380.55x (378.34-387.13) |
| 36 | 512 | 1,206,229.60 (1,199,399.77-1,273,435.10) | 2,628.21 (2,617.73-2,715.70) | 460.79x (441.65-484.53) |
| 16 | 100 | 222,301.94 (217,623.75-237,675.64) | 510.38 (500.80-515.17) | 433.76x (432.32-474.59) |
| 16 | 512 | 1,204,997.23 (1,172,702.19-1,230,170.66) | 2,317.40 (2,314.84-2,419.90) | 519.32x (488.77-530.84) |

The differential process takes 11,743.23 ms with 4.12 MiB peak RSS over five
runs, dominated by the C++ reference. The same test binary grows by 4,000
bytes fully stripped (1,243,504 versus 1,239,504, 0.323%) and by 4,696 bytes
with debug symbols stripped only (1,587,208 versus 1,582,512, 0.297%); `.text`
grows by 8,536 bytes. The stripped Rust archive is 7,830 bytes. Option-off
preprocessed `APInt.cpp` remains identical to the phase-37 baseline.

## Thirty-ninth port: APInt binary formatting

`APInt::toString` radix 2 now formats through Rust for widths 65 through 4096.
Rust expands each input byte with a 256-entry table that packs eight ASCII bits
into a `u64`, copies eight output bytes per table hit, reverses the digit
buffer, trims leading zeros, and then inserts the four-digit separators. This
replaces the C++ loop that shifts the whole APInt once per output bit. Signed
negation, prefixes, the single-word path, widths above 4096, and the other
radices remain in C++.

The differential corpus is 26,616 checks, including binary formatting at every
tested width, with zero mismatches on and off. Five pinned runs on this Zen 4
host:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 256 | 2,132.28 (2,099.12-2,269.77) | 158.66 (147.25-230.00) | 13.28x (9.87-14.59) |
| 512 | 6,196.14 (6,084.17-8,358.83) | 191.53 (179.69-235.93) | 32.07x (26.26-45.94) |
| 1024 | 19,442.65 (19,278.88-27,497.03) | 284.18 (269.61-416.68) | 68.28x (65.99-73.72) |
| 4096 | 247,558.60 (245,105.81-249,919.78) | 827.98 (813.08-835.04) | 299.52x (293.52-307.37) |

The differential process takes 13,272.01 ms with 4.12 MiB peak RSS over five
runs, dominated by the C++ reference. The same test binary grows by 12,192
bytes fully stripped (1,251,696 versus 1,239,504, 0.984%) and by 12,888 bytes
with debug symbols stripped only (1,595,672 versus 1,582,784, 0.814%); `.text`
grows by 11,680 bytes. The stripped Rust archive is 11,230 bytes. Option-off
preprocessed `APInt.cpp` remains identical to the phase-38 baseline.

## Fortieth port: APInt hexadecimal formatting

`APInt::toString` radix 16 now formats through Rust for widths 65 through 4096.
Rust looks up each 16-bit chunk in a 65536-entry table that packs four
lower-case hex digits into a `u32`, writes four bytes per lookup, reverses the
digit buffer, trims leading zeros, applies upper-case conversion, and inserts
four-digit separators. C++ keeps signed negation, prefixes, the single-word
path, widths above 4096, and the other radices.

The differential corpus is 32,616 checks, including hexadecimal formatting at
every tested width, with zero mismatches on and off. Five pinned runs on this
Zen 4 host:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 256 | 534.59 (530.55-554.36) | 140.00 (126.05-152.56) | 3.96x (3.48-4.24) |
| 512 | 1,560.59 (1,500.44-1,781.12) | 162.75 (145.55-213.84) | 9.47x (8.33-11.86) |
| 1024 | 4,843.46 (4,784.92-5,499.99) | 181.04 (173.71-205.73) | 26.82x (23.26-30.41) |
| 4096 | 62,248.17 (61,813.12-63,630.65) | 439.75 (426.74-445.87) | 141.52x (139.61-149.11) |

The differential process takes 13,698.54 ms with 4.50 MiB peak RSS over five
runs, dominated by the C++ reference. The 65536-entry table dominates binary
size: the test binary grows by 274,336 bytes fully stripped (1,513,840 versus
1,239,504, 22.1%) and by 275,032 bytes with debug symbols stripped only
(1,858,304 versus 1,583,272, 17.4%); `.text` grows by 275,144 bytes. The
stripped Rust archive is 276,254 bytes. Option-off preprocessed `APInt.cpp`
remains identical to the phase-39 baseline.

## Forty-first port: APInt formatting to 16384 bits

`APInt::toString` radix 10 and radix 36 now route through Rust up to 16384
bits. The crate raises its limb buffer to 256 words and its reversed-digit
buffer to 8192 bytes; widths above 16384 keep the C++ divide-and-remainder
path. Binary and hexadecimal formatting remain capped at 4096 bits, where
their lookup tables live. `fromString` also accepts the wider limb buffer and
the constructor test now exercises 8192-bit values.

The differential corpus is 36,616 checks over widths 65-16384, with zero
mismatches on and off. Five pinned runs on this Zen 4 host:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 8192 | 2,136,366.08 (2,131,875.46-2,143,290.69) | 159,326.88 (158,903.45-160,175.60) | 13.40x (13.34-13.46) |
| 16384 | 8,407,101.50 (8,400,616.05-8,420,841.91) | 630,198.02 (628,780.24-632,087.23) | 13.33x (13.30-13.39) |

The differential process takes 68,639.94 ms with 4.75 MiB peak RSS over five
runs, dominated by the C++ reference. Binary size is unchanged from phase 40:
the test binary is 274,336 bytes larger than the option-off build fully
stripped (1,513,840 versus 1,239,504, 22.1%) and 275,032 bytes larger with
debug symbols stripped only (1,858,672 versus 1,583,640, 17.4%); `.text` grows
by 275,208 bytes. The stripped Rust archive is 276,102 bytes. Option-off
preprocessed `APInt.cpp` remains identical to the phase-40 baseline.

## Forty-second port: wide binary and hexadecimal formatting

Binary and hexadecimal formatting now use the Rust lookup tables up to 16384
bits, matching the base-10 and base-36 limit. The binary and hex digit buffers
are 16384 bytes and are allocated as `MaybeUninit` storage, so small values do
not pay for zeroing the whole buffer. Widths above 16384 keep the C++ shift
path. The 256 KiB hex table remains the only large static.

The differential corpus is 36,616 checks over widths 65-16384, with zero
mismatches on and off. Five pinned runs on this Zen 4 host:

| Radix | Width | C++ ns | Rust ns | Speedup |
|-------|-------|--------|---------|---------|
| 2 | 8192 | 968,159.92 (958,929.64-993,509.78) | 1,357.41 (1,348.99-1,422.84) | 713.24x (673.96-723.13) |
| 16 | 8192 | 248,793.33 (246,594.30-259,276.39) | 783.70 (782.25-812.05) | 318.05x (307.15-319.94) |
| 2 | 16384 | 3,795,186.51 (3,744,423.77-3,818,703.80) | 2,737.54 (2,647.61-3,128.01) | 1382.37x (1214.73-1433.44) |
| 16 | 16384 | 960,896.43 (953,431.91-978,260.38) | 1,569.67 (1,534.67-1,636.88) | 607.41x (597.64-631.14) |

The differential process takes 78,560.33 ms with 4.62 MiB peak RSS over five
runs, dominated by the C++ reference. Binary size is unchanged from phase 41:
the test binary is 274,336 bytes larger than the option-off build fully
stripped (1,513,840 versus 1,239,504, 22.1%) and 275,032 bytes larger with
debug symbols stripped only (1,858,896 versus 1,583,864, 17.4%); `.text` grows
by 275,376 bytes. The stripped Rust archive is 276,318 bytes. Option-off
preprocessed `APInt.cpp` remains identical to the phase-41 baseline.

## Forty-third port: APInt formatting to 32768 bits

`APInt::toString` radix 10 and radix 36 now route through Rust up to 32768
bits. The crate holds 512 limbs and a 16384-byte digit buffer; widths above
32768 keep the C++ divide-and-remainder path. Binary and hexadecimal remain
capped at 16384 bits. The wide differential case uses two values at 32768 bits
and the wide benchmark uses 100 iterations, because the C++ reference is
quadratic.

The differential corpus is 36,636 checks with zero mismatches on and off. Five
pinned runs on this Zen 4 host:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 32768 | 33,182,460.02 (33,165,560.66-33,390,148.23) | 2,511,136.50 (2,508,784.79-2,511,559.68) | 13.23x (13.21-13.29) |

A single process sample takes 150,412.86 ms with 4.75 MiB peak RSS. Binary size
is unchanged from phase 42: the test binary is 274,336 bytes larger than the
option-off build fully stripped (1,513,840 versus 1,239,504, 22.1%) and
275,032 bytes larger with debug symbols stripped only (1,859,064 versus
1,584,032, 17.4%); `.text` grows by 275,416 bytes. The stripped Rust archive
is 276,342 bytes. Option-off preprocessed `APInt.cpp` remains identical to the
phase-42 baseline.

## Forty-fourth port: APInt formatting to 65536 bits

`APInt::toString` radix 10 and radix 36 now route through Rust up to 65536
bits. The crate holds 1024 limbs and a 32768-byte digit buffer; widths above
65536 keep the C++ divide-and-remainder path. At this phase binary and
hexadecimal were still capped at 16384 bits; the next phase lifts that cap. The 65536-bit differential case uses one value and the
focused benchmark uses ten iterations, because the C++ reference is quadratic.

The differential corpus is 36,647 checks with zero mismatches on and off. A
focused benchmark, five pinned runs on this Zen 4 host:

| Width | C++ ns | Rust ns | Speedup |
|-------|--------|---------|---------|
| 65536 | 130,392,791.20 (129,716,620.30-131,088,636.30) | 10,010,701.80 (9,982,625.90-10,273,144.80) | 13.03x (12.76-13.08) |

Binary size is unchanged from phase 43: the test binary is 274,336 bytes
larger than the option-off build fully stripped (1,513,840 versus 1,239,504,
22.1%) and 275,032 bytes larger with debug symbols stripped only (1,858,816
versus 1,583,784, 17.4%); `.text` grows by 274,568 bytes. The stripped Rust
archive is 275,814 bytes. Option-off preprocessed `APInt.cpp` remains identical
to the phase-43 baseline.

Size-gate exception: the APInt and DIVISION ports are the two intentional
exceptions to the no-linked-growth gate. APInt's 256 KiB hexadecimal table
accounts for the 274,336-byte binary growth and buys the 4.0-616x hexadecimal
formatting result; DIVISION's 4,032-byte growth buys 5.8-6.2x signed magic.
Both remain opt-in and are not claimed as gate-clearing defaults.

## Forty-fifth port: APInt binary and hexadecimal formatting to 65536 bits

`APInt::toString` radix 2 and radix 16 now route through Rust up to 65536 bits,
matching the radix 10/36 limit. The binary formatter uses a 65536-byte scratch
buffer and the hexadecimal formatter writes into its existing 32768-byte
buffer; both check capacity before each fixed-size table copy. The binary table
turns each input byte into eight output digits, and the hexadecimal table turns
each 16-bit group into four digits, so neither path shifts the APInt once per
digit.

The differential corpus is 36,647 checks with zero mismatches on and off. A
focused benchmark, median of five pinned runs on this Zen 4 host; the wide
iterations are 5 for 32768 bits and 1 for 65536 bits because the C++ shifts are
quadratic:

| Radix | Width | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|-------|-------|------------------------|-------------------------|---------|
| 2 | 32768 | 14,553,477.80 (14,484,497.80-17,841,165.80) | 6,404.00 (6,288.00-9,330.00) | 2,302.05x (1,604.40-2,693.41) |
| 16 | 32768 | 3,651,568.00 (3,636,006.00-3,943,007.80) | 5,752.00 (5,544.00-7,924.00) | 644.75x (497.60-655.85) |
| 2 | 65536 | 58,841,980.00 (57,719,139.00-61,199,560.00) | 76,500.00 (49,450.00-78,300.00) | 772.23x (744.67-1,213.59) |
| 16 | 65536 | 14,593,090.00 (14,331,609.00-15,210,120.00) | 74,180.00 (50,290.00-87,750.00) | 200.45x (173.33-284.98) |

The runtime resource rows use the differential's isolated wide mode, one child
process per backend, under
`taskset -c 0 ... --no-checks --bench=wide --bench-backend=cpp|rust --wide-rounds=50`,
measured with `bench_metrics.py --repeat 5 --warmup 1`. The C++ row links the
option-off `LLVMSupport`; the Rust row links the option-on library. At phase 45
the workload ran radices 2 and 16, 50 rounds each, with the same deterministic
65536-bit input in both backends; phase 46 adds radix 8 to the mode:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 4,970.69 (4,887.03-4,996.66) | 4,965.78 (4,883.19-4,991.86) | 3.00 (2.00-4.00) | 100.0% | 4.12 (4.00-4.12) | 1,587,304 |
| Rust | 6.35 (6.30-6.79) | 3.08 (2.06-4.35) | 3.01 (1.74-4.12) | 95.7% | 4.50 (4.50-4.75) | 1,862,616 |

Compile measurements use the CMake Release compile command for `APInt.cpp`
(`c++ -O3 -DNDEBUG -std=c++17 -fno-exceptions -funwind-tables -fno-rtti`,
among the standard LLVM flags) and `cargo build --release --locked`
(`opt-level = 3`, `codegen-units = 1`, fat LTO, `panic = "abort"`, edition
2024), five pinned repetitions with `bench_metrics.py`. Clean means removing
the object or running `cargo clean` before every run; incremental means an
existing object/cache with the source touched. C++ has no incremental cache, so
its incremental row is another full compile through the existing object path.
Artifact bytes are the C++ object and the unstripped Rust archive; the staged
stripped Rust archive is 275,814 bytes in the size paragraph below.

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,673.19 (2,570.82-2,712.47) | 2,522.12 (2,414.86-2,569.72) | 150.65 (142.16-155.24) | 100.0% | 177.52 (177.43-177.57) | 158,424 |
| C++ incremental | 2,644.88 (2,601.36-2,693.86) | 2,486.25 (2,438.71-2,548.82) | 155.38 (144.16-171.34) | 100.0% | 177.43 (177.38-177.75) | 158,424 |
| Rust clean | 1,305.08 (1,261.25-1,332.13) | 1,189.81 (1,151.93-1,226.04) | 107.20 (102.97-125.16) | 99.8% | 141.43 (141.40-141.54) | 5,322,812 |
| Rust incremental | 1,279.09 (1,252.62-1,323.15) | 1,181.89 (1,170.18-1,235.40) | 86.83 (81.50-96.07) | 99.9% | 141.43 (141.39-141.55) | 5,322,812 |

The fully stripped test binary is 1,513,872 bytes; `.text` is 1,483,321 bytes,
the stripped Rust archive remains 275,814 bytes, and debug-symbol-stripped size
is 1,860,416 bytes. This stays inside the documented APInt size-gate
exception. Option-off preprocessed `APInt.cpp`
remains identical to the phase-44 baseline. A 65536-bit crate test checks the
binary scratch boundary.

## Forty-sixth port: APInt octal formatting to 65536 bits

`APInt::toString` radix 8 now routes through Rust up to 65536 bits. The formatter
extracts three bits at a time directly from the little-endian limbs, including
the cross-word case, instead of shifting the whole APInt once per octal digit.
It writes into a 32768-byte scratch buffer with a capacity check before each
digit and preserves the caller's separator grouping. A 65536-bit crate test
checks the scratch boundary.

The differential corpus is now 43,453 checks with zero mismatches on and off.
Five pinned runs on this Zen 4 host measure the wide octal rows; the 65536-bit
row uses one iteration because the C++ shift path is quadratic:

| Radix | Width | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|-------|-------|------------------------|-------------------------|---------|
| 8 | 32768 | 4,941,997.80 (4,848,255.80-5,182,652.00) | 10,722.00 (10,662.00-10,812.00) | 461.27x (452.18-479.34) |
| 8 | 65536 | 19,313,380.00 (19,208,220.00-22,713,990.00) | 71,540.00 (67,360.00-72,780.00) | 283.37x (268.16-312.09) |

Runtime resources use the isolated wide mode with `--wide-radix=8
--wide-rounds=50`, `bench_metrics.py --repeat 5 --warmup 1`, and
`taskset -c 0`; the C++ row links option-off `LLVMSupport`, the Rust row links
option-on `LLVMSupport`:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 1,309.06 (1,299.21-1,367.10) | 1,305.80 (1,294.90-1,364.79) | 2.00 (2.00-4.00) | 100.0% | 4.00 (4.00-4.25) | 1,587,312 |
| Rust | 5.65 (5.56-6.50) | 3.60 (1.89-3.71) | 2.70 (1.83-3.77) | 97.2% | 4.25 (4.12-4.25) | 1,866,728 |

These phase-46 rows predate the 131072- and 262144-bit widths added in phase
47.

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,569.25 (2,553.96-2,601.04) | 2,422.41 (2,411.66-2,449.28) | 146.30 (138.10-157.07) | 100.0% | 177.29 (177.26-177.67) | 158,600 |
| C++ incremental | 2,619.26 (2,585.13-2,647.72) | 2,458.39 (2,424.02-2,502.14) | 144.98 (131.62-160.45) | 100.0% | 177.30 (177.22-177.62) | 158,600 |
| Rust clean | 1,326.65 (1,317.51-1,338.12) | 1,208.58 (1,204.84-1,224.38) | 110.08 (102.76-124.83) | 99.8% | 141.20 (141.06-141.22) | 5,323,796 |
| Rust incremental | 1,280.52 (1,271.55-1,283.78) | 1,186.93 (1,177.36-1,189.84) | 93.43 (88.14-94.90) | 99.8% | 141.18 (141.07-141.23) | 5,323,796 |

The fully stripped test binary is 1,517,968 bytes; `.text` is 1,484,761 bytes,
the stripped Rust archive is 276,806 bytes, and debug-symbol-stripped size is
1,864,520 bytes. This remains inside the documented APInt size-gate exception.
Option-off preprocessed `APInt.cpp` is unchanged.

## Forty-seventh port: APInt formatting to 262144 bits

`APInt::toString` now routes radix 2, 8, 10, 16, and 36 through Rust up to
262144 bits. The crate raises its limb array to 4096 words and its reversed
digit scratch buffers to 262144 bytes, including the binary formatter. Widths
above 262144 keep the C++ fallback. The 262144-byte scratch and 32 KiB limb
array are bounded stack allocations, and the crate tests exercise the maximum
binary, octal, and decimal widths. C++ routing for the wider limit is guarded
by the same `LLVM_RUST_APINT` option, so the option-off build is unchanged.

The differential corpus is now 43,477 checks with zero mismatches on and off.
Five pinned runs on this Zen 4 host; each width above 65536 uses one iteration
because the C++ shift path is quadratic:

| Radix | Width | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|-------|-------|------------------------|-------------------------|---------|
| 2 | 131072 | 230,087,248.00 (229,619,477.00-233,203,008.00) | 36,380.00 (35,450.00-38,540.00) | 6,311.70x (5,980.05-6,519.20) |
| 8 | 131072 | 76,173,609.00 (76,067,309.00-77,859,149.00) | 51,710.00 (46,650.00-54,080.00) | 1,474.66x (1,406.57-1,632.12) |
| 16 | 131072 | 57,271,859.00 (56,659,240.00-58,716,049.00) | 52,570.00 (50,800.00-54,970.00) | 1,082.75x (1,052.06-1,155.83) |
| 2 | 262144 | 921,955,671.00 (914,181,001.00-939,884,300.00) | 64,710.00 (60,940.00-70,870.00) | 14,380.11x (12,922.09-15,001.33) |
| 8 | 262144 | 307,047,367.00 (304,915,887.00-312,853,986.00) | 98,280.00 (91,920.00-140,060.00) | 3,124.21x (2,205.80-3,403.55) |
| 16 | 262144 | 230,857,318.00 (227,720,408.00-237,184,048.00) | 88,110.00 (82,200.00-95,790.00) | 2,691.91x (2,385.24-2,808.48) |

Runtime resources use the isolated wide mode with one round per radix,
`bench_metrics.py --repeat 5 --warmup 1`, and `taskset -c 0`; the C++ row links
option-off `LLVMSupport`, the Rust row links option-on `LLVMSupport`:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 1,959.73 (1,951.15-1,985.09) | 1,956.28 (1,944.71-1,982.70) | 3.00 (2.00-6.00) | 100.0% | 4.32 (4.20-4.32) | 1,587,312 |
| Rust | 4.20 (4.06-4.42) | 1.32 (0.99-2.57) | 2.63 (1.71-3.12) | 97.3% | 5.18 (5.05-5.31) | 1,866,728 |

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,521.81 (2,490.63-2,676.05) | 2,382.80 (2,334.94-2,513.84) | 152.16 (138.56-161.61) | 100.0% | 177.49 (177.17-177.80) | 158,600 |
| C++ incremental | 2,645.18 (2,636.36-2,684.09) | 2,500.18 (2,487.38-2,521.34) | 144.25 (139.37-162.26) | 100.0% | 177.37 (177.29-177.53) | 158,600 |
| Rust clean | 1,336.54 (1,306.74-1,350.59) | 1,227.63 (1,182.03-1,242.99) | 112.44 (102.21-120.27) | 99.8% | 141.17 (141.06-141.20) | 5,323,796 |
| Rust incremental | 1,288.97 (1,278.05-1,331.69) | 1,198.97 (1,190.75-1,243.85) | 87.54 (83.03-91.01) | 99.9% | 141.18 (141.16-141.21) | 5,323,796 |

The fully stripped test binary is 1,517,968 bytes; `.text` is 1,484,793 bytes,
the stripped Rust archive is 276,806 bytes, and debug-symbol-stripped size is
1,864,520 bytes. This remains inside the documented APInt size-gate exception.
Option-off preprocessed `APInt.cpp` is unchanged.

## Forty-eighth port: 19-digit APInt decimal chunks

The Rust decimal formatter now extracts 19 decimal digits per limb division
instead of 9. `10^19` fits in `u64`, and the `u128` quotient still fits in
`u64`, so the loop halves the number of full-limb passes without changing the
output or separator handling. Radix 36 keeps its existing 12-digit base, and
the 262144-byte scratch buffer remains sufficient. The differential corpus
stays at 43,477 checks with zero mismatches on and off.

Five pinned runs on this Zen 4 host; the 262144-bit row uses ten iterations in
the differential benchmark:

| Width | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|-------|------------------------|-------------------------|---------|
| 65536 | 130,852,855.70 (130,306,820.60-131,350,253.60) | 4,784,920.00 (4,779,640.90-4,800,824.00) | 27.32x (27.24-27.38) |
| 131072 | 517,974,063.60 (517,442,885.60-518,729,477.60) | 19,134,598.80 (19,064,619.80-19,160,725.80) | 27.04x (27.03-27.17) |
| 262144 | 2,058,233,519.60 (2,057,091,614.60-2,059,387,169.50) | 76,420,454.20 (76,185,332.20-76,529,488.20) | 26.95x (26.88-27.03) |

Runtime resources use the isolated decimal mode, one round per width,
`bench_metrics.py --repeat 5 --warmup 1`, and `taskset -c 0`; the C++ row links
option-off `LLVMSupport`, the Rust row links option-on `LLVMSupport`:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 2,715.34 (2,705.11-2,725.05) | 2,712.86 (2,700.60-2,722.64) | 2.00 (2.00-4.00) | 100.0% | 4.25 (4.25-4.50) | 1,592,168 |
| Rust | 104.23 (104.02-105.04) | 101.15 (98.89-102.09) | 3.00 (2.00-4.99) | 99.9% | 4.55 (4.49-4.68) | 1,867,736 |

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,637.39 (2,625.02-2,661.15) | 2,496.08 (2,488.71-2,503.25) | 143.42 (135.70-157.15) | 100.0% | 177.41 (177.05-177.67) | 158,600 |
| C++ incremental | 2,590.00 (2,578.31-2,631.58) | 2,443.56 (2,426.12-2,473.92) | 151.32 (145.78-165.01) | 100.0% | 177.43 (177.37-177.59) | 158,600 |
| Rust clean | 1,353.06 (1,318.76-1,368.15) | 1,234.85 (1,209.66-1,260.07) | 106.87 (105.64-118.44) | 99.8% | 141.18 (141.07-141.20) | 5,324,420 |
| Rust incremental | 1,292.47 (1,274.67-1,326.68) | 1,204.59 (1,185.37-1,232.98) | 88.31 (84.96-90.63) | 99.9% | 141.18 (141.07-141.20) | 5,324,420 |

The fully stripped test binary is 1,517,968 bytes; `.text` is 1,487,701 bytes,
the stripped Rust archive is 277,430 bytes, and debug-symbol-stripped size is
1,865,536 bytes. This remains inside the documented APInt size-gate exception.
Option-off preprocessed `APInt.cpp` is unchanged.

## Forty-ninth port: 19-digit APInt decimal parsing

`llvm_stringref_consume_integer_radix` now consumes 19 decimal digits per
chunk instead of 9. The accumulator and the chunk multiplier both stay below
`2^64`, and the per-limb `u128` product still fits, so the number of full-limb
passes is roughly halved. The parser remains usable at any width supplied by
the caller; radix 36 keeps its 12-digit chunk, and radices 2, 8, and 16 keep
their existing 63-, 21-, and 15-digit chunks.

The differential corpus is 43,482 checks with zero mismatches on and off. It
adds a 262144-bit parse for radix 2, 8, and 16 and a 65536-bit parse for radix
10 and 36; the decimal reference is per-digit quadratic and is impractical at
262144 bits. Five pinned runs on this Zen 4 host:

| Radix | Width | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|-------|-------|------------------------|-------------------------|---------|
| 2 | 262144 | 1,310,557,287.00 (1,288,018,417.00-1,375,676,175.00) | 13,120,570.00 (13,077,100.00-15,061,580.00) | 99.69x (91.34-100.39) |
| 8 | 262144 | 432,356,819.00 (426,618,289.00-443,870,299.00) | 12,831,130.00 (12,759,300.00-12,956,900.00) | 33.61x (33.35-34.79) |
| 16 | 262144 | 324,663,692.00 (321,905,182.00-343,298,951.00) | 13,700,780.00 (13,562,549.00-13,921,069.00) | 23.73x (23.25-25.18) |
| 10 | 65536 | 14,005,137,100.00 (13,891,402,663.00-14,083,357,128.00) | 806,870.00 (802,020.00-1,304,720.00) | 17,365.97x (10,715.58-17,559.86) |
| 36 | 65536 | 8,290,691,352.00 (8,263,701,593.00-8,429,597,229.00) | 849,880.00 (849,240.00-856,030.00) | 9,757.05x (9,685.05-9,918.57) |

Runtime resources use isolated parse mode, one round per radix,
`bench_metrics.py --repeat 5 --warmup 1`, and `taskset -c 0`; the C++ row uses
the per-digit reference, the Rust row uses the public `APInt` parse path, and
both link the same option-on binary:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 24,291.36 (24,262.58-24,425.87) | 24,284.00 (24,254.53-24,415.08) | 5.00 (2.00-9.00) | 100.0% | 4.38 (4.12-4.38) | 1,873,576 |
| Rust | 45.73 (45.68-46.26) | 44.17 (42.58-44.58) | 1.96 (1.01-2.97) | 99.7% | 4.16 (4.16-4.41) | 1,873,576 |

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,506.19 (2,481.51-2,514.27) | 2,363.60 (2,313.92-2,366.75) | 147.14 (139.50-167.14) | 100.0% | 177.05 (176.82-177.14) | 158,600 |
| C++ incremental | 2,510.67 (2,506.14-2,522.55) | 2,363.23 (2,352.50-2,376.28) | 143.55 (136.95-162.57) | 100.0% | 176.98 (176.79-177.06) | 158,600 |
| Rust clean | 1,280.88 (1,271.24-1,317.96) | 1,179.08 (1,166.85-1,211.07) | 102.21 (97.29-110.26) | 99.8% | 140.68 (140.67-140.70) | 5,324,420 |
| Rust incremental | 1,245.91 (1,237.51-1,263.63) | 1,162.81 (1,150.35-1,176.12) | 86.25 (68.91-87.46) | 99.9% | 140.68 (140.55-140.68) | 5,324,420 |

The fully stripped test binary is 1,522,064 bytes; `.text` is 1,493,152 bytes,
the stripped Rust archive is 277,430 bytes, and debug-symbol-stripped size is
1,871,368 bytes. This remains inside the documented APInt size-gate exception.
Option-off preprocessed `APInt.cpp` is unchanged.

## Fiftieth port: streaming APInt power-of-two formatting to 1,048,576 bits

The radix 2, 8, and 16 formatters now emit digits most-significant first
directly into the caller's buffer. They no longer allocate the 262144-byte
reversed-digit scratch, and the 256 KiB hexadecimal table plus the binary byte
table are gone. `MAX_WORDS` is 16384, so power-of-two formatting reaches
1048576 bits; decimal and radix 36 remain capped at 262144 bits because they
still need the division scratch. The C++ route is unchanged for option-off
builds. Binary formatting is slower at 262144 bits than the table path, but it
remains 3,978x faster than C++, and the table removal cuts the linked binary by
262144 bytes while enabling the 1M-bit case.

Five pinned runs on this Zen 4 host at 1048576 bits, isolated wide mode:

| Radix | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|-------|------------------------|-------------------------|---------|
| 2 | 14,729,308,093.00 (14,721,852,263.00-14,829,767,841.00) | 1,888,430.00 (1,860,850.00-1,968,130.00) | 7,795.82x (7,483.11-7,969.35) |
| 8 | 4,902,488,911.00 (4,885,088,382.00-4,970,859,400.00) | 1,054,720.00 (1,014,640.00-1,057,560.00) | 4,701.14x (4,635.66-4,824.38) |
| 16 | 3,689,648,430.00 (3,665,859,901.00-3,739,977,509.00) | 275,480.00 (268,490.00-283,700.00) | 13,414.42x (12,962.77-13,653.62) |

Runtime resources use isolated binary wide mode with one round,
`bench_metrics.py --repeat 5 --warmup 1`, and `taskset -c 0`:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 16,022.02 (15,950.16-16,129.43) | 16,008.30 (15,938.81-16,111.77) | 9.00 (4.00-12.00) | 100.0% | 5.57 (5.57-5.70) | 1,611,432 |
| Rust | 5.74 (5.72-5.95) | 2.86 (0.94-4.88) | 2.82 (0.98-4.72) | 98.5% | 6.52 (6.45-6.70) | 1,611,432 |

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,482.87 (2,473.88-2,529.03) | 2,339.84 (2,328.07-2,387.41) | 141.64 (138.34-152.28) | 100.0% | 177.02 (176.73-177.21) | 158,328 |
| C++ incremental | 2,492.68 (2,460.29-2,516.64) | 2,338.19 (2,322.79-2,373.57) | 144.06 (137.09-157.15) | 100.0% | 177.00 (176.90-177.13) | 158,328 |
| Rust clean | 239.28 (238.37-243.75) | 170.18 (163.83-172.27) | 69.53 (66.18-73.37) | 99.2% | 115.48 (115.37-115.55) | 5,058,084 |
| Rust incremental | 215.56 (212.72-227.32) | 159.18 (153.52-172.93) | 53.84 (48.96-59.74) | 99.7% | 115.48 (115.41-115.62) | 5,058,084 |

The fully stripped test binary is 1,259,920 bytes; `.text` is 1,226,840 bytes,
the stripped Rust archive is 11,118 bytes, and debug-symbol-stripped size is
1,609,224 bytes. The corresponding option-off binary is 1,247,696 bytes fully
stripped and 1,595,544 bytes debug-stripped, so linked growth is 12,224 bytes
(1.0%) fully stripped and 13,680 bytes debug-stripped. This is a 262144-byte
reduction from phase 49 and stays inside the APInt size-gate exception.

The differential corpus is 43,482 checks with zero mismatches on and off. The
1M-bit binary unit test checks the exact digit count and both endpoint bits;
the 262144-bit differential corpus and 1M isolated benchmark cover the public
formatting path.

## Fifty-first port: output-buffer decimal and radix-36 formatting to 1,048,576 bits

The decimal and radix-36 formatters no longer allocate a 262144-byte
reversed-digit scratch. They write chunks into the caller's output buffer,
reverse in place, trim leading zero chunks, and expand separators backwards
from the end so the source and destination overlap safely. This removes the
last large stack scratch from the APInt formatter and lifts the decimal and
radix-36 route to 1048576 bits; all five radices now share the same C++ route
limit.

The algorithm is still the per-chunk long division, so the speedup at 1M bits
is lower than the power-of-two streaming path. Five pinned runs at 1048576
bits:

| Format | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|--------|------------------------|-------------------------|---------|
| decimal | 32,908,287,224.00 (32,794,337,306.00-32,929,600,094.00) | 1,221,302,090.00 (1,220,891,940.00-1,226,539,920.00) | 26.90x (26.83-26.97) |

Runtime resources use isolated decimal mode, one round,
`bench_metrics.py --repeat 5 --warmup 1`, and `taskset -c 0`:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 37,784.21 (37,741.75-37,853.08) | 35,950.05 (35,847.52-35,965.10) | 1,788.81 (1,759.04-1,845.61) | 99.9% | 4.72 (4.72-4.84) | 1,611,432 |
| Rust | 1,326.97 (1,324.08-1,328.92) | 1,322.42 (1,318.79-1,324.62) | 4.00 (3.00-5.00) | 100.0% | 6.21 (6.21-6.33) | 1,611,432 |

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,537.61 (2,529.52-2,582.50) | 2,394.59 (2,381.61-2,439.62) | 142.60 (129.20-166.29) | 100.0% | 177.03 (176.96-177.12) | 158,312 |
| C++ incremental | 2,562.05 (2,553.75-2,588.84) | 2,417.61 (2,402.62-2,443.52) | 144.31 (136.98-150.42) | 100.0% | 176.99 (176.96-177.11) | 158,312 |
| Rust clean | 254.83 (252.75-266.01) | 173.44 (164.75-178.81) | 81.78 (73.33-88.16) | 99.1% | 114.43 (114.30-114.50) | 5,055,276 |
| Rust incremental | 221.86 (217.77-226.27) | 165.56 (160.23-170.88) | 55.55 (52.66-56.79) | 99.7% | 114.37 (114.31-114.43) | 5,055,276 |

The fully stripped test binary is 1,259,920 bytes; `.text` is 1,227,060 bytes,
the stripped Rust archive is 10,558 bytes, and debug-symbol-stripped size is
1,609,224 bytes. The option-off binary remains 1,247,696 bytes fully stripped
and 1,595,544 bytes debug-stripped, so linked growth stays at 12,224 bytes
(1.0%). The differential corpus is 43,482 checks with zero mismatches on and
off; the crate has five tests, including a 1M-bit decimal width test.

## Fifty-second port: shrink the APInt long-division span

The decimal and radix-36 chunk loops now drop high zero limbs after every
chunk. The quotient shrinks as digits are consumed, so later passes iterate
over the live word span instead of the original width. This nearly halves the
limb visits and lifts the 1M-bit decimal speedup from 26.90x to 52.40x without
changing the chunk size, the output buffer usage, or the C++ route.

Five pinned runs at 1048576 bits:

| Format | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|--------|------------------------|-------------------------|---------|
| decimal | 32,837,347,487.00 (32,809,524,498.00-32,846,781,587.00) | 626,833,984.00 (626,036,275.00-628,078,385.00) | 52.40x (52.28-52.46) |

Runtime resources use isolated decimal mode, one round,
`bench_metrics.py --repeat 5 --warmup 1`, and `taskset -c 0`:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 37,669.43 (37,475.77-37,729.14) | 35,833.57 (35,800.17-35,850.88) | 1,814.97 (1,634.61-1,845.04) | 99.9% | 4.84 (4.72-4.84) | 1,611,432 |
| Rust | 681.48 (681.37-682.05) | 679.16 (675.28-679.36) | 2.00 (2.00-5.99) | 100.0% | 6.21 (6.21-6.33) | 1,611,432 |

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,471.62 (2,468.03-2,509.26) | 2,323.57 (2,314.27-2,355.36) | 149.49 (141.14-157.18) | 100.0% | 177.11 (176.99-177.12) | 158,312 |
| C++ incremental | 2,481.50 (2,466.97-2,490.86) | 2,336.19 (2,324.77-2,349.22) | 140.84 (134.65-144.41) | 100.0% | 176.98 (176.96-177.00) | 158,312 |
| Rust clean | 248.86 (244.22-249.78) | 170.56 (158.66-178.30) | 77.04 (68.56-83.68) | 99.2% | 114.46 (114.44-114.52) | 5,056,012 |
| Rust incremental | 218.27 (214.84-228.77) | 161.68 (155.30-166.58) | 57.85 (54.45-61.21) | 99.6% | 114.44 (114.39-114.50) | 5,056,012 |

The fully stripped test binary is 1,259,920 bytes; `.text` is 1,227,844 bytes,
the stripped Rust archive is 11,286 bytes, and debug-symbol-stripped size is
1,609,224 bytes. The option-off binary remains 1,247,696 bytes fully stripped
and 1,595,544 bytes debug-stripped, so linked growth stays at 12,224 bytes
(1.0%). The differential corpus is 43,482 checks with zero mismatches on and
off; the crate has five tests.

## Fifty-third port: track live parser words

The APInt parser now records how many low words are live and stops each chunk
at `active_words + carry` instead of scanning the full caller width. The low
words are the only ones that can be nonzero while a value grows from zero, so
the result is unchanged and every chunk does roughly half the limb work for a
wide input. The parser keeps its existing 19-digit decimal, 12-digit radix-36,
and power-of-two chunk sizes.

Five pinned runs:

| Radix | Width | C++ ns (median, range) | Rust ns (median, range) | Speedup |
|-------|-------|------------------------|-------------------------|---------|
| 2 | 262144 | 1,306,727,049.00 (1,285,138,320.00-1,327,497,969.00) | 8,003,880.00 (7,962,860.00-8,134,330.00) | 163.30x (160.64-165.86) |
| 8 | 262144 | 434,611,839.00 (428,456,050.00-447,743,559.00) | 7,742,929.00 (7,713,500.00-7,780,780.00) | 55.86x (55.30-58.05) |
| 16 | 262144 | 325,062,203.00 (318,833,082.00-356,255,192.00) | 8,255,379.00 (8,218,830.00-8,305,120.00) | 39.38x (38.65-43.35) |
| 10 | 65536 | 13,943,548,224.00 (13,923,604,094.00-14,094,946,279.00) | 499,190.00 (494,380.00-766,330.00) | 27,943.53x (18,392.79-28,163.77) |
| 36 | 65536 | 8,283,190,456.00 (8,241,790,497.00-8,388,456,183.00) | 539,580.00 (529,180.00-572,070.00) | 15,351.18x (14,615.71-15,839.83) |

Runtime resources use isolated parse mode, one round,
`bench_metrics.py --repeat 5 --warmup 1`, and `taskset -c 0`:

| Backend | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Linked binary bytes |
|---------|---------|---------|--------|-----|--------------|---------------------|
| C++ | 24,357.51 (24,307.29-24,363.93) | 24,345.82 (24,300.81-24,358.09) | 4.00 (2.00-8.00) | 100.0% | 4.13 (4.13-4.38) | 1,611,432 |
| Rust | 30.03 (29.75-31.85) | 28.17 (26.91-30.62) | 1.98 (1.02-3.02) | 99.6% | 4.16 (4.16-4.16) | 1,611,432 |

Compile resources use the same flags and five pinned `bench_metrics.py` runs as
phase 45:

| Compile | Wall ms | User ms | Sys ms | CPU | Peak RSS MiB | Artifact bytes |
|---------|---------|---------|--------|-----|--------------|----------------|
| C++ clean | 2,535.62 (2,514.32-2,545.82) | 2,362.41 (2,348.52-2,406.98) | 151.14 (138.28-182.30) | 100.0% | 177.01 (176.98-177.21) | 158,312 |
| C++ incremental | 2,533.29 (2,516.53-2,543.14) | 2,385.61 (2,382.20-2,391.79) | 143.20 (131.22-155.77) | 100.0% | 177.00 (177.00-177.20) | 158,312 |
| Rust clean | 248.48 (246.22-252.90) | 171.05 (164.48-172.45) | 76.94 (74.30-81.38) | 99.2% | 114.50 (114.33-114.58) | 5,055,948 |
| Rust incremental | 221.44 (218.48-227.66) | 165.83 (155.85-178.64) | 54.72 (48.22-61.97) | 99.6% | 114.50 (114.44-114.58) | 5,055,948 |

The fully stripped test binary is 1,259,920 bytes; `.text` is 1,227,780 bytes,
the stripped Rust archive is 11,222 bytes, and debug-symbol-stripped size is
1,609,224 bytes. The option-off binary remains 1,247,696 bytes fully stripped
and 1,595,544 bytes debug-stripped, so linked growth stays at 12,224 bytes
(1.0%). The differential corpus is 43,482 checks with zero mismatches on and
off; the crate has five tests.

## Resource measurements for EBCDIC, D, DJB, Unicode, and StringRef

Compile rows are medians of five pinned runs (`taskset -c 0`), with the
median and min-max in each cell, using the CMake Release compile command
(`-O3`) and `cargo build --release --locked` with `-C opt-level=3` (StringRef
uses `-C opt-level=s` for size parity). Rust wall/user/sys totals sum the crate
build and the C++ wrapper object; the C++ row is the original one-TU object. C++ has no incremental cache, so its
"incremental" row is another full compile of the same source. Rust incremental
rows touch `src/lib.rs` and rebuild without cleaning; Unicode's includes the
copy, conditional prune, strip, and wrapper compile, but not the final link.
Object/archive bytes are before linking; the Rust cell lists archive plus
wrapper object. Linked bytes are the `*-stable` test binaries.

| Port | Backend | Mode | Wall ms | User ms | Sys ms | Peak RSS MiB | Object/archive bytes | Linked bytes |
|------|---------|------|---------|---------|--------|--------------|----------------------|--------------|
| EBCDIC | C++ | clean | 410.57 (397.85-441.86) | 341.47 (320.50-361.09) | 74.44 (56.50-80.55) | 92.26 (92.25-92.39) | 4,192 | 17,960 |
| EBCDIC | C++ | incremental | 399.36 (397.70-400.67) | 332.97 (306.85-338.01) | 67.44 (59.40-91.29) | 92.37 (92.35-92.48) | 4,192 | 17,960 |
| EBCDIC | Rust | clean | 573.21 (566.84-589.84) | 426.80 (415.33-436.19) | 150.18 (140.01-151.77) | 109.56 (109.51-109.57) | 5,048,012 + 3,072 | 18,048 |
| EBCDIC | Rust | incremental | 541.80 (535.82-549.44) | 415.27 (403.36-422.79) | 131.01 (118.82-134.28) | 109.56 (109.51-109.69) | 5,048,012 + 3,072 | 18,048 |
| D | C++ | clean | 353.79 (352.62-359.53) | 305.46 (296.28-317.75) | 51.05 (41.32-56.19) | 67.82 (67.79-67.94) | 15,232 | 229,408 |
| D | C++ | incremental | 353.09 (347.90-364.45) | 299.13 (287.91-309.81) | 54.45 (47.25-59.77) | 67.87 (67.68-67.96) | 15,232 | 229,408 |
| D | Rust | clean | 495.25 (489.98-512.09) | 372.32 (360.24-388.38) | 125.88 (110.84-132.71) | 120.13 (120.12-120.18) | 5,065,492 + 1,568 | 27,120 |
| D | Rust | incremental | 465.26 (459.77-489.82) | 360.85 (346.38-380.58) | 106.37 (99.28-116.51) | 120.14 (119.99-120.32) | 5,065,492 + 1,568 | 27,120 |
| DJB | C++ | clean | 434.37 (427.57-447.02) | 354.05 (343.97-357.88) | 84.23 (74.41-90.17) | 100.32 (100.31-100.44) | 2,376 | 30,376 |
| DJB | C++ | incremental | 431.49 (429.80-467.38) | 360.12 (348.36-393.30) | 73.91 (67.80-83.57) | 100.34 (100.32-100.44) | 2,376 | 30,376 |
| DJB | Rust | clean | 738.71 (728.50-780.66) | 581.29 (566.08-592.49) | 163.55 (140.12-185.72) | 117.51 (117.27-117.59) | 5,058,270 + 1,720 | 20,640 |
| DJB | Rust | incremental | 703.14 (696.26-739.07) | 572.07 (557.88-589.57) | 135.21 (111.88-159.60) | 117.63 (117.35-118.39) | 5,058,270 + 1,720 | 20,640 |
| Unicode | C++ | clean | 418.98 (410.59-444.87) | 346.90 (338.66-353.45) | 71.77 (65.30-89.97) | 95.93 (95.91-96.03) | 8,296 | 20,288 |
| Unicode | C++ | incremental | 414.38 (410.34-429.75) | 348.12 (339.89-353.49) | 68.20 (61.96-79.04) | 96.00 (95.98-96.00) | 8,296 | 20,288 |
| Unicode | Rust | clean | 141.77 (139.95-153.85) | 66.06 (62.53-68.27) | 79.98 (73.76-83.35) | 94.31 (94.13-94.31) | 6,304 + 1,592 | 16,408 |
| Unicode | Rust | incremental | 336.84 (334.73-339.64) | 171.83 (168.70-179.48) | 165.42 (160.88-170.97) | 94.32 (94.19-94.32) | 6,304 + 1,592 | 16,408 |
| StringRef | C++ | clean LLVMSupport | 52,223.0 (52,129-52,334) | 176,277.0 (176,122-176,392) | 22,476.0 (22,250-22,494) | 322.11 (321.99-322.27) | 30,656 | 1,575,264 |
| StringRef | Rust | clean LLVMSupport | 53,695.0 (53,121-54,429) | 180,379.0 (178,710-182,211) | 23,016.0 (23,003-23,359) | 322.23 (322.13-322.25) | 7,632 + 29,120 | 1,571,392 |
| StringRef | Rust | incremental (source edit) | 364.0 (361-376) | 199.0 (191-205) | 161.0 (159-171) | 119.66 (119.66-119.66) | 7,632 + 29,120 | 1,571,392 |

The Rust archive is about 5 MiB for EBCDIC, D, and DJB because `staticlib`
carries `compiler_builtins` bitcode; the linked D stable binary is nevertheless
8.4x smaller than the C++ one after linker GC. EBCDIC linked size is 0.5%
larger. Full Rust compile wall time is 1.3x to 1.7x slower than the C++ object,
while runtime throughput is faster. The earlier DJB row compared a cargo-only
build with a complete C++ object; adding DJB's wrapper makes the full Rust
compile 1.7x slower. Only the totals in this table are comparable.

Unicode is the exception: the `PRUNE_ARCHIVE` path removes the unused
`compiler_builtins` members, so its default archive is 6,304 bytes, its clean
compile is 2.96x faster than the C++ object, and its peak RSS is 1.7% lower.
Its incremental row, which includes copying, pruning, stripping, and compiling
the wrapper, is 0.81x wall and 1.8% lower RSS, so the staging work does not
turn the compile gate into a loss. The Unicode row clears the archive-size,
compile-time, peak-RSS, linked-binary, incremental, and runtime gates. The
overflow-checked configuration deliberately keeps the full archive; it is
tested for linking, not used as the default size result. EBCDIC, D, and DJB
still do not clear the resource gate: their archive is about 5 MiB, peak RSS is
+19%, +77%, and +17% against the 2% limit, and compile time is 1.3x to 1.7x
higher. The gate is not waived by a runtime win or by a smaller linked binary.
Those three ports stay behind their default-`OFF` options as opt-in
experiments; reducing their `compiler_builtins` payload and crate build
footprint is a prerequisite for changing that status.

StringRef uses `opt-level = "s"` and fat LTO. The clean gate is measured on a
full `LLVMSupport` build from empty build directories, five runs each with
`ninja -j4` on four CPUs. C++ is 52,223 ms (52,129-52,334); Rust is 53,695 ms
(53,121-54,429), 1.03x wall. User time is 176,277 vs 180,379 ms, sys time
22,476 vs 23,016 ms, and peak RSS is 322.11 vs 322.23 MiB (+0.04%). The 10%
wall and 2% RSS gates pass. A clean build of only the changed artifacts gives
the same result (1,071 vs 1,057 ms), but the full component build above is the
gate measurement. Touching `src/lib.rs` and rebuilding the Rust-only target
takes 364 ms (361-376), 199 ms user, 161 ms sys, and 119.66 MiB peak RSS; that
is the incremental source-edit path, not the clean gate. The linked binary is
3,872 bytes smaller than the C++ fallback, so the size gate is met. The option
stays opt-in.

Runtime process rows use `--no-checks --bench-backend=cpp|rust`, five pinned
runs, and include startup plus the benchmark loop. StringRef's rows use
`llvm-stringref-bench` built once with the option off and once with it on, so
the option-off C++ fallback is a real baseline rather than the C++ path inside
the Rust-enabled binary. The option-off binary benchmarks the public fallback
methods, not local reference copies, prints `c++ fallback`, and rejects
`--bench-backend=rust`; the option-on binary prints `rust` and the speedup.
Both branches share the search corpora and `TimeFind` loop; only the search
function changes. The short/early corpora are timed with the same loop.
Throughput is the separate in-process measurement.

| Port | Backend | Wall ms | User ms | Sys ms | Peak RSS MiB | Throughput |
|------|---------|---------|---------|--------|--------------|------------|
| EBCDIC | C++ | 812.26 | 810.04 | 2.00 | 3.88 | 1.00x |
| EBCDIC | Rust | 617.03 | 614.86 | 2.00 | 3.75 | 1.30x |
| D | C++ | 68.78 | 67.16 | 1.01 | 3.88 | 1.00x |
| D | Rust | 58.83 | 57.73 | 2.00 | 4.00 | 1.18x |
| StringRef (option OFF) | C++ fallback | 285.0 (279-291) | 283.0 (278-289) | 2.0 (0-2) | 10.75 (10.75-10.875) | 1.00x |
| StringRef (option ON) | C++ path | 333.0 (321-342) | 330.0 (319-341) | 2.0 (0-2) | 10.75 (10.625-10.875) | 1.00x |
| StringRef (option ON) | Rust path | 22.0 (21-22) | 20.0 (20-22) | 2.0 (0-2) | 10.75 (10.625-10.875) | 1.10x/1.15x/9.64x/26.68x/21.17x/21.51x |

## Risks and mitigations

| Risk | Mitigation |
| ---- | ---------- |
| Toolchain availability on buildbots | Option defaults to `OFF`; Rust jobs are a separate CI leg |
| Behaviour drift between backends | Differential and golden tests run in CI with the option `ON` |
| Panic across FFI | `panic = "abort"`, aborting panic handler, no unwinding |
| Supply-chain exposure | No crates.io dependencies; vendored deps reviewed as LLVM code |
| Debuggability of Rust code | Ship debug info in Release builds; verify in phase 1 |
| Performance regressions | Per-component benchmark gate with a 5% threshold |
| Maintainer burden | Only accept ports of components that are stable and well tested |
| Cross-compilation | Not supported yet; must be solved before phase 3 |
| Downstream static linking | Rust archives are imported targets in `LLVMConfig.cmake` and in `LLVM_SYSTEM_LIBS`; `llvm-config --system-libs` emits them |

## Rollback

Each component has its own `LLVM_ENABLE_RUST_<COMPONENT>` switch. Turning it off
restores the C++ implementation with no code changes and no ABI change, which
keeps every step of the migration reversible.

## Next steps

1. Keep the SHA-NI dispatch as the default for SHA-1 and SHA-256. The Phase 1
   candidate list (CRC, MD5, SHA-1, SHA-256, Base64, ConvertUTF, ConvertEBCDIC,
   xxHash) is complete, and Unicode case folding is now a table-driven
   gate-clearing port. Phase 2 now covers the Rust and D demanglers; evaluate the
   Itanium and Microsoft demanglers next.
2. Decide whether `-x86-fold-add-into-lea` should become default on targets
   where a three-operand LEA is cheap. That requires a CodeGen test suite and
   wider benchmarking; the peephole is opt-in until then.
3. If the generic-codegen gap matters for non-SHA components, implement LEA
   formation for arithmetic add chains in the DAG combiner rather than
   extending the peephole.
4. Extend `AddRustLibrary.cmake` with a `--target` mapping for cross builds.
   Runtime dispatch inside the crates already keeps the produced archives
   usable across x86-64 feature levels.
5. Keep `rust-toolchain.toml` on stable 1.100.0 and exercise
   `nightly-2026-11-23` as an explicit compatibility leg. Keep the CI legs in
   `.github/workflows/rust-support.yml` (lint, C++/Rust golden tests,
   differential checks, and the `codegen-lea` llc job).
6. Keep installing enabled Rust archives as companions and listing them in
   `llvm-config`. `LLVMDemangle` now owns `libllvm_rustdemangle.a` and
   `libllvm_dlangdemangle.a`; follow the same per-component install pattern for
   the remaining ports.
7. Standardize new crates on a safe Rust core plus a thin C ABI adapter. Keep
   the C++ wrapper free of algorithm logic so a future Rust caller can use the
   core directly without a second port.
8. Apply the artifact-specific build modes above. Use fat LTO for staticlibs,
   disable LTO for small standalone binaries, and evaluate thin LTO before fat
   LTO for the larger crates when compile time is the constraint.
9. Record final linked binary and installed payload alongside the Rust archive;
   use `strip --strip-debug` for release packaging when debug information is not
   required. Do not reject a staticlib only because it carries
   `compiler_builtins` and `core` members that the final linker removes.
10. Keep Track B on its own branch and in a separate `llvm-rust/` workspace.
    Start with the textual IR/bitcode vertical slice and the 3-6 month
    feasibility gate; do not change the default build or Track A switches.
