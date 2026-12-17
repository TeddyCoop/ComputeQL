"""One step of the paper benchmarks, run from the repo root:

    python bench/paper_steps.py <step> [clear] [no1b]
    python bench/paper_steps.py --list
    python bench/paper_steps.py --trace <step> [clear] [no1b]     prints the runs instead of making them

    no step or "default"  correctness, suites, workloads, compressed DuckDB, ablations, filled caches, compile cost, router
    clear                 deletes the engine's shader and pipeline caches first
    no1b                  skips every run at 1B rows
    PAPER_BUILD           set to run the exes of another folder than build, for example PAPER_BUILD=build\\b1

Every run that measures a cold execution starts with the engine's caches deleted and with the graphics driver's own
pipeline cache switched off (AMD_VK_USE_PIPELINE_CACHE=0, the switch of the AMD driver; another driver has its own,
for example MESA_SHADER_CACHE_DISABLE=true for Mesa). Logs and reports go to <build>\\paper_runs\\<folder>\\<name>.
bench\\run_paper_reports.bat runs all steps and is what the paper's numbers come from.
"""

import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

PQC = 'bench_perquery_compile.exe'
XL = 'bench_query_xlarge.exe'
SS = 'bench_select_scale.exe'
R_PQC = r'bench_reports\perquery_compile_report.md'
R_XL = r'bench_reports\xlarge_report.md'
R_PQ = r'bench_reports\perquery_report.md'
QDC = 'QE_SPIRV_DISK_CACHE:0'
INFO = 'GPU_VULKAN_SHADER_INFO:1'
CACHED = 'GPU_VULKAN_MAX_CACHED_KERNELS:64'

# the three configurations of the ablation: generation off with library kernels, generation off with the interpreter, storage features off
LIB = 'QE_PERQUERY_KERNELS:0,GPU_VULKAN_MAX_CACHED_KERNELS:64'
INTERP = 'QE_PERQUERY_KERNELS:0,QE_SCAN_SIMPLE_KERNEL:0,GPU_VULKAN_MAX_CACHED_KERNELS:64'
NOSTORE = 'QE_ENCODE:0,QE_ENCODE_SEQUENCE:0,QE_ZONEMAP:0'
# the router: the first execution of a conjunction of plain comparisons runs on the precompiled path, the kernel is generated on the second
ROUTE = 'QE_ROUTE_CONJUNCTIONS:1,GPU_VULKAN_MAX_CACHED_KERNELS:64'

SEED = os.environ.get('SEED', '1794614196')


def r_scale(rows):
    return rf'bench_reports\select_scale_{rows}_report.md'


class Ctx:
    def __init__(self, root, build, trace, run_1b):
        self.root = root
        self.build = build
        self.trace = trace
        self.run_1b = run_1b
        self.out = build / 'paper_runs'
        self.tests_dir = str(root / 'src' / 'tests')
        self.clear_caches = True
        self.driver_cache = False
        self.failed = []
        self.rc = 0

    def clear(self):
        if self.trace:
            print('CLEAR')
            return
        for rel in ('shaders/cache', 'build/shaders/cache'):
            shutil.rmtree(rel, ignore_errors=True)
        for rel in ('shaders/pipeline_cache.bin', 'build/shaders/pipeline_cache.bin'):
            if os.path.exists(rel):
                os.remove(rel)

    def tokens(self, command):
        return [t.replace('@T@', self.tests_dir) for t in command.split()]

    def run(self, folder, name, report, command):
        cmd = self.tokens(command)
        if self.trace:
            if self.clear_caches:
                self.clear()
            print(f'RUN|{folder}|{name}|{report}|clear={int(self.clear_caches)}|drv={int(self.driver_cache)}|{" ".join(cmd)}')
            return
        print(f'=== {folder}\\{name}', flush=True)
        outdir = self.out / folder
        outdir.mkdir(parents=True, exist_ok=True)
        if report != 'x' and os.path.exists(report):
            os.remove(report)
        env = os.environ.copy()
        env.pop('AMD_VK_USE_PIPELINE_CACHE', None)
        if self.clear_caches:
            self.clear()
            if not self.driver_cache:
                env['AMD_VK_USE_PIPELINE_CACHE'] = '0'
        with open(outdir / f'{name}.log', 'wb') as log:
            try:
                self.rc = subprocess.run([str(self.build / cmd[0])] + cmd[1:], stdout=log, stderr=subprocess.STDOUT, cwd=self.build, env=env).returncode
            except OSError as error:
                log.write(f'could not start {cmd[0]}: {error}\n'.encode())
                self.rc = 1
        if self.rc != 0:
            print(f'    failed with exit code {self.rc}', flush=True)
            self.failed.append(f'[{folder}\\{name}]')
        if report != 'x' and os.path.exists(report):
            shutil.copyfile(report, outdir / f'{name}.md')

    def samples(self, folder, name):
        if self.trace:
            print(f'SAMPLES|{folder}|{name}')
            return
        if os.path.exists(r'bench_reports\perquery_samples.csv'):
            shutil.copyfile(r'bench_reports\perquery_samples.csv', self.out / folder / f'{name}.csv')


