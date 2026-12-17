# ComputeQL - a GPU-accelerated SQL database

ComputeQL is a from-scratch, columnar SQL database written in C99 that runs queries on the GPU through [Vulkan](https://en.wikipedia.org/wiki/Vulkan_(API)) compute shaders. You write ordinary SQL (`SELECT ... JOIN ... WHERE ... GROUP BY ...`); the engine parses it, plans and optimizes it, generates a small compute kernel for the query's filter, and runs scans, joins, aggregates and sorts across thousands of GPU threads. It works on any Vulkan 1.x GPU (NVIDIA, AMD, Intel), not just CUDA hardware, and in server mode it speaks the PostgreSQL wire protocol, so `psql` and standard Postgres drivers can connect to it.

**Contents:** [Performance](#performance) · [How a query runs](#how-a-query-runs) · [SQL and features](#sql-and-features) · [Project structure](#project-structure) · [Requirements](#requirements) · [Building](#building) · [Running](#running) · [Testing](#testing) · [Reproducing the paper](#reproducing-the-paper) · [Limitations](#limitations) · [Future work](#future-work)

The goal is large data: scans, joins and aggregates over tens of millions to billions of rows, where GPU memory bandwidth beats a CPU (see [Limitations](#limitations)).

## Performance

Measured on a Ryzen 5 5600X (6 cores / 12 threads), 32 GB RAM, AMD Radeon RX 6700 XT (12 GB), Windows 11. All numbers are medians of the harness's timed runs, end to end (prepare + execute + fetch), against DuckDB (C API, all threads) on the same machine, with result checksums compared between engines.

"Warm" means the touched columns are already resident in VRAM, which is the steady state for repeated queries on a table that fits. A cold first query pays the host-to-GPU copy once: at 1B rows, 440–700 ms for 1.9–3.8 GB of columns.

### 1 billion rows (4 × u32 columns, 14.9 GB)

| query | ComputeQL | DuckDB | speedup |
|---|---:|---:|---:|
| `SUM`, `MIN`, `MAX` | 8.5 ms | 467 ms | 55× |
| filter + count (2% selective) | 6.3 ms | 247 ms | 39× |
| `GROUP BY` region (50 groups) | 20 ms | 628 ms | 31× |
| join 50-row table, filtered | 19 ms | 609 ms | 32× |
| find one row by key | 17 ms | 282 ms | 16× |
| `GROUP BY` amount (10k groups) | 120 ms | 1,697 ms | 14× |
| join 1M-row table | 129 ms | 1,593 ms | 12× |

### 100 million rows

| query | ComputeQL | DuckDB | speedup |
|---|---:|---:|---:|
| `SUM`, `MIN`, `MAX` | 1.3 ms | 41 ms | 32× |
| `GROUP BY` region (50 groups) | 3.4 ms | 61 ms | 18× |
| `GROUP BY` amount (10k groups) | 14.5 ms | 179 ms | 12× |
| join 1M-row table | 28 ms | 175 ms | 6× |

### 10 million rows, 30-column event table (37 queries)

ComputeQL was faster on 36 of 37 queries. A selection:

| query | ComputeQL | DuckDB | speedup |
|---|---:|---:|---:|
| group by dict string (200 groups) | 0.43 ms | 39.8 ms | 93× |
| group by status (5 groups), f64 measures | 0.79 ms | 62.2 ms | 79× |
| filter on dictionary string equality | 0.31 ms | 8.2 ms | 27× |
| group by region (50), 5 aggregates | 1.0 ms | 21.6 ms | 22× |
| three-predicate filter | 1.1 ms | 13.0 ms | 12× |
| join users (1M), group by segment | 10.5 ms | 69.6 ms | 6.6× |
| group by user (1M groups) | 56 ms | 219 ms | 3.9× |
| sort 200k rows | 9.5 ms | 17.9 ms | 1.9× |

DuckDB still wins or ties: `COUNT(DISTINCT)` over 4M sessions (0.8×), window `top 3 per region` (1.1×, windows run on the CPU), and materializing 30 columns of a 1% filter (1.6×).

### Per-query kernels

The `WHERE` clause is compiled to GLSL for exactly that query shape (shaderc loaded at run time), instead of being interpreted as bytecode. Constants stay in buffers, so queries that differ only in literals share a kernel. On a 3M-row table this is 1.4-7× faster than the interpreter across 29 filter shapes, and an expression that the interpreter cannot run at all (stack depth 12 `OR` chain) drops from 749 ms to 0.9 ms.

To reproduce these numbers, see [Testing](#testing) and [Reproducing the paper](#reproducing-the-paper).

## How a query runs

```
  SQL text
     |
     v
  +--------------------+
  | Parser             |  recursive descent, AST, positioned errors
  +--------------------+
     |
     v
  +--------------------+
  | IR lowering        |
  +--------------------+
     |
     v
  +--------------------+
  | Planner            |  plan tree
  +--------------------+
     |
     v
  +--------------------+
  | Optimizer          |  column stats + calibrated cost model
  +--------------------+
     |
     v
  +--------------------+      +------------------------------+
  | Query executor     |<-----| Columnar storage             |
  | bytecode / GLSL    |      | zonemaps, dictionaries,      |
  +--------------------+      | indexes, disk streaming      |
     |                        +------------------------------+
     v
  +--------------------+
  | Vulkan backend     |  compute shaders on the GPU
  +--------------------+
     |
     v
  Result rows --> CLI / REPL, or Postgres wire server
```

1. **Storage** (`src/cql`): one file per column, memory-mapped, with per-8192-row zonemaps (min/max, used to skip chunks), dictionary encoding for low-cardinality strings, NULL tracking, constraints and single-column indexes. Columns larger than a threshold stream from disk, and tables larger than GPU memory are processed in chunks.
2. **Parse and lower** (`src/ir_gen`): a hand written parser produces an AST with line/column/caret syntax errors, then lowers it to an IR.
3. **Plan and optimize** (`src/planner`, `src/optimizer`): the IR becomes a `Limit(Sort(Project(Having(Aggregate(Filter(Join)))))))` tree. A cost-based pass (per-column statistics, a cost model calibrated on the local machine) pushes predicates down, inlines CTEs and derived tables, reorders inner joins, picks CPU/GPU/index strategies per operator and sizes buffers. Every rule can be switched off in `settings.cfg`.
4. **Execute** (`src/query_exec`, `src/gpu`): filters are turned into per-query GLSL kernels (or a stack-bytecode interpreter as a fallback), then run as Vulkan compute shaders for scan+filter, hash join, bitonic sort, and hash group-by/aggregate (including HyperLogLog and t-digest sketches for `APPROX_COUNT_DISTINCT` and `APPROX_PERCENTILE`). Fuzzy matching (`SIMILARITY`, `EDIT_DISTANCE`) runs on the GPU as well.

## SQL and features

- DDL/DML: `CREATE DATABASE/TABLE/INDEX`, `ALTER TABLE`, `DROP INDEX`, multi-row `INSERT`, `IMPORT INTO ... FROM 'file.csv'` (streaming), CSV export, `DESCRIBE`.
- Types: `u32`, `u64`, `i32`, `f32`, `f64`, `string8`, `enum`. Constraints: `NOT NULL`, `UNIQUE`, `PRIMARY KEY`, `FOREIGN KEY`, `CHECK`.
- `SELECT`: inner/left joins (GPU hash join, numeric or string keys), `WHERE`/`HAVING` with full boolean precedence, `GROUP BY`, aggregates (`COUNT`, `SUM`, `AVG`, `MIN`, `MAX`, `APPROX_COUNT_DISTINCT`, `APPROX_PERCENTILE`), `ORDER BY`, `LIMIT`/`OFFSET`, CTEs, subqueries, window functions (CPU).
- `EXPLAIN` and `EXPLAIN ANALYZE` (zonemap pruning, dictionary hits, GPU cache hits, per-stage timing, estimated vs actual rows).
- One-shot CLI, interactive REPL, or a server (`--serve` for the native protocol, `--serve-pg` for the PostgreSQL protocol) with matching network clients.

## Project structure

```
compute_ql/
├── build.bat                 build the engine (MSVC or Clang)
├── env_check.bat             checks the machine and says what is missing (called by every script)
├── run.bat / test.bat        launch cql.exe / smoke test on a fresh database
├── build_and_run_tests.bat   build and run every bench_*.c and net_*.c test
├── bench/                    benchmark and paper scripts
│   ├── run_scale_bench.bat       10M-row suite vs DuckDB
│   ├── run_select_scale.bat      10M / 100M / 1B row select suite
│   ├── run_ssb.bat               Star Schema Benchmark vs DuckDB
│   ├── run_gpu_transfer.bat      host to VRAM transfer benchmark
│   ├── run_all_reports.bat       the suites above (except SSB) and the tests in one go
│   ├── run_paper_reports.bat     every report of the paper: checks the machine, then runs paper.py
│   ├── paper.py                  the runner: build, every step at one commit, timeouts, summary
│   ├── paper_steps.py            the experiments of the paper, one named step per call
│   ├── build_paper_exes.bat      builds the engine and every program the paper run calls
│   └── bench_prep.bat, bench_cc.bat   shared setup (compiler choice, shaders, cached sqlite object)
├── settings.cfg              runtime settings (copied next to cql.exe)
├── docs/                     design notes (paper tooling and run output stay out of git)
├── src/
│   ├── main.c                unity entry point (includes every .c)
│   ├── application.c/h       top-level statement dispatch
│   ├── base/                 arenas, strings, threads, logging, command line
│   ├── os/                   OS layer (Win32 core, networking)
│   ├── thread_pool/          worker pool
│   ├── settings/             settings.cfg loader
│   ├── cql/                  columnar storage engine and statistics
│   ├── ir_gen/               SQL tokenizer, parser, AST -> IR
│   ├── planner/              IR -> plan tree
│   ├── optimizer/            cost model, join ordering, rewrites
│   ├── query_exec/           bytecode + GLSL kernel generation, GPU orchestration
│   ├── gpu/
│   │   ├── gpu.h             backend-neutral GPU interface
│   │   └── vulkan/           Vulkan backend and shaders/*.comp
│   ├── server/               native and PostgreSQL-protocol servers
│   ├── client/               one-shot and interactive network clients
│   ├── tests/                correctness + benchmark suites (SQLite/DuckDB), scale/ for 1B rows
│   └── third_party/          Vulkan headers and loader lib, shaderc/glslang headers, stb; SQLite and DuckDB go here (see Requirements)
└── build/                    output (cql.exe, shaders/, bench_reports/, paper_runs/), not in git
```

## Requirements

Windows 10/11 x64. `env_check.bat` checks every item below, loads the Visual Studio environment when your shell does not have it, and prints how to fix what is missing:

```bat
env_check.bat
```

| Requirement | Used for | How to get it |
|---|---|---|
| C compiler: MSVC (VS 2019+ or Build Tools, "Desktop development with C++", includes the Windows SDK) **or** Clang/LLVM 14+ with `lld` | building everything | [Visual Studio](https://visualstudio.microsoft.com/downloads/) / [LLVM](https://releases.llvm.org). Clang is chosen with `set CQL_CLANG=1` (benchmarks) or `build.bat clang`; it still needs the Windows SDK |
| [Vulkan SDK](https://vulkan.lunarg.com/) (`VULKAN_SDK` set; found under `C:\VulkanSDK` if not) | `shaderc_shared.dll` (kernels are compiled from GLSL at run time), `glslc`, `vulkaninfo` | LunarG installer; open a new shell afterwards |
| A Vulkan GPU with `shaderFloat64` and a current driver | running anything | the engine skips GPUs without `shaderFloat64` |
| SQLite amalgamation (`sqlite3.c`, `sqlite3.h`) in `src/third_party/sqlite/` | tests and benchmarks (reference engine) | [sqlite.org/download](https://sqlite.org/download.html), version 3.53.4 was used |
| DuckDB C library (`duckdb.h`, `duckdb.lib`, `duckdb.dll`) in `src/third_party/duckdb/` | tests and benchmarks (reference engine) | `libduckdb-windows-amd64.zip` from the [DuckDB releases](https://github.com/duckdb/duckdb/releases), version 1.5.5 was used |
| Python 3.8+ | the paper benchmark run (`bench\run_paper_reports.bat`), standard library only | [python.org](https://www.python.org/downloads/) |
| 32 GB RAM, about 50 GB free disk | the 1B-row runs (15 GB for the engine alone, more with DuckDB) | smaller machines: see [Testing](#testing) |

The Vulkan headers and `vulkan-1.lib` are vendored in `src/third_party/vulkan`. SQLite and DuckDB are not bundled and are ignored by git.

The scripts are batch files (the paper runner is Python, started by a batch file) meant to be run from `cmd` or PowerShell; they change into the repository root first, so the working directory does not matter. In PowerShell (and in shells started by some editors) a script in the current folder must be called as `.\build.bat`.

## Building

```bat
build.bat            :: MSVC, release (default)
build.bat clang      :: Clang + lld, release
build.bat debug      :: MSVC, debug
build.bat clang debug
```

No developer prompt is needed: if the shell has no compiler environment, the script finds Visual Studio with `vswhere` and loads it. The output is `build\cql.exe`, `build\settings.cfg`, `build\shaders\*.comp` and `build\shaderc_shared.dll`.

## Running

Run from `build\` (shaders and settings are found relative to the exe).

```bat
cd build

:: one-shot query
cql.exe --query="CREATE DATABASE shop; USE shop; CREATE TABLE products (id u32, price f64, name string8); INSERT INTO products (id, price, name) VALUES (1, 9.99, 'widget'), (2, 19.99, 'gadget'), (3, 4.50, 'gizmo');"
cql.exe --query="USE shop; SELECT id, name, price FROM products WHERE price > 5.00;"

:: interactive REPL (no --query)
cql.exe

:: load a CSV
cql.exe --query="USE shop; IMPORT INTO products FROM 'products.csv';"

:: see what the engine did
cql.exe --query="USE shop; EXPLAIN ANALYZE SELECT name FROM products WHERE price > 5.00;"

:: server, then a client
cql.exe --serve=5433
cql.exe --connect=127.0.0.1:5433 --query="USE shop; SELECT * FROM products;"

:: PostgreSQL protocol, usable from psql and Postgres drivers
cql.exe --serve-pg=5432
```

Other flags: `--gpu=vulkan`, `--settings=<path>`, `--log-level=error|warn|info|verbose`. Databases are stored in `build\cql_data\<name>`.

## Testing

Run these from the repository root, in this order. Each script runs the environment check first and stops with a list of what is missing.

**1. Smoke test** (a few seconds, needs only `build.bat`). Creates a fresh database, inserts three rows and checks the rows of a filtered `SELECT`:

```bat
build.bat
test.bat
```

**2. Correctness suites.** Builds the engine and every `src\tests\bench_*.c` and `net_*.c` program, runs them all and lists the ones that exited non-zero. The correctness suites compare results with SQLite or DuckDB and write a report only with rows for what failed (an empty section means it passed):

```bat
build_and_run_tests.bat
```

Reports: `build\bench_reports\*.md`. The first run compiles SQLite once (cached as `build\sqlite3.obj`); use `set CQL_CLANG=1` first to build with Clang instead of MSVC.

**3. Benchmarks against DuckDB.** Each builds its program and runs it. Extra arguments pass through to the program:

```bat
bench\run_scale_bench.bat                       :: 10M-row, 30-column suite (37 queries), --no_duckdb, --only=<label>
bench\run_select_scale.bat                      :: 10M, 100M and 1B rows, one process per size; --rows=N runs a single size
bench\run_ssb.bat --sf=1                        :: Star Schema Benchmark; bench\run_ssb.bat build only compiles
bench\run_gpu_transfer.bat                      :: host to VRAM transfer rates
bench\run_all_reports.bat                       :: everything above (except bench\run_ssb.bat), prints which steps failed at the end
```

Reports: `build\bench_reports\` (`xlarge_report.md`, `select_scale_<rows>_report.md`, `gpu_transfer_report.txt`).

The 1B-row run needs about 15 GB of RAM for ComputeQL alone, and more when DuckDB loads its own copy. On a smaller machine run `bench\run_select_scale.bat --duckdb_max_rows=100000000` (skips DuckDB at 1B) or `--rows=100000000`.

**Troubleshooting**

| Message | Fix |
|---|---|
| `Visual Studio C++ tools not found` | install the "Desktop development with C++" workload |
| `the Windows SDK is not in the include path` | add a Windows 10/11 SDK in the Visual Studio installer |
| `Vulkan SDK not found` / `shaderc_shared.dll is missing` | install the Vulkan SDK, open a new shell |
| `no Vulkan device reports shaderFloat64` | update the GPU driver or use a GPU that supports it |
| `sqlite3.c ... not found`, `duckdb.lib ... not found` | place the files as in [Requirements](#requirements) |
| `'xyz.bat' is not recognized` | call it as `.\xyz.bat`; the shell does not search the current folder |

## Reproducing the paper

One command produces every report the paper takes its numbers from. It needs Python 3.8 or newer (standard library only):

```bat
bench\run_paper_reports.bat
```

It checks the machine (same checks as `env_check.bat`), builds the engine and every benchmark program once with `bench\build_paper_exes.bat`, and runs each experiment of `bench\paper_steps.py` as a named step (default, scaling, router, interleaved, sweep, library comparison, specialized modules, 1B rows with each engine in its own process, failure injection and others), then the transfer and pipeline-creation benchmarks. It only produces the logs and reports; turning them into tables or a document is left to your own tooling.

```bat
bench\run_paper_reports.bat check                         :: only check the machine
bench\run_paper_reports.bat --dry-run                      :: check, then list the steps without running them
bench\run_paper_reports.bat --list                         :: the steps and what each measures
bench\run_paper_reports.bat --only spinwarm treeshort      :: run named steps only (after the build), comma or space separated
bench\run_paper_reports.bat --skip-build                   :: reuse the executables in build\ (must be from this commit)
```

- **Time and machine.** A full run takes more than a day. The timings are only meaningful on an otherwise idle machine, so the run refuses to start when the CPU or GPU is busy (measured with `typeperf`; `--skip-idle-check` overrides, and the timings are then not usable). Do not use the machine, edit, build or pull in the checkout while it runs.
- **Same commit.** Every step runs at the commit printed at the start, the run stops if the commit or a tracked file changes, and the commit of every step is written to `build\paper_runs\commits.txt`. Commit your changes before starting (`--allow-dirty` overrides). Without git the run is labelled `nogit`.
- **Output.** `build\paper_runs\<step>\` holds the logs of each step, `build\paper_runs\runner_summary.txt` the exit code and time of each step, `build\runner_<n>\` the runner's own logs (`<n>` counts runs). An earlier `build\paper_runs` is moved to `build\paper_runs_before_<n>` first. A step that runs longer than 12 hours is killed (`--step-timeout-hours N` changes it). A failed step is recorded and the run goes on; the exit code is non-zero when any step failed. The step list is in `bench\paper_steps.py`, the runner in `bench\paper.py`.
- **Cold runs and driver caches.** Cold-start steps delete the engine's shader and pipeline caches and switch off the driver's own pipeline cache with the AMD variable `AMD_VK_USE_PIPELINE_CACHE=0`. On another driver set its equivalent first (for example `MESA_SHADER_CACHE_DISABLE=true` for Mesa), and see the header of `bench\paper_steps.py`.
- **Smaller machines.** Steps at 1B rows need the RAM given above. `python bench\paper_steps.py <step> no1b` skips them when a step is run directly, and `--only` selects the other steps.

A single step can also be run directly, for example `python bench\paper_steps.py spinwarm` after `bench\build_paper_exes.bat` (options `clear` and `no1b`, `--list` shows the steps, `--trace` prints the runs without making them). Its output goes to `build\paper_runs`, like a full run's.

## Limitations

- **Small queries.** A GPU dispatch has fixed submit/wait cost; for small tables SQLite or DuckDB will be faster. Tuning targets 10M+ rows.
- **No durability story.** No transactions, WAL, crash recovery, concurrent writers, or authentication.
- **SQL coverage.** No recursive CTEs or `UNION`/`INTERSECT`/`EXCEPT`; window functions run on the CPU; the optimizer reorders only the inner joins before the first `LEFT JOIN` and does not search whole plan alternatives.
- **Platform.** Windows only, and needs a working Vulkan driver.
- **Hardware coverage.** All numbers come from a single GPU (RX 6700 XT).

## Future work

- **More GPUs.** Run the full correctness and benchmark suites on NVIDIA and Intel hardware, integrated GPUs, and other AMD generations; calibrate the optimizer cost model per device and check driver differences (subgroup sizes, `shaderFloat64` performance, buffer limits).
- **Multi-GPU support**: partition tables across devices, with a merge step for aggregates and sorts.
- **Linux and macOS** (Vulkan and MoltenVK), which also means finishing the OS layer outside Win32.
- **Other GPU backends** (CUDA, HIP/ROCm, DirectX 12 compute) behind the existing backend interface.
- **Users and access control**: authentication for network connections, `GRANT`/`REVOKE`.
- **Transactions, WAL and recovery.**
- **Wider SQL**: recursive CTEs, set operations, GPU window functions, a GPU projection kernel for `SELECT` output.
- **Benchmarks against more engines** (ClickHouse, PostgreSQL) and standard suites such as TPC-H and ClickBench.
- **Additional query languages** on the same execution engine.
