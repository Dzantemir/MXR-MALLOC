> **Audit and validation:** [docs/CHANGES-RU.md](docs/CHANGES-RU.md) describes
> the 2026-09-29 fixes against their historical baseline;
> [docs/VALIDATION.md](docs/VALIDATION.md) records the build evidence and what
> still needs to be tested on hardware. See [Testing](#-testing) for the
> current checkout's test-script and checksum limitations. The current
> `Kconfig.projbuild` is authoritative for defaults.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="logo-full.svg"/>
    <source media="(prefers-color-scheme: light)" srcset="logo-full-light.svg"/>
    <img src="logo-full-light.svg" width="480" alt="MxR-Malloc"/>
  </picture>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/platform-ESP8266-blue?logo=espressif" alt="Platform"/>
  <img src="https://img.shields.io/badge/SDK-ESP8266--RTOS--SDK-orange" alt="SDK"/>
  <img src="https://img.shields.io/badge/license-MIT-lightgrey" alt="License"/>
  <img src="https://img.shields.io/badge/IRAM--aware-important" alt="IRAM-aware"/>
</p>

<h1 align="center">⚡ MxR-Malloc</h1>

<p align="center">
  <b>Region-based capability-aware memory allocator for ESP8266</b><br/>
  Capability-aware heap integration with size-class regions, an IRAM EXEC zone,
  region-aware IRAM fallback, anti-sliver expansion, out-of-band descriptors,
  and configurable descriptor/state placement.
</p>

<details>
<summary>📑 <b>Table of contents</b></summary>

- [Why MxR-Malloc?](#-why-mxr-malloc)
- [Architecture](#️-architecture)
- [IRAM safety](#-iram-safety)
- [Allocation Strategy](#-allocation-strategy)
- [Optimization and debug features](#-optimization--debug-features-the-optimization-menu)
- [Cross-region fallback](#-cross-region-fallback)
- [Quick Start](#-quick-start)
- [Configuration](#️-configuration)
- [Integration Modes](#-integration-modes)
- [API](#-api)
- [Diagnostics](#-diagnostics)
- [Known Limitations](#️-known-limitations)
- [Project Structure](#-project-structure)
- [Testing](#-testing)
- [License](#-license)
- [Acknowledgments](#-acknowledgments)

</details>

## 🎯 Why MxR-Malloc?

MxR-Malloc partitions available DRAM and the non-EXEC portion of the IRAM
arena into configurable size classes. These regions reduce interference between
different allocation sizes; optional, guarded cross-region fallback can use
another class when the home region is full. EXEC allocations are restricted to
the EXEC zone. The component targets **ESP8266 RTOS SDK**; integration and
memory placement must be checked for the SDK and application being built.

| Feature | MxR-Malloc |
| --- | --- |
| DRAM / IRAM fallback regions | 1–32 size classes per arena |
| Placement | Capability-aware DRAM, IRAM fallback and isolated EXEC zone |
| Gap search | Best-fit search with optional early exit; a binary search can find the region's starting descriptor, then qualifying gaps are scanned |
| Pointer lookup | Sorted descriptors allow O(log n) lookup; inserting or removing a descriptor may move O(n) entries |
| Anti-fragmentation | Anti-sliver expansion and per-arena cross-region guards |
| Fast path | Optional per-DRAM-region quick-fit hint; optional size-class binning |
| Descriptor metadata | 8 bytes per out-of-band descriptor; static tables reserve their space up front |
| Ordinary allocation policy | `MXR_DEFAULT_DRAM_ONLY=y` by Kconfig default; byte-addressable DRAM |
| IRAM state | Configurable placement, 32-bit field guards and a source-level width audit |
| Placement hint | `MXR_CAP_PREFER_IRAM` requests IRAM first when eligible, with fallback |
| Diagnostics | Status, per-region queries, configurable dumps and failure counters |

There is **no in-band block header** in the normal configuration, but total
memory overhead is not zero: descriptor tables, static state, alignment and
anti-sliver expansion consume space. Debug canaries add 8 bytes per block.

## 🏗️ Architecture

The diagram is illustrative, not the default seven-region layout. Available
heap starts after the firmware's linked sections and varies with the build.
Zone offsets below are relative to the allocator's IRAM arena, not the fixed
`0x40100000` base address.

```
┌─────────────────────────────────────────────────────────────────────┐
│                        ESP8266 Memory Map                           │
├─────────────────────────────────────────────────────────────────────┤
│  0x3FFE8000 ┌───────────────────────────────────────┐               │
│             │     DRAM (usable heap varies)          │               │
│             │  ┌──────┬──────┬──────┬──────┬──────┐ │               │
│             │  │  R0  │  R1  │  R2  │  R3  │  R4  │ │ ← size classes│
│             │  │ ≥4B  │≥128B │≥256B │≥512B │≥1280B│ │   example     │
│             │  │ 12%  │ 14%  │ 10%  │ 25%  │ rest │ │               │
│             │  └──────┴──────┴──────┴──────┴──────┘ │               │
│             │            ↑ _bss_end                 │               │
│  0x40000000 └───────────────────────────────────────┘               │
│                                                                     │
│  0x40100000 ┌───────────────────────────────────────┐               │
│             │            IRAM  (~48 KB)             │               │
│             │  ┌──────────────┬───────────────────┐ │               │
│             │  │  EXEC zone   │     FB zone       │ │               │
│             │  │ [0, reserve) │ [reserve, end)    │ │               │
│             │  │  first-fit → │ best-fit, block   │ │               │
│             │  │  HARD-bound  │ top-aligned in gap│ │               │
│             │  └──────────────┴───────────────────┘ │               │
│             │            ↑ _iram_end                │               │
│  0x4010C000 └───────────────────────────────────────┘               │
│                                                                     │
│  Descriptors (out-of-band, 8 bytes each):                           │
│  ┌──────────────────────────────────────────────┐                   │
│  │ s_dram_desc[256]   │  s_iram_desc[128]       │                   │
│  │ sorted by offset   │  sorted by offset       │                   │
│  └──────────────────────────────────────────────┘                   │
│                                                                     │
│  Static state (not part of the arenas):                             │
│  ┌──────────────────────────────────────────────┐                   │
│  │ s_stats  (mxr_status_t)                      │                   │
│  │ s_region[N] / s_iram_fb_region[M]            │                   │
│  │ → DRAM (.bss) by default, or IRAM with       │                   │
│  │   all-32-bit fields (see IRAM safety)        │                   │
│  └──────────────────────────────────────────────┘                   │
└─────────────────────────────────────────────────────────────────────┘
```

**EXEC zone** — when IRAM fallback is enabled, `[0, reserve)` within the IRAM
arena (the configured reserve is aligned and capped by available IRAM).
EXEC blocks stay in that zone, including `realloc` growth. With fallback
enabled, reserve `0` disables EXEC allocations. When fallback is disabled:

- `MXR_IRAM_EXEC_WHOLE_IF_NO_FB=y` gives the available IRAM arena to EXEC,
  regardless of the configured reserve (including reserve `0`).
- With that option `n`, EXEC is limited to the aligned, capped reserve; the
  rest is excluded from the arena and its statistics. Reserve `0` disables
  the IRAM arena in this case.

**Fallback zone** — when enabled, `[reserve, iram_end)`. Non-EXEC allocations that carry
`MALLOC_CAP_32BIT`, `MALLOC_CAP_INTERNAL`, or no caps at all (and do NOT
carry `8BIT`/`DMA`/`SPIRAM`) live here, split into size-class regions.
Inside a region the search is **best-fit with early-exit**; among equal gaps
the higher address is preferred, and the block is placed at the **top** of
the chosen gap so that the low-address side stays free for EXEC-adjacent
usage. `MXR_CAP_PREFER_IRAM` lets a caller ask for IRAM first regardless of
the global order.

**Descriptor format (8 bytes)** — out-of-band metadata, no in-band headers
and no coalescing pass. Finding a pointer is O(log n); insertion/removal can
also shift table entries:

```
off_flags (uint32_t):   [30..0] offset in bytes from arena base
len_flags (uint32_t):   [31]    EXEC flag
                        [30..0] length in bytes
```

## 🧱 IRAM safety

### The rule

ESP8266 (LX106) IRAM (`0x40100000..`) requires **aligned 32-bit
loads/stores**. Byte or half-word accesses trigger a load/store error; an
unaligned word access can instead trigger an alignment exception. These are
different exception causes [1](https://arduino-esp8266.readthedocs.io/en/latest/exception_causes.html).
Do not use byte-oriented library functions on IRAM-resident data.

### Why violations do not crash immediately

The SDK hides this. `startup.c` installs exception vectors before user code
runs, with an explicit comment about non-4-byte accesses:

```c
/* exception vect must be initialized. And then user can load/store
   data which is not aligned by 4-byte */
__asm__ __volatile__("movi a0, 0x40100000\n wsr a0, vecbase");
```

`LoadStoreErrorHandler` (`components/freertos/port/esp8266/xtensa_vectors.S`)
then emulates exactly five opcodes — `l8ui`, `l16si`, `l16ui` (loads) and
`s8i`, `s16i` (stores, implemented as read-modify-write of the containing
word). Everything else goes to `_xt_ext_panic()`.

The checked SDK emulates some byte/half-word accesses via an exception, with
substantial overhead; unsupported cases can panic. Do not rely on emulation as
an access contract or as a cache-off safety guarantee. The allocator uses
critical sections, so unexpected exceptions in the hot path also affect
interrupt latency. Inspect the final machine code and test on your target.

> Historical note: an earlier revision placed `s_stats`, `s_region[]` and
> `s_iram_fb_region[]` into IRAM while they still had `bool` / `uint8_t` /
> `uint16_t` fields. A source-level audit found **132 sub-32-bit accesses to
> IRAM objects, 17 of them in the `malloc`/`free`/`realloc` hot path**
> (`mxr_region_for_size`, `mxr_region_size_ok`, `mxr_region_caps_ok`,
> `mxr_region_invalidate_cache`, `mxr_free_locked`, …). Nothing crashed —
> every one of those accesses was being emulated by the handler.

### What the code enforces now

State objects (`s_stats`, `s_region[]`, `s_iram_fb_region[]`) are declared with
`MXR_STATE_DATA_ATTR`, whose meaning is chosen in `menuconfig`:

| | **Variant A — `MXR_STATE_IN_DRAM`** | **Variant B — `MXR_STATE_IN_IRAM`** (default when tables are in IRAM) |
| --- | --- | --- |
| Attribute | empty → objects land in `.bss` | `MXR_IRAM_DATA_ATTR` → objects stay in IRAM |
| Field widths | natural (`bool`/`uint8_t`/`uint16_t`, `COMPACT_TYPES` applies) | forced to 32 bit via `MXR_FIELD_BOOL` / `_U8` / `_U16`; `COMPACT_TYPES` stops applying to `mxr_region_t` / `mxr_status_t` |
| Size-class typedefs | `uint16_t` under `COMPACT_TYPES` | forced `uint32_t` |
| `s_stats` / region element size¹ | 184 B / 44 B | 204 B / 48 B |
| Regression barrier | source audit | `_Static_assert` checks selected fields; also run the source audit and inspect the ELF |
| Pick it when | DRAM is available and compact fields are useful | DRAM is scarce and the linked IRAM layout has enough space |

¹ With compact types and quick-fit enabled and binning disabled, a 32-bit host
ABI build measured 184 B / 44 B for DRAM state and 204 B / 48 B for IRAM state.
The saved Xtensa validation ELF independently contains a 204-byte `s_stats` and
seven 48-byte elements in each region array; the DRAM-state figures have **not**
been measured on Xtensa here. These are `mxr_status_t` and one `mxr_region_t`,
**not the complete static footprint**: descriptor tables, other globals, debug
options and alignment add memory. Binning replaces one hint with `MXR_BIN_COUNT`
hints; its additional cost depends on the bin count. Verify your own map/ELF.

Two guard rails in `include/mxr_malloc.h`:

```c
/* state in IRAM is only possible together with IRAM descriptor tables */
#if defined(CONFIG_MXR_STATE_IN_IRAM) && !MXR_IRAM_PLACEMENT_ACTIVE
#error "CONFIG_MXR_STATE_IN_IRAM requires IRAM descriptor placement ..."
#endif

/* in variant B selected fields are checked for word width */
MXR_ASSERT_WORD_FIELD(mxr_region_t, max_bytes);
MXR_ASSERT_WORD_FIELD(mxr_status_t, max_active_allocs);
/* ... */
```

Values that bypass `COMPACT_TYPES` on purpose: the quick-fit hint fields
(`hint_len`, `hint_len[MXR_BIN_COUNT]`) are always `uint32_t` — they cache
byte lengths and are not part of the size-class packing.

### Audit your tree

`tools/check_iram_widths.py` is a dependency-free, source-level audit of the
rule. It resolves `MXR_STATE_DATA_ATTR` / `MXR_IRAM_DATA_ATTR` objects, computes
field widths **for both placement variants**, follows aliases such as
`mxr_region_t *r = &s_region[0]`, and classifies each access as hot or cold
path:

```bash
# From the MXR-MALLOC repository root; exit 1 on findings, 2 on missing input.
python3 tools/check_iram_widths.py mxr_malloc/
```

```
РЕЖИМ B (MXR_STATE_PLACEMENT = IRAM, поля 32 бита)
  s_stats                : mxr_status_t   -> безопасно (все поля 32-бит)
  s_region               : mxr_region_t   -> безопасно (все поля 32-бит)
  Нарушений не найдено.
РЕЖИМ A (MXR_STATE_PLACEMENT = DRAM, состояние в .bss)
  Нарушений не найдено.
ИТОГ: нарушений нет ни в одном проверенном режиме.
```

The auditor only checks the source patterns it recognizes; it is not a proof
of every pointer-derived access or of the compiled instruction widths. To run
it during CMake configure in a project using the copied component, first copy
the separate tool to the **project root** (the Quick Start copies only the
component):

```bash
mkdir -p tools
cp "$HOME/MXR-MALLOC/tools/check_iram_widths.py" tools/
```

Then add this optional check to `components/mxr_malloc/CMakeLists.txt`:

```cmake
find_package(PythonInterp 3 REQUIRED)  # available with the SDK's CMake < 4
set(MXR_WIDTH_AUDIT "${CMAKE_SOURCE_DIR}/tools/check_iram_widths.py")
execute_process(
    COMMAND "${PYTHON_EXECUTABLE}" "${MXR_WIDTH_AUDIT}" "${CMAKE_CURRENT_LIST_DIR}"
    RESULT_VARIABLE mxr_audit
)
if(NOT "${mxr_audit}" STREQUAL "0")
    message(FATAL_ERROR "MxR IRAM width audit failed; see output above")
endif()
```

Adjust the tool path if you vendor it elsewhere; a missing tool also fails
configuration. Re-run the audit and inspect the target ELF when options,
compiler or source change.

### Measure on the target

No IRAM-access or allocator lock-latency numbers are claimed for this checkout.
For a representative measurement, use a development board, inspect the generated
instructions, prevent benchmark loops from being optimized away, and measure
with the actual SDK, compiler, WiFi and interrupt load. See the hardware test
plan in [docs/VALIDATION.md](docs/VALIDATION.md).

## 🧠 Allocation Strategy

```
malloc_caps(size, caps)
 │
 ├─ MXR_CAP_PREFER_IRAM set ?
 │   └─ strip the bit, remember the preference (it never causes a failure)
 │
 ├─ caps & EXEC ?
 │   └─ IRAM only (hard-bound EXEC zone)
 │       ├─ exec_zone_end == 0 ? → REJECT (exec_zone_rejects++)
 │       ├─ first-fit within the configured EXEC zone
 │       ├─ size > zone ? → REJECT (exec_zone_rejects++)
 │       └─ no gap      ? → REJECT (alloc_fail_no_memory++)
 │       └─ found → insert desc (EXEC flag) → return (IRAM)
 │
 ├─ [MXR_CAP_PREFER_IRAM] → IRAM fallback attempt (before DRAM)
 │
 ├─ [CONFIG_MXR_IRAM_FB_ORDER_IRAM_FIRST]
 │   └─ IRAM fallback attempt (BEFORE DRAM — original MxR order)
 │
 ├─ DRAM — Step 1: own size-class region
 │   └─ best-fit with early exit + anti-sliver expansion
 │
 ├─ DRAM — Step 2: cross-region fallback (if MXR_DRAM_CROSS_ENABLED)
 │   ├─ max_bytes GUARD   (skipped when preset = All)
 │   ├─ min_bytes guard   (skipped when preset = All)
 │   └─ directional search
 │
 ├─ [CONFIG_MXR_IRAM_FB_ORDER_DRAM_FIRST]  ← DEFAULT
 │   └─ IRAM fallback attempt (AFTER DRAM fails)
 │
 └─ FAIL → return NULL

 IRAM fallback attempt (shared by both orders):
  │  Allowed when: caps has 32BIT or INTERNAL or caps==0,
  │                and caps has NO 8BIT / DMA / SPIRAM / EXEC,
  │                and IRAM fb zone is non-empty, and block ≤ FB_MAX
  │
  ├─ Step 1: own fb size-class region
  │   └─ best-fit + early exit, block placed at TOP of gap
  └─ Step 2: IRAM fb cross-region (if MXR_IRAM_CROSS_ENABLED)
      ├─ max_bytes GUARD   (skipped when preset = All)
      ├─ min_bytes guard   (skipped when preset = All)
      └─ directional search, block placed at TOP of gap
  └─ found → insert desc → return (IRAM)
```

### Anti-sliver expansion

When a block is cut from a gap and the leftover tail would be smaller than
`MXR_MIN_SLICE_BYTES`, the block is expanded to consume the entire gap,
preventing unusable micro-fragments. Expansion is capped by the region's
`max_bytes` so a block never crosses its size class. The same rule protects
`realloc` shrink (a tiny tail is not split off) and `realloc` grow (a tiny
trailing gap is absorbed).

### Best-fit early exit

With early exit enabled, the free-gap search may stop at a gap with
`waste <= max(4, size >> MXR_BEST_FIT_WASTE_SHIFT)`. Disabling it uses a
strict best-fit scan (an exact fit can still stop the scan). An optional
big-gap guard changes the acceptance policy when enabled.

## ⚡ Optimization & debug features (the `Optimization` menu)

| Option | Default | What it does |
| --- | --- | --- |
| `MXR_QUICK_FIT_HINT_ENABLE` | **y** | Remembers one known-free gap per DRAM region, providing a possible O(1) allocation fast path; it is not necessarily the largest gap. |
| `MXR_BINNING` | n | One remembered gap per logarithmic size bin, replacing the single hint. Requires quick-fit; storage depends on bin count. |
| `MXR_BIN_COUNT` | 4 | Number of bins per region (2–8). |
| `MXR_BIG_GAP_GUARD` | n | Allows a relaxed early exit for suitably sized gaps while avoiding premature splitting of disproportionately large gaps. |
| `MXR_BIG_GAP_MIN` | 1024 | Only gaps ≥ this size are guarded. |
| `MXR_BIG_GAP_FACTOR_SHIFT` | 2 | Guard ratio: block must be ≥ `gap >> shift`. |
| `MXR_DESC_DYNAMIC` | n | Descriptor table carved from the DRAM heap tail, grows/shrinks in chunks (needs tables in DRAM). |
| `MXR_DESC_INIT` / `MXR_DESC_CHUNK` | 32 / 16 | Initial table size and growth chunk (in descriptors). |
| `MXR_IRAM_DESC_DYNAMIC` | n | Same idea for the IRAM fallback heap (requires the fallback zone). |
| `MXR_CANARY` | n | 4-byte head + 4-byte tail canary per block (**+8 B per block**). Corrupt detection quarantines the block on `free`/`realloc`. Debug only — see Known Limitations. |
| `MXR_DOUBLE_FREE_DETECT` | n | Ring of recent frees; a repeated pointer is reported instead of corrupting the heap. |
| `MXR_DFD_RING_SIZE` | 16 | Ring size (4–256). |

All of these report through `mxr_status_t` counters (`quick_fit_hint_hits/misses`,
`canary_violations`, `double_free_detects`, `bgg_relaxed_accepts`,
`desc_growth_events` / `desc_shrink_events`) and through `mxr_dump()`.

## 🔀 Cross-region fallback

Cross-region fallback is a **last resort** used when a block cannot fit in its
own size-class region. It is controlled by a master switch plus **independent**
per-arena enable switches and guards:

- `MXR_CROSS_REGION_FALLBACK` — master switch.
- `MXR_DRAM_CROSS_ENABLED` — DRAM cross-region on/off.
- `MXR_IRAM_CROSS_ENABLED` — IRAM fallback cross-region on/off.

Each cross-region placement is subject to two guards (DRAM and IRAM each have
their own pair):

| Guard | Purpose | Presets |
| --- | --- | --- |
| **max_bytes GUARD** | Protects a target region from blocks too large for its size class. Rejects `bytes > max_bytes × N/D`. | Conservative 50% · Moderate 75% · Aggressive 90% · **All** (no check) |
| **min_bytes guard** | Protects large-block regions from tiny allocations. Skips when `bytes × DIVISOR < min_bytes`. | Conservative ÷1 · Moderate ÷2 · Aggressive ÷4 · **All** (no check) |

Choosing **All** disables that guard entirely. Rejections are counted in
`cross_region_guard_rejects`. When a region is scanned but no gap is found,
`cross_region_skip_fragmented` is incremented.

The search is **directional**: regions are tried moving away from the full
region (larger regions first when the full region is in the lower half, smaller
regions first otherwise).

## 🚀 Quick Start

**Prerequisites:** an ESP8266 RTOS SDK project and a configured SDK/toolchain.
The recorded validation used SDK commit
[`858c7c2`](https://github.com/espressif/ESP8266_RTOS_SDK/tree/858c7c2eb9004691f2c736c64a23715f6ea900c4)
and Espressif GCC 8.4.0. Other SDK versions and forks require their own checks.

**1. Add the component** (from the root of your existing project):

```bash
# Clone once; choose another destination if this path already exists.
git clone https://github.com/Dzantemir/MXR-MALLOC.git "$HOME/MXR-MALLOC"
mkdir -p components
# Copy the component subdirectory, not the repository root.
cp -R "$HOME/MXR-MALLOC/mxr_malloc" components/mxr_malloc
```

Copy into a project that does not already have `components/mxr_malloc`, or
replace that component deliberately. Keep the component directory named
`mxr_malloc`: the linker fragment refers to `libmxr_malloc.a`. As an
alternative, set `EXTRA_COMPONENT_DIRS` to the repository's `mxr_malloc/`
directory before including the SDK project CMake file.

**2. Configure and build**

```bash
idf.py menuconfig          # open the MxR-Malloc menu
idf.py build
idf.py -p YOUR_SERIAL_PORT flash monitor
```

Start with **Wrap** integration and `MXR_DEFAULT_DRAM_ONLY=y`. Review arena
sizes and all options for the application; Kconfig defaults apply only when
the project's existing `sdkconfig` has not overridden them. For IRAM-BSS
placement, check the linker map and startup-zeroed range. Verify wrapper symbols
and heap behavior in the final ELF rather than assuming all library calls were
intercepted. `mxr_dump()` can report the resulting allocator state; init logs
depend on the configured log level.

## ⚙️ Configuration

### Region layout

Both DRAM and IRAM-fallback topologies are defined by one string each:

```
CONFIG_MXR_REGION_CONFIG="4-8%,32-10%,64-10%,128-12%,256-10%,512-20%,1024-0%"
CONFIG_MXR_IRAM_FALLBACK_REGION_CONFIG="4-8%,32-10%,64-10%,128-12%,256-10%,512-20%,1024-0%"
```

| Entry | Meaning |
| --- | --- |
| `4-8%` | Region 0: blocks ≥ 4 bytes, gets 8% of the zone |
| `32-10%` | Region 1: blocks ≥ 32 bytes, gets 10% |
| `1024-0%` | Last region: unlimited, absorbs all leftover memory |

- The last region has no size-class upper bound and receives remaining arena
  memory; a zero percentage is allowed only for the last entry.
- The first boundary must be at most 4; boundaries must remain strictly
  increasing after 4-byte alignment; percentages sum to at most 100 and
  non-last entries must leave space for the last region. CMake checks the
  configured strings (IRAM fallback only when enabled).
- An empty string selects one flat region. With compact types **and DRAM state**,
  each aligned boundary must fit in 16 bits: for example, 65534 and 65535
  round to 65536 and are rejected. The compact-boundary limit is not applied
  when state is in IRAM and the region fields are 32-bit.

### Key options

| Option | Default | Description |
| --- | --- | --- |
| `MXR_MAX_DESC` | 256 | Max DRAM descriptors |
| `MXR_IRAM_MAX_DESC` | 128 | Max IRAM descriptors |
| `MXR_COMPACT_TYPES` | y | `uint16_t` for caps/min/max/count (ignored for state structs in variant B) |
| `MXR_USE_IRAM` | y if SDK permits IRAM heap | Enable IRAM heap |
| `MXR_IRAM_RESERVE_BYTES` | 2048 | EXEC reserve; reserve `0` disables EXEC except when whole-IRAM EXEC is selected with fallback off |
| `MXR_IRAM_FALLBACK_ENABLED` | y | Enable non-EXEC 32-bit/INTERNAL fallback into IRAM |
| `MXR_DEFAULT_DRAM_ONLY` | y | Ordinary malloc family requests `8BIT \| 32BIT`; explicit caps are unchanged |
| `MXR_IRAM_FALLBACK_MAX_BYTES` | 0 (∞) | Max non-EXEC block allowed in IRAM fb |
| `MXR_IRAM_FALLBACK_REGION_CONFIG` | 7-class string | IRAM fb region layout |
| `MXR_IRAM_FB_ORDER_*` | `DRAM_FIRST` | IRAM-first vs DRAM-first fallback order |
| `MXR_IRAM_EXEC_WHOLE_IF_NO_FB` | y (when applicable) | With fallback off, use the whole available IRAM arena for EXEC; otherwise keep only the reserve |
| `MXR_CROSS_REGION_FALLBACK` | y | Cross-region master switch |
| `MXR_DRAM_CROSS_ENABLED` | y | DRAM cross-region on/off |
| `MXR_IRAM_CROSS_ENABLED` | y | IRAM fb cross-region on/off |
| `MXR_ANTI_SLIVER` | y | Absorb tiny leftover gaps |
| `MXR_MIN_SLICE_BYTES` | 8 | Anti-sliver threshold (4–64) |
| `MXR_BEST_FIT_EARLY_EXIT` | y | Best-fit early exit |
| `MXR_BEST_FIT_WASTE_SHIFT` | 2 | Early-exit waste threshold (1–4) |
| `MXR_IRAM_HOT_PATH_DISABLED` | n | Keep malloc/free out of IRAM |
| `MXR_IRAM_PATH_CORE` | y | IRAM hot path = malloc/free only |
| `MXR_IRAM_PATH_ALLOC_FAMILY` | n | IRAM hot path = +calloc/zalloc/realloc |

### Placement: descriptor tables and allocator state

| Option | Effect |
| --- | --- |
| `MXR_DESC_IN_DRAM` | Descriptor tables in `.bss` — default, safest |
| `MXR_DESC_IN_IRAM_TEXT` | Tables in `.iram0.text` — no linker patch needed |
| `MXR_DESC_IN_IRAM_BSS` | Tables in SDK `.iram0.bss` — automatically mapped by `ld/mxr_sections.lf` in the component CMake build |
| `MXR_STATE_IN_IRAM` | Variant B: `s_stats` / `s_region[]` / `s_iram_fb_region[]` stay in IRAM with **all-32-bit fields** |
| `MXR_STATE_IN_DRAM` | Variant A: those objects have no IRAM attribute → `.bss`, natural field widths |

The state placement choice exists **only** when the tables are in IRAM, and
`MXR_STATE_IN_IRAM` without IRAM tables is a compile-time `#error`. See
[IRAM safety](#-iram-safety) for the byte counts and the reasoning.

> Static descriptor tables alone use `MXR_MAX_DESC × 8` bytes plus
> `MXR_IRAM_MAX_DESC × 8` bytes when IRAM is enabled (3072 bytes at the usual
> 256/128 defaults). Region arrays, status, other globals, alignment and debug
> options are additional. Dynamic tables are carved from arena tails instead.
> Check `idf.py size` and the map file for the selected configuration.
>
> The BSS linker fragment names `libmxr_malloc.a`. If the component is renamed,
> update the fragment and verify that the symbols fall inside the SDK's
> startup-zeroed IRAM BSS range and before `_iram_end`.

## 🔌 Integration Modes

**Wrap mode (Kconfig default, recommended starting point)** keeps the original
SDK heap in the build and supplies linker `--wrap` flags. For the checked SDK,
`heap_caps_malloc` is a macro that expands to `_heap_caps_malloc(size, caps,
file, line)`, which is wrapped as follows:

```
heap_caps_malloc(...) → _heap_caps_malloc(...) → __wrap__heap_caps_malloc(...) → mxr_malloc_caps(...)
```

`--wrap` redirects eligible linker references, not necessarily every call in a
prebuilt library or every internal same-object call. Inspect the map/final ELF
and test the actual application. Enable the relevant optional wrap flags for
heap queries, default-pool functions, system queries and libc calls. Original
SDK heap tracing is not compatible with the MxR wrap path.

**Compat mode** defines the SDK-style `heap_caps_*` implementation directly;
exclude the conflicting stock heap implementation or duplicate symbols may
result. **Port mode** supplies the compatibility layer plus standard libc
`malloc`/`free`/`calloc`/`realloc`/`zalloc`; conflicting SDK heap and libc
symbols must be excluded. PORT and COMPAT need a complete application link
check, not just a component compile.

Relevant options: `MXR_WRAP_HEAP_QUERY`, `MXR_WRAP_DEFAULT_POOL`,
`MXR_WRAP_ESP_SYSTEM`, `MXR_WRAP_LIBC`, and the tracing warning
`MXR_WARN_HEAP_TRACING`. Keep allocation and deallocation within the same
allocator; mixing pointers from independently active heaps is unsafe.

## 📦 API

### Standard heap API (drop-in)

Include the SDK's `esp_heap_caps.h` to use `heap_caps_malloc`, `heap_caps_free`,
`heap_caps_calloc`, `heap_caps_realloc`, `heap_caps_zalloc` and the supported
heap-query functions. In the checked SDK the allocation names are macros
around `_heap_caps_*` functions with file/line parameters. In particular,
`heap_caps_get_allocated_size(void *ptr)` is a **per-pointer** query, not a
capability-mask total; use `mxr_get_allocated_total_caps(caps)` for the latter.

### MxR-native API

```c
void   mxr_init(void);
void  *mxr_malloc(size_t size);
void   mxr_free(void *ptr);
void  *mxr_calloc(size_t count, size_t size);
void  *mxr_realloc(void *ptr, size_t newsize);
void  *mxr_zalloc(size_t size);
void  *mxr_malloc_caps(size_t size, uint32_t caps);
void  *mxr_calloc_caps(size_t count, size_t size, uint32_t caps);
void  *mxr_realloc_caps(void *ptr, size_t newsize, uint32_t caps);
void  *mxr_zalloc_caps(size_t size, uint32_t caps);
void   mxr_get_status(mxr_status_t *status);
bool   mxr_get_region_status(int index, mxr_region_status_t *status);
bool   mxr_get_iram_fb_region_status(int index, mxr_region_status_t *status);
size_t mxr_get_free_size_caps(uint32_t caps);
size_t mxr_get_min_free_size_caps(uint32_t caps);
size_t mxr_get_total_size_caps(uint32_t caps);
size_t mxr_get_largest_free_block_caps(uint32_t caps);
size_t mxr_get_allocated_total_caps(uint32_t caps);
size_t mxr_get_allocated_size_caps(uint32_t caps);  /* compatibility alias */
size_t mxr_get_allocated_size_by_ptr(void *ptr);
void   mxr_dump(void);
void   mxr_dram_arena_bounds(uint8_t **start, uint8_t **end);
/* Also available when CONFIG_MXR_USE_IRAM is enabled: */
void   mxr_iram_arena_bounds(uint8_t **start, uint8_t **end);
```

The arena-bound functions have weak platform defaults that an application may
override. `mxr_get_largest_free_block_caps()` is a current estimate of the
largest qualifying user payload, **not a reservation** or a guarantee that a
later allocation will succeed. Consult `include/mxr_malloc.h` for the full API.

### Capability bits

```c
MALLOC_CAP_EXEC      (1 << 0)   // executable (IRAM EXEC zone only)
MALLOC_CAP_32BIT     (1 << 1)   // 32-bit aligned access
MALLOC_CAP_8BIT      (1 << 2)   // 8-bit access (DRAM only)
MALLOC_CAP_DMA       (1 << 3)   // DMA-capable (DRAM only)
MALLOC_CAP_SPIRAM    (1 << 10)  // compatibility
MALLOC_CAP_INTERNAL  (1 << 11)  // internal memory (DRAM or IRAM fb)
MXR_CAP_PREFER_IRAM  (1u << 20) // MxR-only SOFT placement hint: try IRAM fb first
```

> **IRAM fallback admission:** a request enters the IRAM fallback path when
> it has `32BIT` **or** `INTERNAL` **or** `caps == 0`, and does **not** have
> `8BIT`, `DMA`, `SPIRAM`, or `EXEC`.

> **`MXR_CAP_PREFER_IRAM`** is a preference, not a requirement: the bit is
> stripped before region matching; if IRAM cannot serve the request, it can
> fall through to DRAM. The request can still fail for normal resource or
> capability reasons. `prefer_iram_hits` counts successful preferred IRAM
> attempts; `prefer_iram_misses` counts failed IRAM attempts, even if the
> subsequent DRAM allocation also fails. The hint is
> ignored when the IRAM heap or the fallback zone is disabled, and it is
> **not** understood by the stock SDK heap (there it makes the request
> unsatisfiable) — set it only in builds where MxR-Malloc is linked, and only
> for buffers that are accessed exclusively with 32-bit loads/stores.

## 📊 Diagnostics

### Dump levels

| Level | Output |
| --- | --- |
| `MXR_DUMP_MINIMAL` | total / free / min_free / largest (2 lines) |
| `MXR_DUMP_NORMAL` | + regions, IRAM fb regions, EXEC zone, counters (~25 lines) |
| `MXR_DUMP_FULL` | + every descriptor (off/len/iram/exec) |

### Example output

Illustrative output from a different region layout, not a current benchmark
or a boot log guaranteed by the default log level:

```
I mxr_malloc: MxR dump: initialized=1
I mxr_malloc: total=86304 free=71200 min_free=68400 largest=65536
I mxr_malloc: desc dram=42/256 iram=3/128 max_active=45
I mxr_malloc: exec=3 iram_fb=2 prefer_iram=1/0 cross=0 cross_skip=0 guard_rej=0 caps_skip=0 free_skip=0 cache_skip=0
I mxr_malloc: insert_fail: bounds=0 overlap=0 dup=0 table_full=0
I mxr_malloc: region_init=ok iram_fb_init=ok
I mxr_malloc: DRAM frag: pct=12% gaps=6 slivers=2(33%) bf_early=31 anti_sliver=2
I mxr_malloc: DRAM: base=0x3ffe9a10 total=78832 free=71200 min_free=68400
I mxr_malloc: IRAM: base=0x4010a230 total=7472 free=5424 min_free=5424 fb_zone=5424 exec_zone=2048 exec_free=1920 exec_rejects=0
I mxr_malloc: iram_fb 0: start=2048 total=5424 min=4 max=-1 free=5424 min_free=5424 largest=5424 alloc=2
I mxr_malloc: region 0: caps=0x0000080e start=0     total=9456  min=4    max=127  ...
I mxr_malloc: region 1: caps=0x0000080e start=9456  total=11032 min=128  max=255  ...
I mxr_malloc: region 2: caps=0x0000080e start=20488 total=7880  min=256  max=511  ...
I mxr_malloc: region 3: caps=0x0000080e start=28368 total=19708 min=512  max=1279 ...
I mxr_malloc: region 4: caps=0x0000080e start=48076 total=30756 min=1280 max=-1   ...
I mxr_malloc: stats: fail_mem=0 fail_table=0 invalid_free=0
```

### Notable counters (`mxr_status_t`)

| Field | Meaning |
| --- | --- |
| `exec_allocs` | EXEC allocations served from the EXEC zone |
| `exec_zone_rejects` | EXEC requests rejected (zone empty / block too large) |
| `iram_fallback_allocs` | Non-EXEC 32-bit allocations placed in IRAM |
| `prefer_iram_hits` / `prefer_iram_misses` | Preferred IRAM attempts that succeeded / failed; a miss can be followed by either DRAM success or overall failure |
| `cross_region_allocs` | Cross-region placements |
| `cross_region_guard_rejects` | Cross-region attempts rejected by GUARD / min_bytes guard |
| `cross_region_skip_fragmented` | Cross-region scans that found no gap |
| `fragmentation_pct` | `(free − largest) / free × 100` |
| `gap_count` / `sliver_count` | Free gaps / gaps below `MXR_MIN_SLICE_BYTES` |
| `best_fit_early_exits` | Best-fit searches that stopped early |
| `anti_sliver_expansions` | Blocks expanded to absorb a sliver |
| `quick_fit_hint_hits` / `_misses` | O(1) hint served the query / had to fall back to a search |
| `bgg_relaxed_accepts` | Big-gap guard relaxed a too-small split |
| `canary_violations` | Blocks whose canary was found damaged (debug builds) |
| `double_free_detects` | Repeated frees caught by the DFD ring |
| `desc_growth_events` / `desc_shrink_events` | Dynamic descriptor table resizes |
| `iram_exec_zone_total/free/min_free` | EXEC zone capacity / free / low-water mark |

## ⚠️ Known Limitations

- **Target and memory map** — intended for ESP8266 RTOS SDK. Arena sizes are
  constrained by the board/linker memory map; descriptor offsets and lengths
  use 31-bit fields, not a 128 KB format limit. Override weak arena-bound hooks
  only when the target layout is understood.
- **No heap tracing** — `CONFIG_HEAP_TRACING` is incompatible with wrap mode.
  CMake will emit a warning if both are enabled.
- **IRAM access width** — use aligned 32-bit operations for IRAM data. The
  placement types and selected-field assertions help enforce this, but do not
  prove every pointer-derived access or every compiled instruction is safe.
  Run the width audit, inspect the ELF and test the target. The checked SDK
  emulates some sub-word accesses, but unsupported cases can panic.
- **Variant B ignores `COMPACT_TYPES` for placed state types** — its fields
  are widened to words. Variant A can use compact fields in DRAM; exact memory
  usage depends on region count and options.
- **Compact boundaries** — with `MXR_COMPACT_TYPES=y` and DRAM state, the
  4-byte-aligned boundary must fit in 16 bits. State-in-IRAM uses word-sized
  fields and is exempt from this particular compact limit.
- **`MXR_CANARY` costs 8 bytes per block** and inflates the cluster size of
  every size class; with an aggressive small-class layout (e.g. only 8% of the
  arena below 128 B) the small region can be starved and allocations start
  failing. Use it for debugging, not in production firmware, and re-check your
  region percentages when you enable it.
- **`MXR_DOUBLE_FREE_DETECT` is heuristic** — the ring catches recent repeats;
  a pointer freed long ago and re-freed later may still slip past.
- **No in-place `realloc` across regions** — the block is moved if it does not
  fit.
- **EXEC is DRAM-invisible** — `MALLOC_CAP_EXEC` never falls back to DRAM and
  never leaves the EXEC zone.
- **`MXR_IRAM_PATH_ALLOC_FAMILY`** — placing the full allocation family in IRAM
  consumes significant IRAM. Check `idf.py size` before enabling.
- **IRAM fb order** — with the default `DRAM_FIRST`, pure-32-bit/INTERNAL
  allocations reach IRAM only after DRAM is exhausted. Use `IRAM_FIRST`
  (original behavior) or the per-call `MXR_CAP_PREFER_IRAM` hint if you want
  IRAM preferred.
- **IRAM fb region_for_size** — no implicit fallback to first/last region;
  a misconfigured layout that leaves a size hole will return `NULL` for
  that size class instead of silently using a wrong region.
- **`MXR_DESC_DYNAMIC` requires DRAM table placement** — it carves the table
  from the heap tail. Growth requires enough free tail space and a full chunk;
  it can fail before reaching the configured ceiling.
- **Concurrency and cache-off** — do not free or reallocate the same pointer
  concurrently without application-level synchronization. `mxr_init()`,
  diagnostics and dump are not cache-off APIs. Even with the alloc-family
  IRAM option, physical cache-off, WiFi/NMI stress and lock latency still need
  on-device testing. An IRAM attribute by itself is not a proof of safety.
- **Tests and manifest** — the checked-in host regression script and
  `SHA256SUMS` need maintenance; see [Testing](#-testing).

## 📁 Project Structure

```
MXR-MALLOC/
├── README.md, LICENSE, SHA256SUMS
├── index.html                    # Interactive allocator simulator
├── logo-full.svg, logo-full-light.svg
├── mxr_malloc/                   # Copy this directory as the SDK component
│   ├── CMakeLists.txt            # Component registration, validation, wraps
│   ├── Kconfig.projbuild         # Configuration options
│   ├── include/mxr_malloc.h      # Public API and state/region types
│   ├── ld/mxr_sections.lf        # IRAM-BSS linker fragment
│   ├── mxr_malloc.c              # Core allocator
│   ├── mxr_heap_wrap.c           # Linker --wrap integration
│   ├── mxr_heap_compat.c         # Direct SDK heap compatibility layer
│   └── mxr_heap_port.c           # Standard libc replacement
├── examples/validation/          # Target smoke and opt-in cache-off test
├── tests/                        # Host regressions, compile matrix, ELF checks
├── tools/check_iram_widths.py    # Source-level IRAM width audit
├── docs/                         # Historical audit, validation and evidence
└── artifacts/validation/         # Saved ELF/BIN/map build evidence
```

The saved artifacts are evidence for a recorded build, not universal firmware
to flash to an arbitrary board or proof of hardware execution.

## 🧪 Testing

### Example usage

```c
#include <stdint.h>
#include "mxr_malloc.h"

void app_main(void)
{
    /* In an integrated build heap initialization is normally hooked at boot. */
    mxr_init();

    /* Byte-addressable, DMA-capable data stays in DRAM. */
    void *dma_buf = mxr_malloc_caps(512, MALLOC_CAP_8BIT | MALLOC_CAP_DMA);
    if (dma_buf) {
        /* Use the buffer, then release it. */
        mxr_free(dma_buf);
    }

    /* Soft IRAM preference: may fall back to DRAM or return NULL. */
    uint32_t *words = mxr_malloc_caps(64 * sizeof(*words),
                                     MALLOC_CAP_32BIT | MXR_CAP_PREFER_IRAM);
    if (words) {
        for (unsigned i = 0; i < 64; ++i) words[i] = i; /* word access only */
        mxr_free(words);
    }

    mxr_status_t status;
    mxr_get_status(&status);
    mxr_dump();
}
```

### Validation status

The repository includes historical **build/link and disassembly evidence** for
one WRAP validation build using the SDK and compiler above, plus an eight-case
compile-only matrix. The cache-off variant was linked but **not run**. These
saved results are not a fresh build of every current configuration, nor proof
of runtime behavior. COMPAT/PORT require their own full project link. The ELF
checker follows resolved normal-path direct and literal-loaded calls, but
excludes the SDK `ets_printf` panic path and does not prove pointer-derived
data references, ROM internals or asynchronous ISR/NMI behavior.

Physical ESP8266 cache-off execution, dynamic-table growth under load,
concurrency/WiFi/NMI stress and lock-latency measurements remain to be done.
Follow [docs/VALIDATION.md](docs/VALIDATION.md), especially its destructive-test
precautions and the exact scope of the ELF checker.

### Current host checks

```bash
python3 tools/check_iram_widths.py mxr_malloc/
python3 tests/regressions.py
```

The source-level IRAM-width auditor reports no violations in the current
checkout. **The checked-in `tests/regressions.py` currently fails before running
the tests:** its function extractor does not accept the `int16_t` return type
of `mxr_parse_region_config`. After updating the extractor, its invalid-parser
expectations must also be changed from `0` to `-1` to match the current code.
`docs/verification/regressions.txt` is historical evidence, not a current PASS.
The target matrix and ELF checks have additional SDK/toolchain requirements;
see their script headers and [docs/VALIDATION.md](docs/VALIDATION.md).

`SHA256SUMS` is also a historical/stale manifest: current files do not all match
it and it names a linker template that is no longer present. Do not use it as
an integrity check until it has been reviewed and regenerated for the actual
release contents (including any updated README).

### In the browser

`index.html` provides an interactive model of region geometry, cross-region
guards, quick-fit hints, binning, canaries, DFD, dynamic descriptor tables and
placement choices. It is an educational simulation, not the firmware or a
validation test. Open it in a browser, or serve it:

```bash
python3 -m http.server 8000   # then http://localhost:8000/index.html
```

Its settings panel includes **Descriptor table placement** and **Allocator
state placement** (A/B). Simulator defaults can differ from current Kconfig:
for example, `MXR_DEFAULT_DRAM_ONLY` starts unchecked in the page but defaults
to `y` in the component. Set the options to match your build; simulated arena
sizes and results are approximate.

## 📜 License

MIT — see [LICENSE](LICENSE) for details.

## 🙏 Acknowledgments

- ESP8266 RTOS SDK heap implementation for reference
- ESP-IDF `heap_caps` API design
- FreeRTOS community

<p align="center">
  <sub>Made with ❤️ for ESP8266</sub>
</p>