# the correctness tests compare each generated kernel with the reference path (row counts and checksums inside the tests), no empty caches needed
def correctness(c):
    c.clear_caches = False
    big = 'GPU_MAX_BUFFER_SIZE:4000000'
    runs = [
        ('perquery_default', R_PQ, 'bench_query_perquery.exe --rows=3000000'),
        ('perquery_streamed', R_PQ, f'bench_query_perquery.exe --rows=3000000 --setting={big}'),
        ('perquery_narrow', R_PQ, f'bench_query_perquery.exe --rows=3000000 --narrow --setting={big}'),
        ('perquery_20m', R_PQ, 'bench_query_perquery.exe --rows=20000000'),
        ('perquery_edge_default', r'bench_reports\perquery_edge_report.md', 'bench_query_perquery.exe --edge --rows=3000000'),
        ('perquery_edge_streamed', r'bench_reports\perquery_edge_report.md', f'bench_query_perquery.exe --edge --rows=3000000 --setting={big}'),
        ('perquery_edge_narrow', r'bench_reports\perquery_edge_report.md', f'bench_query_perquery.exe --edge --rows=3000000 --narrow --setting={big}'),
        ('fused_3m', r'bench_reports\fused_report.md', 'bench_query_fused.exe --rows=3000000'),
        ('fused_20m', r'bench_reports\fused_report.md', 'bench_query_fused.exe --rows=20000000'),
        ('fused_narrow_3m', r'bench_reports\fused_report.md', 'bench_query_fused.exe --rows=3000000 --narrow'),
        ('fused_narrow_20m', r'bench_reports\fused_report.md', 'bench_query_fused.exe --rows=20000000 --narrow'),
        ('sort_3m', 'x', 'bench_query_sort.exe --rows=3000000'),
        ('sort_20m', 'x', 'bench_query_sort.exe --rows=20000000'),
        ('window_rank_200k', 'x', 'bench_query_window_rank.exe --rows=200000'),
        ('window_rank_5m', 'x', 'bench_query_window_rank.exe --rows=5000000'),
        ('join_gen_3m', 'x', 'bench_query_join_gen.exe --rows=3000000'),
        ('join_gen_20m', 'x', 'bench_query_join_gen.exe --rows=20000000'),
        ('join_gen_small_buffers', 'x', 'bench_query_join_gen.exe --rows=20000000 --small-buffers'),
        ('hash_group_3m', 'x', 'bench_query_hash_group.exe --rows=3000000'),
        ('having_3m', 'x', 'bench_query_having.exe --rows=3000000'),
        ('member_reduce_3m', 'x', 'bench_query_member_reduce.exe --rows=3000000'),
        ('compact_3m', 'x', 'bench_query_compact.exe --rows=3000000'),
        ('null_keys', r'bench_reports\null_keys_report.md', 'bench_query_null_keys.exe'),
    ]
    for name, report, command in runs:
        c.run('correctness', name, report, command)
    c.clear_caches = True


# the other test programs, a failing one is a regression to look at
def suites(c):
    c.clear_caches = False
    for t in 'small large string_cmp string_null fuzzy_search window cte subquery wide_int agg_typing agg_resident approx_agg join_scaling optimizer'.split():
        if (c.build / f'bench_query_{t}.exe').exists():
            c.run('suites', t, 'x', f'bench_query_{t}.exe')
        else:
            c.run('suites', t, 'x', f'bench_{t}.exe')
    for name, exe in [('explain_analyze', 'bench_explain_analyze.exe'), ('alloc_fault', 'bench_alloc_fault.exe'),
                      ('typed_interp', 'bench_typed_interp.exe'), ('chunked_hash', 'bench_query_chunked_hash.exe')]:
        c.run('suites', name, 'x', exe)
    c.clear_caches = True


# the 37 query workload (5 runs), the scale test at 10M and 100M rows (3 runs each) and at 1B rows (2 runs), all against duckdb
def workloads(c):
    for i in range(1, 6):
        c.run('xlarge', f'run_{i}', R_XL, f'{XL} --no_sqlite --samples')
    for n in (10000000, 100000000):
        for i in range(1, 4):
            c.run('scale', f'{n}_{i}', r_scale(n), f'{SS} --rows={n} --samples --no_bandwidth')
    if c.run_1b:
        for i in range(1, 3):
            c.run('scale', f'1000000000_{i}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples')


# only the runs at 1B rows: the workload and the two ablation passes that have them
def billion(c):
    for i in range(1, 3):
        c.run('scale', f'1000000000_{i}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples')
    for i in range(1, 3):
        c.run('ablation\\lib', f'scale_1000000000_{i}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples --setting={LIB}')
    for i in range(1, 3):
        c.run('ablation\\nostore', f'scale_1000000000_{i}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples --setting={NOSTORE}')


# the same workloads with duckdb's tables compressed (no 1B rows)
def compressed(c):
    procs = os.environ.get('NUMBER_OF_PROCESSORS', str(os.cpu_count()))
    for i in range(1, 6):
        c.run('xlarge_tuned', f'run_{i}', R_XL, f'{XL} --no_sqlite --samples --duckdb_checkpoint --duckdb_threads={procs}')
    for n in (10000000, 100000000):
        for i in range(1, 4):
            c.run('scale_tuned', f'{n}_{i}', r_scale(n), f'{SS} --rows={n} --samples --no_bandwidth --duckdb_checkpoint --duckdb_narrow_only --duckdb_threads={procs}')


# ablate <name> <settings> <1 to also run 1B rows>: the same workloads with one configuration of settings, without the 1B rows for the interpreter
def ablate(c, name, settings, with_1b):
    for i in range(1, 6):
        c.run(f'ablation\\{name}', f'xlarge_{i}', R_XL, f'{XL} --no_sqlite --samples --setting={settings}')
    for n in (10000000, 100000000):
        for i in range(1, 4):
            c.run(f'ablation\\{name}', f'scale_{n}_{i}', r_scale(n), f'{SS} --rows={n} --samples --no_bandwidth --setting={settings}')
    if with_1b and c.run_1b:
        for i in range(1, 3):
            c.run(f'ablation\\{name}', f'scale_1000000000_{i}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples --setting={settings}')


# filled <name> <settings>: cold first execution with the engine's caches filled by an earlier process, the caches are deleted once, then six processes keep them
def filled(c, name, settings):
    c.clear()
    c.clear_caches = False
    for i in ('fill', 1, 2, 3, 4, 5):
        c.run(f'cold_filled\\{name}', f'xlarge_{i}', R_XL, f'{XL} --no_sqlite --samples --setting={settings}')
    c.clear_caches = True


def icfg(name):
    return {'lib': LIB, 'interp': INTERP, 'nostore': NOSTORE}.get(name, CACHED)


def irun(c, folder, cfg, name, report, command):
    c.run(f'{folder}\\{cfg}', name, report, f'{command} --setting={icfg(cfg)}')


def iround(c, rnd, cfgs):
    for cfg in cfgs:
        irun(c, 'interleaved', cfg, f'xlarge_{rnd}', R_XL, f'{XL} --no_sqlite --samples')
        for n in (10000000, 100000000):
            irun(c, 'interleaved', cfg, f'scale_{n}_{rnd}', r_scale(n), f'{SS} --rows={n} --samples --no_bandwidth')


