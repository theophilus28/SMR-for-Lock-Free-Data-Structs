# Safe Memory Reclamation for Lock-Free Linked Lists

## Build

### Windows (Visual Studio / VS Code)

Open the project folder in VS Code with the CMake Tools extension and Visual Studio C++ Build Tools installed, or use a Developer PowerShell for Visual Studio 2022.

```powershell
cmake -S . -B build
cmake --build build --config Debug
```

### Linux

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
```

## Tests

Run the test suite through CTest:

**Windows:**
```powershell
ctest --test-dir build -C Debug --output-on-failure
```

**Linux:**
```bash
ctest --test-dir build --output-on-failure
```

The tests include:

- **`test_list`**: Checks empty-list behavior, sentinel-key restrictions, duplicate insertion, insertion and removal, contains results, and out-of-order operations. It also runs four threads that concurrently insert and then remove disjoint sets of 1,000 keys each. It tests Harris-Michael and Harris with HP and EBR, and Harris-SCOT with HP. The tests check that no retired nodes remain unreclaimed after the applicable cleanup.
- **`test_hp`**: Tests hazard-pointer reservation and reclamation behavior, including nodes that remain protected and nodes that become reclaimable.
- **`test_ebr`**: Tests EBR batch reclamation, delayed reclamation while operations remain active, and draining of remaining retired nodes.

Use a Debug build when running tests so C++ `assert` checks remain enabled. Passing these tests verifies the exercised cases; it is not a formal proof of correctness for every possible concurrent execution.

## Benchmarks

The project provides two benchmark executables:

- **`benchmark`**: Measures throughput and reclamation statistics for read-heavy, balanced, and write-heavy workloads.
- **`benchmark_stalled`**: Measures reclamation behavior over time with an optional stalled worker, allowing the effect of a long-running operation on memory reclamation to be examined.

### Standard benchmark

Arguments:

```text
benchmark <leaky|ebr|hp|harris|scot> <threads> <ops_per_thread> <read-heavy|balanced|write-heavy> [key_range] [seed]
```

Examples:

```bash
./build/benchmark leaky 4 100000 balanced
./build/benchmark ebr 4 100000 read-heavy 1024 42
./build/benchmark harris 4 100000 write-heavy
./build/benchmark scot 4 100000 balanced
```

The `leaky`, `ebr`, and `hp` schemes run Harris-Michael with the selected reclaimer. The `harris` scheme runs the Harris list with HP, and `scot` runs Harris-SCOT with HP. The default key range is 1024 and the default seed is 42.

### Stalled-thread benchmark

Arguments:

```text
benchmark_stalled <leaky|ebr|hp|harris|scot> <threads> <duration_seconds> [sample_interval_ms] [key_range] [seed] [stall_enabled]
```

Example:

```bash
./build/benchmark_stalled hp 4 10 100 1024 42 1
```

The final argument enables (`1`) or disables (`0`) the stalled worker. At least two threads are required. The default sample interval is 100 ms, key range is 1024, seed is 42, and stalled-worker mode is enabled.

### Windows benchmark scripts

After building the project in Release mode, the supplied PowerShell scripts automate repeated experiments and write CSV results to the project directory:

```powershell
cmake --build build --config Release
.\run_benchmarks.ps1
.\run_stalled_benchmarks.ps1
```

- `run_benchmarks.ps1` runs five trials across the configured schemes, thread counts, and workload types. Results are written to `benchmark_results.csv`.
- `run_stalled_benchmarks.ps1` runs five trials with stalled-worker mode enabled and disabled. Results are written to `stalled_benchmark_results.csv`.

The scripts use the benchmark executables under `build/Release/`.

