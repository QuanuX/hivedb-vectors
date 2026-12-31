<div align="center">
  <a href="https://quanux.org/HiveDB"><img src="assets/hivedb-hero-terminal.svg" width="100%" alt="QuanuX HiveDB · Vector search · Find similar windows across file rotations."></a>
  <img src="assets/hivedb-pillars-matrix.svg" width="100%" alt="Target · [101, 102] · Two observations in cents → Matches · 1–2 and 4–5 · Equal Euclidean distance → Evidence · One index pin · Repeat the same search">
  <img src="assets/hivedb-formal-specs.svg" width="100%" alt="HiveDBVectors · HiveDB::vectors · CMake 3.31+   /   POSIX">
</div>

<div align="center">

# QuanuX HiveDB · Vector search

**Which earlier move most closely matches this one?**

[Worked example](#worked-example) · [Install](#rolling-install) · [Build from source](#build-from-source) · [HiveDB core](https://github.com/QuanuX/HiveDB) · [Downloads](https://quanux.org/HiveDB#install)

</div>

A nearest-neighbor result becomes useful when an analyst can identify its source and reproduce the search at a specific time. Persist the derived index, keep its digest and record the exchange and arrival cutoffs alongside the query.

## Worked example

Consider prices `[101, 102, 103, 101, 102]`. With all five observations visible, the query `[101, 102]` has two exact matches. Move the arrival limit back to 4 and the second match disappears. The short session below lets you check the indexed result against an exhaustive search.

## Rolling install

This selection builds **HiveDBVectors 0.2.0** in the HiveDB rolling distribution. The RC4 bundle pairs the 0.2.0 extensions with the 0.1.0 native SDK. On Linux or macOS, provide CMake 3.31+, a C++26 toolchain and the [prerequisites below](#build-from-source).

```sh
conda create -n hivedb --override-channels -c QuanuX/label/rolling hivedb
conda activate hivedb
hive-plugins install --plugin vectors
export PATH="$CONDA_PREFIX/opt/hivedb/0.2.0rc4/bin:$PATH"
```

The installer includes HiveDB dependencies. Supply external development libraries separately. Use the paths printed by the installer if your prefix or release changes. To select this frozen beta in a fresh environment, use `-c QuanuX/label/beta hivedb=0.2.0rc4` in place of the rolling channel and package above.

Use this independent CPU plugin to find similar market windows across D02 rotations or to compare sparse numeric wide records. The C++ library and command line share the same persisted index and visibility checks. The original 0.1.0 writer, capture bytes and existing runtime geometry ABI stay unchanged.

## Build from source

Provide the installed HiveDB 0.1.0 and HiveDBPluginApi 0.2.0 prefixes, CMake 3.31+, C++26 and a POSIX filesystem with hard links. A reader-only SDK can create derived indexes and query them. The end-to-end test uses a full SDK to generate synthetic captures.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
    "-DCMAKE_PREFIX_PATH=$core;$plugin_api" -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build build --parallel
ctest --test-dir build --no-tests=error --output-on-failure
cmake --install build
```

An installed CMake consumer uses `find_package(HiveDBVectors 0.2.0 EXACT CONFIG REQUIRED)`, links `HiveDB::vectors` and includes [hivedb/vectors.hpp](include/hivedb/vectors.hpp).

## Try two-tick windows

Use a private empty index directory with no parent traversal or symlink components. The index holds one directory descriptor through reads, publication and sync. The example stores prices in cents and requests up to two matches through arrival 5 and exchange timestamp 14. The first and fourth arrivals begin exact matches.

```sh
set -eu
dir=$(mktemp -d)
hive create "$dir/asks" 1 5 7
printf '1,10,10,101\n2,11,11,102\n3,12,12,103\n4,13,13,101\n5,15,14,102\n' > "$dir/rows"
ack=$(hive append "$dir/asks" 7 empty 31 "$dir/rows")
pin=$(hive-vectors extend "$dir" empty ticks 2 2 "$dir/asks" 7 "${ack##*root=}")
hive-vectors verify "$dir" "$pin"
hive-vectors nearest "$dir" "$pin" euclidean 14 5 2 1=101 2=102
```

```text
hive-vectors extend DIR empty|PIN ticks|wide WIDTH DECIMALS CAPTURE FILE_ID ROOT
hive-vectors verify DIR PIN
hive-vectors nearest DIR PIN METRIC EXCHANGE_NS KNOWN_THROUGH K POS=VALUE ...
hive-vectors exhaustive DIR PIN METRIC EXCHANGE_NS KNOWN_THROUGH K POS=VALUE ...
```

Use a trusted source file ID and root from the producing application. Each successful extension prints one BLAKE3 pin. Keep this value independently. Use that pin in place of `empty` for the next extension. Keep the original files and receipts for audits. `verify` checks the derived objects and their index ordering against the requested pin. It does not re-read the original capture. Pin selection and authentication belong to the caller.

## Projection and visibility

- **ticks** uses the previous 1–64 consecutive arrivals including the candidate end. Every observation must meet both inclusive cutoffs. A hidden tick breaks the window. A window can span file or publication boundaries. When searching historical analogues of a current observation, set the arrival limit before the query window begins to exclude the observation itself. Overlapping results are permitted.
- **wide** projects one numeric D02 wide record at a time. Choose the logical width up to 2⁶³−1 and supply strictly increasing one-based positions. Use `2=0` for a numeric zero, `2=` for an empty cell and omit 2 for a missing cell. Only identical position and empty-cell masks are comparable. No dense expansion occurs. For example, `1=3 8= 1000000000=4` has two numeric coordinates and one empty coordinate. A record without an exchange timestamp is excluded from time-limited search. Non-numeric payloads, FIX records and changes in width are rejected by this profile.
- **units** use signed 64-bit integers. Wide payloads and queries use decimal ASCII integers without a leading plus, whitespace or decimal separator. DECIMALS fixes the common unit as 10 to the power of minus DECIMALS, from 0 to 18. The caller selects a consistent instrument and unit system.
- **cutoffs** use a global arrival sequence starting at 1. A limit of 0 selects no observations and a limit past indexed coverage fails. The report preserves the pin, stream, two cutoffs, global and local endpoint sequences, file IDs, epochs and source roots. The most recent source root authenticating an earlier row can differ from the root originally indexed for that row. Keep the chosen index pin for reproducibility.

## Scores and ordering

| Metric | Distance and numeric behavior |
| --- | --- |
| `manhattan` | Sum of absolute differences. Compare exact unsigned 192-bit totals before reporting scaled distance. |
| `euclidean` | Compare exact unsigned 192-bit sums of squared differences. Report square root divided by the fixed-point scale. |
| `cosine` | Half the squared chord between unit vectors. Zero-norm query vectors fail and zero-norm candidates are skipped. |
| `normalized` | Euclidean distance after centering and dividing by population standard deviation. Constant query vectors fail and constant candidates are skipped. |

The last two metrics use ordered IEEE binary64 arithmetic without contraction or fast math. For normalization the first coordinate is subtracted using unsigned integer magnitudes before conversion. Floating-point scores can vary by toolchain. Manhattan and Euclidean reports include `exact_be`, three unsigned decimal strings in most-significant-word order before scaling or square root. All metrics break equal scores by the earliest global end sequence. K is 1–4096.

## Index lifecycle and costs

Each append creates an immutable `.hvx` segment linked to the previous pin. A repeated head reuses the existing pin. Same-file growth requires the earlier generation's receipt root to match. A rotation requires the same stream, a later epoch and a new file ID. The full native tick snapshot or record manifest is verified at extension. Only new wide objects are projected. The old index chain is validated and loaded, but only new observations are sorted and persisted. An already open index remains pinned.

The index orders each segment by sparse mask, first numeric coordinate and arrival. L1 and L2 searches walk outward from the query coordinate. A coordinate gap strictly exceeding the current worst retained distance excludes all remaining candidates in that segment. There is one additional stopping condition across segments. Once K visible full vectors have distance zero, every remaining exact match must be later in arrival order. This follows because all exact matches share the same mask and first numeric coordinate, and segments are chronological.

For a tick segment whose smallest and largest starting prices are equal, all window starts lie in a single constant run. The search examines up to K visible, scorable copies of the identical full window in arrival order. Further copies cannot improve their scores or win an earlier tie. The last W−1 prices in the segment may differ, so the search checks those prices before skipping copies and evaluates any changed tail. It still compares results across segment boundaries. This optimization applies even when the query differs from the plateau.

Other nonzero ties still require arrival-order comparison. Cosine and normalized searches cannot use the L1/L2 coordinate bound because differently scaled or shifted vectors can have equal direction. Broad queries and interrupted runs can approach exhaustive cost. Use `exhaustive` to compare results. `examined` counts visited candidate windows before visibility filtering.

Reuse an open C++ index for repeated queries. Opening an index verifies the full chain and loads it into memory. The chain is limited to 4,096 segments, 1,000,000 arrivals, 4,000,000 present cells and 160 MiB of serialized objects. Heap use can exceed the on-disk size. The index stores raw projected values, so protect it like the original capture. Updates use same-directory exclusive temporary files and atomic hard-link publication. Concurrent extenders can intentionally produce different branch pins. The application owns serialization of its selected pin. Existing objects remain available for older readers.

## Ownership and license

**Copyright © 2026 QuanuX.** QuanuX develops and maintains HiveDB and does not accept outside contributions.

QuanuX licenses this component under the [GNU Affero General Public License, version 3 only](LICENSE) (`AGPL-3.0-only`). See [NOTICE](NOTICE) for attribution.