# the four configurations in one queue, five rounds, the order rotated each round so that no configuration always runs first or last,
# then, when 1B rows are on, five rounds of the 1B row scale test on default, library kernels and storage features off
def interleaved(c):
    iround(c, 1, 'default lib interp nostore'.split())
    iround(c, 2, 'lib interp nostore default'.split())
    iround(c, 3, 'interp nostore default lib'.split())
    iround(c, 4, 'nostore default lib interp'.split())
    iround(c, 5, 'nostore interp lib default'.split())
    if c.run_1b:
        for r in range(1, 6):
            for cfg in ('default', 'lib', 'nostore'):
                irun(c, 'interleaved1b', cfg, f'scale_1000000000_{r}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples')


# the row-number filter, SELECT COUNT(*) WHERE id > 1000 AND id <= 900000000: the interpreter, the precompiled kernel and the generated kernel on the one query,
# with the generated pipeline's registers and instruction lines, at 10M and 100M rows, three processes each, and the same with the sequence encoding off
def profile(c):
    for n in (10000000, 100000000):
        for i in range(1, 4):
            c.run('profile', f'idrange_{n}_{i}', R_PQC, f'{PQC} --rows={n} --idrange --seed={SEED} --setting={QDC},{INFO}')
            c.run('profile', f'idrange_noseq_{n}_{i}', R_PQC, f'{PQC} --rows={n} --idrange --seed={SEED} --setting={QDC},{INFO},QE_ENCODE_SEQUENCE:0')


# selectivity sweep of fixed numeric shapes and string and dictionary shapes, each as SELECT COUNT(*): interpreter, precompiled and generated steady times
def sweep(c):
    for n in (10000000, 50000000):
        for i in range(1, 4):
            c.run('sweep', f'sweep_{n}_{i}', R_PQC, f'{PQC} --rows={n} --sweep --seed={SEED} --setting={QDC},{INFO}')


# new shapes against library kernels, three processes of each state, 40 shapes at 20M rows
def libnew(c):
    for i in range(1, 4):
        c.run('libnew', f'gen_empty_{i}', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED} --setting={QDC}')
        c.run('libnew', f'lib_empty_{i}', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED} --lib --setting={QDC}')
    c.clear()
    c.clear_caches = False
    c.run('libnew', 'gen_fill', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED}')
    for i in range(1, 4):
        c.run('libnew', f'gen_filled_{i}', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED}')
    c.clear()
    c.run('libnew', 'lib_fill', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED} --lib')
    for i in range(1, 4):
        c.run('libnew', f'lib_filled_{i}', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED} --lib')
    c.clear_caches = True


# the cold cost of one process itemized by probe (shaderc, pipeline creation, the rest) at each size with empty caches, then at 20M rows with the caches filled by the process before
def coldcost(c):
    for n in (5000000, 20000000, 100000000):
        for i in range(1, 4):
            c.run('coldcost', f'empty_{n}_{i}', R_PQC, f'{PQC} --rows={n} --cold --seed={SEED} --setting={QDC}')
    c.clear()
    c.clear_caches = False
    c.driver_cache = True
    c.run('coldcost', 'filled_fill', R_PQC, f'{PQC} --rows=20000000 --cold --seed={SEED}')
    for i in range(1, 4):
        c.run('coldcost', f'filled_{i}', R_PQC, f'{PQC} --rows=20000000 --cold --seed={SEED}')
    c.clear_caches = True
    c.driver_cache = False


# the sweep with a throwaway query first (does the first literal carry a first-query effect), and at other table sizes
def sweepmore(c):
    for n in (10000000, 50000000):
        for i in range(1, 4):
            c.run('sweep_warm', f'warm_{n}_{i}', R_PQC, f'{PQC} --rows={n} --sweep --warmup --seed={SEED} --setting={QDC},{INFO}')
    for n in (1000000, 5000000, 20000000):
        for i in range(1, 4):
            c.run('sweep_rows', f'rows_{n}_{i}', R_PQC, f'{PQC} --rows={n} --sweep --warmup --seed={SEED} --setting={QDC},{INFO}')


def libsize(c, n):
    c.clear_caches = True
    for i in range(1, 4):
        c.run(f'libnew_{n}', f'gen_empty_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --setting={QDC}')
        c.run(f'libnew_{n}', f'lib_empty_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib --setting={QDC}')
    c.clear()
    c.clear_caches = False
    c.driver_cache = True
    c.run(f'libnew_{n}', 'gen_fill', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED}')
    for i in range(1, 4):
        c.run(f'libnew_{n}', f'gen_filled_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED}')
    c.clear()
    c.run(f'libnew_{n}', 'lib_fill', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib')
    for i in range(1, 4):
        c.run(f'libnew_{n}', f'lib_filled_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib')
    c.clear_caches = True
    c.driver_cache = False


# new shapes against library kernels at other table sizes, the layout of libnew
def libmore(c):
    for n in (5000000, 100000000):
        libsize(c, n)


# the steady and cold cost of the numeric conjunctions with the fused count off: generated scan, fixed widths in the source, specialization constants
def specialize(c):
    off = 'QE_FUSE_AGGREGATE:0'
    for n in (20000000, 100000000):
        for i in range(1, 4):
            sw = f'{PQC} --rows={n} --sweep --warmup --seed={SEED} --setting={QDC}'
            c.run('spec', f'sw_default_{n}_{i}', R_PQC, f'{sw},{INFO}')
            c.run('spec2', f'sw_default_{n}_{i}', R_PQC, f'{sw},{off},{INFO}')
            c.run('spec2', f'sw_fixed_{n}_{i}', R_PQC, f'{sw},{off},QE_GEN_FIXED_WIDTH:1,{INFO}')
            c.run('spec2', f'sw_spec_{n}_{i}', R_PQC, f'{sw},{off},QE_SCAN_SPEC:1,{INFO}')
    for i in range(1, 4):
        cold = f'{PQC} --rows=20000000 --cold --seed={SEED} --setting={QDC},{off}'
        c.run('spec3', f'cold_default_{i}', R_PQC, cold)
        c.run('spec3', f'cold_spec_{i}', R_PQC, f'{cold},QE_SCAN_SPEC:1')
        sw10 = f'{PQC} --rows=10000000 --sweep --warmup --seed={SEED} --setting={QDC}'
        c.run('gap', f'g_on_{i}', R_PQC, f'{sw10},{INFO}')
        c.run('gap', f'g_off_{i}', R_PQC, f'{sw10},{off},{INFO}')


# the 40 shapes, each measured a second time after the last shape (--resteady) with every kernel built, at 5M, 20M and 100M rows
def steadyagain(c):
    for n in (5000000, 20000000, 100000000):
        for i in range(1, 4):
            c.run('steady', f'again_{n}_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --resteady --setting={QDC}')


# new shapes against library kernels as in libmore, with every column read once before the first shape (--touch)
def libtouch(c):
    for n in (5000000, 20000000, 100000000):
        for i in range(1, 4):
            c.run(f'libtouch_{n}', f'lib_empty_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib --touch --setting={QDC}')
    for n in (5000000, 20000000, 100000000):
        c.run(f'libtouch_{n}', 'lib_fill', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib --touch')
        for i in range(1, 4):
            c.run(f'libtouch_{n}', f'lib_filled_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib --touch')


# the one billion row scale test with each engine in a process of its own, so neither holds the other's copy of the table in memory
def duckdbsep(c):
    for i in range(1, 3):
        c.run('sep1b', f'cql_{i}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples --no_duckdb')
        c.run('sep1b', f'duckdb_{i}', r_scale(1000000000), f'{SS} --rows=1000000000 --samples --no_bandwidth --duckdb_only')


def spinlibsize(c, n):
    c.clear_caches = True
    for i in range(1, 4):
        c.run(f'spin_lib_{n}', f'gen_empty_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --spinwarm --setting={QDC}')
        c.run(f'spin_lib_{n}', f'lib_empty_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib --touch --spinwarm --setting={QDC}')
    c.clear()
    c.clear_caches = False
    c.driver_cache = True
    c.run(f'spin_lib_{n}', 'gen_fill', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --spinwarm')
    for i in range(1, 4):
        c.run(f'spin_lib_{n}', f'gen_filled_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --spinwarm')
        c.run(f'spin_lib_{n}', f'lib_filled_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --lib --touch --spinwarm')
    c.clear_caches = True
    c.driver_cache = False


# the steady measurements again with a 300 ms busy warm-up before the timed runs of every steady time (--spinwarm)
def spinwarm(c):
    for n in (5000000, 20000000, 100000000):
        for i in range(1, 4):
            c.run('spin', f'again_{n}_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --resteady --spinwarm --setting={QDC}')
    for n in (20000000, 100000000):
        for i in range(1, 4):
            sw = f'{PQC} --rows={n} --sweep --warmup --spinwarm --seed={SEED} --setting={QDC}'
            idr = f'{PQC} --rows={n} --idrange --spinwarm --seed={SEED} --setting={QDC}'
            c.run('spin', f'sw_gen_{n}_{i}', R_PQC, sw)
            c.run('spin', f'sw_spec_{n}_{i}', R_PQC, f'{sw},QE_FUSE_COUNT_SPEC:1')
            c.run('spin', f'id_gen_{n}_{i}', R_PQC, idr)
            c.run('spin', f'id_spec_{n}_{i}', R_PQC, f'{idr},QE_FUSE_COUNT_SPEC:1')
    for n in (5000000, 20000000, 100000000):
        spinlibsize(c, n)


# the fusion off, fixed width and scan specialization runs of the sweep and the row-number range, and the single comparison at 10M, with the busy warm-up
def spinspec(c):
    off = 'QE_FUSE_AGGREGATE:0'
    for n in (20000000, 100000000):
        for i in range(1, 4):
            sw = f'{PQC} --rows={n} --sweep --warmup --spinwarm --seed={SEED} --setting={QDC}'
            idr = f'{PQC} --rows={n} --idrange --spinwarm --seed={SEED} --setting={QDC}'
            c.run('spin2', f'sw_off_{n}_{i}', R_PQC, f'{sw},{off},{INFO}')
            c.run('spin2', f'id_off_{n}_{i}', R_PQC, f'{idr},{off}')
            c.run('spin2', f'sw_fixed_{n}_{i}', R_PQC, f'{sw},{off},QE_GEN_FIXED_WIDTH:1,{INFO}')
            c.run('spin2', f'id_fixed_{n}_{i}', R_PQC, f'{idr},{off},QE_GEN_FIXED_WIDTH:1')
            c.run('spin2', f'sw_scan_{n}_{i}', R_PQC, f'{sw},{off},QE_SCAN_SPEC:1,{INFO}')
            c.run('spin2', f'id_scan_{n}_{i}', R_PQC, f'{idr},{off},QE_SCAN_SPEC:1')
    for i in range(1, 4):
        sw10 = f'{PQC} --rows=10000000 --sweep --warmup --spinwarm --seed={SEED} --setting={QDC}'
        c.run('spin2', f'g_on_{i}', R_PQC, f'{sw10},{INFO}')
        c.run('spin2', f'g_off_{i}', R_PQC, f'{sw10},{off},{INFO}')


# the other selectivities, skewed and clustered data and other select lists with the busy warm-up
def spinshapes(c):
    base = f'{PQC} --rows=20000000 --shapes=40 --seed={SEED}'
    tail = f'--spinwarm --setting={QDC}'
    for f in ('0.001', '0.01', '0.1'):
        for i in range(1, 4):
            c.run('spin_frac', f'f{f}_{i}', R_PQC, f'{base} --fraction={f} {tail}')
    for name, flag in [('skew3', '--skew=3'), ('cluster', '--cluster'), ('sum', '--select=SUM(e)'),
                       ('wide', '--select=id,a,e'), ('minmax', '--select=MIN(a),MAX(e),SUM(d)')]:
        for i in range(1, 4):
            c.run('spin_data', f'{name}_{i}', R_PQC, f'{base} {flag} {tail}')


# the specialized module variants: the 40 shapes at three sizes and the sweep, with the busy warm-up
def tree_variant(c, folder, variant, sweep_too):
    for n in (5000000, 20000000, 100000000):
        for i in range(1, 4):
            c.run(folder, f'shapes_{n}_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --treespec{variant} --spinwarm --setting={QDC}')
    if sweep_too:
        for i in range(1, 4):
            c.run(folder, f'sweep_20000000_{i}', R_PQC, f'{PQC} --rows=20000000 --sweep --warmup --treespec{variant} --spinwarm --seed={SEED} --setting={QDC}')


# the specialized module on the layout of scan_simple, 8 rows per thread
def treerows8(c):
    tree_variant(c, 'spin_tree8', ' --specvariant=2', True)


# the same with the early exit of a thread whose rows are all decided (QE_SCAN_FILTER_SPEC:3)
def treerows8x(c):
    tree_variant(c, 'spin_tree8x', ' --specvariant=3', True)


# the same with the hybrid evaluation of conjunctions (QE_SCAN_FILTER_SPEC:4)
def treerows8h(c):
    tree_variant(c, 'spin_tree8h', ' --specvariant=4', True)


# the interpreter with the WHERE clause as specialization constants, the 40 shapes at three sizes and the sweep, with the busy warm-up
def treespec(c):
    tree_variant(c, 'spin_tree', '', True)


# the specialized module with the short circuit of the operators (scan_filter_spec_sc.comp, QE_SCAN_FILTER_SPEC:5)
def treeshort(c):
    tree_variant(c, 'spin_treeshort', ' --specvariant=5', False)


# the modules of variants 1, 5 and 6 built per leaf count against the full modules: the 40 shapes at two sizes and the sweep, whose string shapes check the string modules.
# the driver cache and the SPIR-V cache are off, so every first use pays pipeline creation
def treesmall(c):
    for n in (20000000, 100000000):
        for i in range(1, 4):
            for v in (1, 5, 6):
                for s in (0, 1):
                    c.run('spin_treesmall', f'v{v}_small{s}_{n}_{i}', R_PQC,
                          f'{PQC} --rows={n} --shapes=40 --seed={SEED} --treespec --specvariant={v} --spinwarm --setting={QDC},QE_SCAN_FILTER_SPEC_SMALL:{s}')
    for v in (1, 5, 6):
        c.run('spin_treesmall', f'sweep_v{v}_20000000', R_PQC,
              f'{PQC} --rows=20000000 --sweep --warmup --treespec --specvariant={v} --spinwarm --seed={SEED} --setting={QDC},QE_SCAN_FILTER_SPEC_SMALL:1')


# the 40 shapes with every leaf evaluated in the generated kernels, to test whether the short circuit explains the steady gap of the specialized module
def treegap(c):
    for n in (20000000, 100000000):
        for i in range(1, 4):
            c.run('spin_gap', f'nosc_{n}_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --treespec --spinwarm --setting={QDC},QE_GEN_NO_SHORT_CIRCUIT:1')


# the sweep at five sizes with the busy warm-up, and the specialized module with the SPIR-V and driver caches filled
def spinmore(c):
    for n in (1000000, 5000000, 10000000, 20000000, 50000000):
        for i in range(1, 4):
            c.run('spin3', f'sweep_{n}_{i}', R_PQC, f'{PQC} --rows={n} --sweep --warmup --spinwarm --seed={SEED} --setting={QDC},{INFO}')
    c.clear()
    c.clear_caches = False
    c.driver_cache = True
    c.run('spin_treecache', 'fill', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED} --treespec --spinwarm')
    for i in range(1, 4):
        c.run('spin_treecache', f'filled_{i}', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED} --treespec --spinwarm')
    c.clear_caches = True
    c.driver_cache = False


# COUNT(*) over numeric conjunctions with the generated fused kernel against one precompiled fused count module with specialization constants (QE_FUSE_COUNT_SPEC:1)
def fusedcount(c):
    for n in (20000000, 100000000):
        for i in range(1, 4):
            sw = f'{PQC} --rows={n} --sweep --warmup --seed={SEED} --setting={QDC}'
            idr = f'{PQC} --rows={n} --idrange --seed={SEED} --setting={QDC}'
            c.run('fcs', f'sw_gen_{n}_{i}', R_PQC, f'{sw},{INFO}')
            c.run('fcs', f'sw_spec_{n}_{i}', R_PQC, f'{sw},QE_FUSE_COUNT_SPEC:1,{INFO}')
            c.run('fcs', f'id_gen_{n}_{i}', R_PQC, idr)
            c.run('fcs', f'id_spec_{n}_{i}', R_PQC, f'{idr},QE_FUSE_COUNT_SPEC:1')
    for i in range(1, 4):
        cold = f'{PQC} --rows=20000000 --cold --seed={SEED} --setting={QDC}'
        c.run('fcs', f'cold_gen_{i}', R_PQC, cold)
        c.run('fcs', f'cold_spec_{i}', R_PQC, f'{cold},QE_FUSE_COUNT_SPEC:1')


# the 40 shapes at 20M rows with other selectivities, skewed and clustered data and other select lists, and the row-number filter with generation in four forms.
# the ISA sizes of Table D9 are not made here: they come from amdllpc.exe --gfxip=gfx1031 --auto-layout-desc -filetype=asm on the .spv files of build\shaders\cache
def datashapes(c):
    base = f'{PQC} --rows=20000000 --shapes=40 --seed={SEED}'
    tail = f'--setting={QDC}'
    for f in ('0.001', '0.01', '0.1'):
        for i in range(1, 4):
            c.run('frac', f'f{f}_{i}', R_PQC, f'{base} --fraction={f} {tail}')
    for name, flag in [('skew3', '--skew=3'), ('cluster', '--cluster'), ('sum', '--select=SUM(e)'),
                       ('wide', '--select=id,a,e'), ('minmax', '--select=MIN(a),MAX(e),SUM(d)')]:
        for i in range(1, 4):
            c.run('data', f'{name}_{i}', R_PQC, f'{base} {flag} {tail}')
    for name, extra in [('fused', ''), ('off', ',QE_FUSE_AGGREGATE:0'),
                        ('fixed', ',QE_FUSE_AGGREGATE:0,QE_GEN_FIXED_WIDTH:1'), ('spec', ',QE_FUSE_AGGREGATE:0,QE_SCAN_SPEC:1')]:
        for n in (20000000, 100000000):
            for i in range(1, 4):
                c.run('idr', f'{name}_{n}_{i}', R_PQC, f'{PQC} --rows={n} --idrange --seed={SEED} --setting={QDC}{extra}')


# failures of generation injected into the 40 scan shapes, and forced kernel name collisions with and without the second hash.
# aggregation queries are NOT run with these settings: QE_TEST_FAIL_SHADERC:1 on the 37 queries hung the GPU on "group by user (1M)" and crashed the machine
def failure(c):
    base = f'{PQC} --rows=2000000 --shapes=40 --seed=1 --setting={QDC}'
    for name, extra in [('base', ''), ('shaderc', ',QE_TEST_FAIL_SHADERC:1'), ('pipeline', ',QE_TEST_FAIL_PIPELINE:1'),
                        ('shaderc3', ',QE_TEST_FAIL_SHADERC:3'), ('pipeline3', ',QE_TEST_FAIL_PIPELINE:3'),
                        ('collide_on', ',QE_TEST_KEY_BITS:2')]:
        c.run('failure', name, R_PQC, base + extra)
    # the next run is expected to exit with code 1, wrong counts are the result
    failed_before = list(c.failed)
    c.run('failure', 'collide_off', R_PQC, f'{base},QE_TEST_KEY_BITS:2,QE_COLLISION_CHECK:0')
    c.failed = failed_before
    if c.rc == 0:
        c.failed.append('[failure\\collide_off found no wrong counts]')


# the workloads with one generation switch off at a time, and a default pass beside them, in folders ablation\fam_<name>
def families(c):
    ablate(c, 'fam_default', CACHED, 0)
    for g in 'SORT JOIN GATHER COMPACT HASH_REDUCE HAVING MEMBER_REDUCE'.split():
        ablate(c, f'fam_{g}', f'{CACHED},QE_GENERATE_{g}:0', 0)
    ablate(c, 'fam_FUSE_GROUP_BY', f'{CACHED},QE_FUSE_GROUP_BY:0', 0)
    ablate(c, 'fam_FUSE_AGGREGATE', f'{CACHED},QE_FUSE_AGGREGATE:0', 0)


# the four steps of coldcost, sweepmore, libmore and families in one go
def overnight(c):
    coldcost(c)
    sweepmore(c)
    libmore(c)
    families(c)


# what a new query shape costs: cold (no caches), driver (a new process, the driver's cache warm), then with the engine's disk caches filled by the run before and used
def compile_cost(c):
    shapes = f'{PQC} --rows=20000000 --shapes=40 --seed={SEED}'
    c.run('compile', 'cold', R_PQC, f'{shapes} --setting={QDC}')
    # sizes of the generated source and of the SPIR-V, and the registers and instructions of each pipeline (VK_AMD_shader_info, the driver's cache is off)
    c.run('compile', 'stats', R_PQC, f'{shapes} --setting={QDC},{INFO}')
    # the driver's cache is on, one process builds the shapes into it and the next one reads them
    c.driver_cache = True
    c.run('compile', 'driver_fill', R_PQC, f'{shapes} --setting={QDC}')
    c.run('compile', 'driver', R_PQC, f'{shapes} --setting={QDC}')
    c.run('compile', 'disk_fill', R_PQC, shapes)
    c.clear_caches = False
    c.run('compile', 'disk', R_PQC, shapes)
    c.clear_caches = True
    c.driver_cache = False
    scaling(c)


# the cold new-shape cost of the same 40 shapes at other table sizes, to see whether the cost depends on the number of rows
def scaling(c):
    c.run('compile', 'rows_5m', R_PQC, f'{PQC} --rows=5000000 --shapes=40 --seed={SEED} --setting={QDC}')
    c.run('compile', 'rows_100m', R_PQC, f'{PQC} --rows=100000000 --shapes=40 --seed={SEED} --setting={QDC}')


# the conjunction router: the "cold first run" column of a routed conjunction is its run on the precompiled path, the "second run" column the run that generates.
# the 37-query workload and the scale test at 10M and 100M rows run with the router on
def router(c):
    c.run('router', 'compile_cold', R_PQC, f'{PQC} --rows=20000000 --shapes=40 --seed={SEED} --route --setting={QDC}')
    c.run('router', 'compile_rows_5m', R_PQC, f'{PQC} --rows=5000000 --shapes=40 --seed={SEED} --route --setting={QDC}')
    c.run('router', 'compile_rows_100m', R_PQC, f'{PQC} --rows=100000000 --shapes=40 --seed={SEED} --route --setting={QDC}')
    ablate(c, 'route', ROUTE, 0)
    filled(c, 'route', ROUTE)
    filled(c, 'default', CACHED)


# equivalence runs: every configuration of the file is timed in turn in one process (--interleave), 15 shuffled rounds per query, every sample in a .csv beside the report.
# five processes at 20M and 100M rows. the caches are filled by the first process and kept, the first uses are not what these runs measure
def equiv(c):
    c.clear()
    c.clear_caches = False
    c.driver_cache = True
    for n in (20000000, 100000000):
        for i in range(1, 6):
            c.run('equiv', f'tree_{n}_{i}', R_PQC, f'{PQC} --rows={n} --shapes=40 --seed={SEED} --interleave=@T@\\interleave_tree_all.cfg --rounds=15 --spinwarm')
            c.samples('equiv', f'tree_{n}_{i}')
            c.run('equiv', f'count_{n}_{i}', R_PQC, f'{PQC} --rows={n} --sweep --seed={SEED} --interleave=@T@\\interleave_count.cfg --rounds=15 --spinwarm')
            c.samples('equiv', f'count_{n}_{i}')
    c.clear_caches = True
    c.driver_cache = False


# the cost study, the module comparison and the first use of the variant 6 modules on shapes that can match rows (--satshapes=N shapes per number of comparisons and connective,
# --fraction the selectivity of a leaf). SATFRAC is chosen from the shapes' match counts first. the cost study is the layout of libsize
def satstudy(c):
    sat = {
        'frac': os.environ.get('SATFRAC', '0.2'),
        'n': int(os.environ.get('SATN', '6')),
        'nbig': int(os.environ.get('SATNBIG', '3')),
        'rep': int(os.environ.get('SATREP', '2')),
        'modrep': int(os.environ.get('SATMODREP', '5')),
        'firstrep': int(os.environ.get('SATFIRSTREP', '3')),
    }
    sizes = [int(s) for s in os.environ.get('SATSIZES', '5000000 20000000 100000000').split()]
    modsizes = [int(s) for s in os.environ.get('SATMODSIZES', '20000000 100000000').split()]

    def count(n):
        return sat['nbig'] if n >= 100000000 else sat['n']

    for n in sizes:
        satsize(c, n, sat, count(n))
    # the module comparison as in equiv, the generated kernel against the precompiled path and the tree modules; the full tree modules take seconds to build per shape
    for n in modsizes:
        c.clear_caches = False
        c.driver_cache = True
        c.clear()
        for i in range(1, sat['modrep'] + 1):
            c.run('sat_modules', f'tree_{n}_{i}', R_PQC,
                  f'{PQC} --rows={n} --satshapes={count(n)} --fraction={sat["frac"]} --seed={SEED} --interleave=@T@\\interleave_tree.cfg --rounds=15 --spinwarm')
            c.samples('sat_modules', f'tree_{n}_{i}')
    # the first use of the variant 6 modules, full and one per leaf count, as in treesmall: the driver cache and the SPIR-V cache are off
    c.clear_caches = True
    c.driver_cache = False
    for n in modsizes:
        for i in range(1, sat['firstrep'] + 1):
            for s in (0, 1):
                c.run('sat_first', f'v6_small{s}_{n}_{i}', R_PQC,
                      f'{PQC} --rows={n} --satshapes={count(n)} --fraction={sat["frac"]} --seed={SEED} --treespec --specvariant=6 --spinwarm --setting={QDC},QE_SCAN_FILTER_SPEC_SMALL:{s}')


def satsize(c, n, sat, satcount):
    args = f'--satshapes={satcount} --fraction={sat["frac"]} --seed={SEED}'
    folder = f'sat_{n}'
    c.clear_caches = True
    for i in range(1, sat['rep'] + 1):
        c.run(folder, f'gen_empty_{i}', R_PQC, f'{PQC} --rows={n} {args} --setting={QDC}')
        c.run(folder, f'lib_empty_{i}', R_PQC, f'{PQC} --rows={n} {args} --lib --touch --setting={QDC}')
    c.clear()
    c.clear_caches = False
    c.driver_cache = True
    c.run(folder, 'gen_fill', R_PQC, f'{PQC} --rows={n} {args}')
    for i in range(1, sat['rep'] + 1):
        c.run(folder, f'gen_filled_{i}', R_PQC, f'{PQC} --rows={n} {args}')
    c.clear()
    c.run(folder, 'lib_fill', R_PQC, f'{PQC} --rows={n} {args} --lib --touch')
    for i in range(1, sat['rep'] + 1):
        c.run(folder, f'lib_filled_{i}', R_PQC, f'{PQC} --rows={n} {args} --lib --touch')
    c.clear_caches = True
    c.driver_cache = False


# the cold execution of the scale queries with its time split (statistics, conversion, allocation, host copy, import, copy wait, shaderc, pipeline), three processes at 10M and 100M rows,
# with QE_TIME_COPIES:1, which waits for every copy of a streamed column and so separates it (the query is slower then), and without
def coldsplit(c):
    for n in (10000000, 100000000):
        for i in range(1, 4):
            c.run('coldsplit', f'plain_{n}_{i}', r_scale(n), f'{SS} --rows={n} --samples --no_bandwidth --no_duckdb')
            c.run('coldsplit', f'copies_{n}_{i}', r_scale(n), f'{SS} --rows={n} --samples --no_bandwidth --no_duckdb --setting=QE_TIME_COPIES:1')


# the row-number filter after the count-only fix: the scale query at 1B rows (streamed) on the default, library-kernel and interpreter configurations, cql only,
# and the row-number range of the cost study at 20M and 100M rows in the forms of Table D7 and the profile of the generated pipeline at 10M and 100M rows
def bigid(c):
    base = f'{SS} --rows=1000000000 --only=range --samples --no_duckdb --no_bandwidth'
    for i in range(1, 4):
        c.run('bigid', f'default_{i}', r_scale(1000000000), base)
        c.run('bigid', f'lib_{i}', r_scale(1000000000), f'{base} --setting={LIB}')
        c.run('bigid', f'interp_{i}', r_scale(1000000000), f'{base} --setting={INTERP}')
    profile(c)
    for n in (20000000, 100000000):
        for i in range(1, 4):
            idr = f'{PQC} --rows={n} --idrange --spinwarm --seed={SEED} --setting={QDC}'
            c.run('bigid_id', f'gen_{n}_{i}', R_PQC, idr)
            c.run('bigid_id', f'spec_{n}_{i}', R_PQC, f'{idr},QE_FUSE_COUNT_SPEC:1')
            c.run('bigid_id', f'off_{n}_{i}', R_PQC, f'{idr},QE_FUSE_AGGREGATE:0')
            c.run('bigid_id', f'fixed_{n}_{i}', R_PQC, f'{idr},QE_FUSE_AGGREGATE:0,QE_GEN_FIXED_WIDTH:1')
            c.run('bigid_id', f'scan_{n}_{i}', R_PQC, f'{idr},QE_FUSE_AGGREGATE:0,QE_SCAN_SPEC:1')


# the COUNT(*) sweep of the cost study after the fix of the count-only path, with the busy warm-up: the default kernels, the fusion off and the precompiled fused count
def sweepfix(c):
    for n in (20000000, 100000000):
        for i in range(1, 4):
            sw = f'{PQC} --rows={n} --sweep --warmup --spinwarm --seed={SEED} --setting={QDC}'
            c.run('sweepfix', f'sw_gen_{n}_{i}', R_PQC, sw)
            c.run('sweepfix', f'sw_off_{n}_{i}', R_PQC, f'{sw},QE_FUSE_AGGREGATE:0')
            c.run('sweepfix', f'sw_spec_{n}_{i}', R_PQC, f'{sw},QE_FUSE_COUNT_SPEC:1')


def default(c):
    correctness(c)
    suites(c)
    workloads(c)
    compressed(c)
    ablate(c, 'lib', LIB, 1)
    ablate(c, 'interp', INTERP, 0)
    ablate(c, 'nostore', NOSTORE, 1)
    filled(c, 'lib', LIB)
    filled(c, 'interp', INTERP)
    compile_cost(c)
    router(c)


# name -> (function, what it measures). run_paper_reports lists these in this order
STEPS = {
    'default': (default, 'correctness, suites, workloads, compressed DuckDB, ablations, filled caches, compile cost, router'),
    'scaling': (scaling, 'new-shape cost at 5M and 100M rows'),
    'routerfilled': (lambda c: filled(c, 'route', ROUTE), 'router on the 37 queries with filled caches'),
    'interleaved': (interleaved, 'interleaved ablation, five rounds'),
    'profile': (profile, 'row-number filter alone'),
    'sweep': (sweep, 'selectivity sweep'),
    'libnew': (libnew, 'new shapes against library kernels'),
    'defaultfilled': (lambda c: filled(c, 'default', CACHED), 'default with filled caches'),
    'coldcost': (coldcost, 'itemized cold cost'),
    'sweepmore': (sweepmore, 'sweep with a warm-up and at other sizes'),
    'libmore': (libmore, 'library comparison at 5M and 100M rows'),
    'families': (families, 'one generation switch off at a time'),
    'specialize': (specialize, 'scan, fixed widths and specialization constants'),
    'datashapes': (datashapes, 'other selectivities, skew, clustering'),
    'fusedcount': (fusedcount, 'generated fused count against the precompiled fused count'),
    'steadyagain': (steadyagain, 'second steady measurement of the 40 shapes'),
    'libtouch': (libtouch, 'library comparison with the columns read first'),
    'duckdbsep': (duckdbsep, '1B rows, each engine in its own process'),
    'spinwarm': (spinwarm, 'steady measurements with the 300 ms warm-up'),
    'spinspec': (spinspec, 'fusion off, fixed width, specialization with the warm-up'),
    'spinshapes': (spinshapes, 'selectivity, skew and select lists with the warm-up'),
    'spinmore': (spinmore, 'sweep at other sizes with the warm-up'),
    'treespec': (treespec, 'specialized module, one row per thread'),
    'treerows8': (treerows8, 'specialized module, eight rows per thread'),
    'treerows8x': (treerows8x, 'specialized module, eight rows with early exit'),
    'treerows8h': (treerows8h, 'specialized module, hybrid'),
    'treeshort': (treeshort, 'specialized module with the short circuit'),
    'treegap': (treegap, 'generated kernels without the short circuit'),
    'treesmall': (treesmall, 'specialized modules built per leaf count, Tables 20 and 21'),
    'equiv': (equiv, 'equivalence runs, interleaved, Table D12'),
    'satstudy': (satstudy, 'satisfiable shapes: cost study, modules, first use of the modules, Table D13'),
    'coldsplit': (coldsplit, 'cold time split into its parts, Table D14'),
    'bigid': (bigid, 'row-number filter, Table D15'),
    'sweepfix': (sweepfix, 'counting sweep at 20 and 100 million rows, Table D16'),
    'failure': (failure, 'failures of generation, scan shapes only'),
}

# steps that can be run by name but are not part of run_paper_reports
EXTRA_STEPS = {
    'overnight': overnight,
    'only1b': billion,
    'router': router,
}


def git_state(root):
    head, dirty = 'nogit', ''
    try:
        head = subprocess.run(['git', '-C', str(root), 'rev-parse', '--short', 'HEAD'], capture_output=True, text=True, check=True).stdout.strip()
        # the two scripts are left out of the check, they may stay uncommitted; paper.py records their hashes
        diff = subprocess.run(['git', '-C', str(root), 'diff', '--quiet', 'HEAD', '--', ':(top)', ':(top,exclude)bench/paper_steps.py', ':(top,exclude)bench/paper.py'])
        if diff.returncode != 0:
            dirty = 'dirty'
    except (OSError, subprocess.CalledProcessError):
        pass
    return head, dirty


def main(argv):
    trace = False
    words = []
    for a in argv:
        if a == '--list':
            for name, (_, what) in STEPS.items():
                print(f'{name:14} {what}')
            return 0
        if a == '--trace':
            trace = True
        else:
            words.append(a.lower())

    options = {'clear', 'no1b'}
    names = [w for w in words if w not in options]
    name = names[0] if names else 'default'
    if name in STEPS:
        step = STEPS[name][0]
    elif name in EXTRA_STEPS:
        step = EXTRA_STEPS[name]
    else:
        print(f'unknown step "{name}", python bench/paper_steps.py --list shows them')
        return 2

    root = ROOT
    build = (root / os.environ.get('PAPER_BUILD', 'build')).resolve()
    ctx = Ctx(root, build, trace, 'no1b' not in words)

    if not trace:
        os.chdir(root)
    if 'clear' in words:
        ctx.clear()

    if not trace:
        if not build.is_dir():
            print(f'ERROR: {build} does not exist, run bench\\build_paper_exes.bat first')
            return 1
        os.chdir(build)
        for exe in ('bench_query_xlarge', 'bench_select_scale', 'bench_query_perquery', 'bench_perquery_compile'):
            if not (build / f'{exe}.exe').exists():
                print(f'ERROR: {build}\\{exe}.exe is missing, run bench\\build_paper_exes.bat first')
                return 1
        shutil.copyfile(root / 'src' / 'third_party' / 'duckdb' / 'duckdb.dll', build / 'duckdb.dll')
        ctx.out.mkdir(exist_ok=True)
        # every invocation appends the commit it ran at to commits.txt, so that the results can be checked to come from one commit
        head, dirty = git_state(root)
        with open(ctx.out / 'commits.txt', 'a') as commits:
            commits.write(f'{head} {dirty} {" ".join(argv)}\n')

    step(ctx)

    if trace:
        return 0
    print(f'\nreports and logs are in {ctx.out}')
    if not ctx.failed:
        print('every run exited with 0')
        return 0
    print('runs that failed: ' + ' '.join(ctx.failed))
    return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
