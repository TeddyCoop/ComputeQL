"""Runs every benchmark of the paper: builds the engine and the benchmark programs once and runs every step at that one commit. The logs and reports go to build\\paper_runs.

Run it through bench\\run_paper_reports.bat, which checks the machine first (compiler, Vulkan SDK, GPU, SQLite, DuckDB).

    bench\\run_paper_reports.bat                      full run, more than a day; refuses to start on a modified tracked file or a busy machine
    bench\\run_paper_reports.bat --dry-run            prints the steps and checks the preconditions without building or running anything
    bench\\run_paper_reports.bat --only spinwarm treeshort    runs only the named steps (after the build), comma or space separated
    bench\\run_paper_reports.bat --list               lists the steps
    bench\\run_paper_reports.bat --skip-build         uses the executables already in build\\ (they must be from this commit)
    bench\\run_paper_reports.bat --skip-idle-check    starts even if the CPU or GPU is busy (the timings are then not usable)
    bench\\run_paper_reports.bat --allow-dirty        starts with modified tracked files (the logs then name a commit that is not what ran)

What it guarantees:
  - every step runs at the commit printed at the start; the commit and the tree are checked again before every step and the run stops if either changed
  - build\\paper_runs is moved aside first, so no log of an earlier commit is mixed in
  - build\\paper_runs\\commits.txt lists the commit of every step
  - a step that fails or runs longer than the timeout is recorded and the run goes on; the exit code is 1 when any step failed
Do not edit, build or pull in this checkout while it runs, and do not use the GPU for anything else.
The failure-injection runs use the scan shapes only; QE_TEST_FAIL_SHADERC on an aggregation query hung the driver once and is not run.
"""

import argparse
import csv
import datetime
import hashlib
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
import paper_steps  # noqa: E402

# programs that are not part of paper_steps; their output goes to build\paper_runs\<folder>
EXE_STEPS = [
    ('transfer', 'bench_gpu_transfer.exe', 'transfer', 'host to VRAM transfer rates and the PCIe link, the upload split of the cold runs'),
    ('pipelines', 'bench_pipeline_create.exe', 'pipeline', 'driver time to build each library pipeline, cold and warm'),
]

# the scripts that drive the run need not be committed, so their hashes are recorded and must not change while it runs
SCRIPTS = ['bench/paper.py', 'bench/paper_steps.py', 'bench/run_paper_reports.bat', 'bench/build_paper_exes.bat',
           'bench/bench_prep.bat', 'bench/bench_cc.bat', 'env_check.bat', 'build.bat']


class Stop(Exception):
    pass


def say(text):
    print(f'[{time.strftime("%H:%M:%S")}] {text}', flush=True)


def git(*args):
    return subprocess.run(['git', '-C', str(ROOT), *args], capture_output=True, text=True)


HAVE_GIT = (ROOT / '.git').exists() and subprocess.run(['where', 'git'], capture_output=True).returncode == 0


def git_head():
    if not HAVE_GIT:
        return 'nogit'
    return git('rev-parse', '--short', 'HEAD').stdout.strip()


# the two scripts may stay uncommitted, script_hashes covers them
def git_dirty():
    if not HAVE_GIT:
        return ''
    return git('status', '--porcelain', '--untracked-files=no', '--', '.', ':(exclude)bench/paper_steps.py', ':(exclude)bench/paper.py').stdout.strip()


def script_hashes():
    lines = []
    for name in SCRIPTS:
        lines.append(f'{name} {hashlib.sha256((ROOT / name).read_bytes()).hexdigest()}')
    return '\n'.join(lines)


def typeperf(counter, samples):
    """Rows of floats of a performance counter, one per sample; empty when the counters cannot be read."""
    try:
        out = subprocess.run(['typeperf', counter, '-sc', str(samples)], capture_output=True, text=True, timeout=180).stdout
    except (OSError, subprocess.TimeoutExpired):
        return []
    rows = []
    for row in csv.reader(out.splitlines()):
        try:
            values = [float(v) for v in row[1:]]
        except ValueError:
            continue
        if values:
            rows.append(values)
    return rows


def machine_is_idle():
    cpu = typeperf(r'\Processor(_Total)\% Processor Time', 8)
    gpu = typeperf(r'\GPU Engine(*)\Utilization Percentage', 5)
    if not cpu or not gpu:
        say('idle check could not read the performance counters, close everything else by hand')
        return True
    cpu_avg = sum(r[0] for r in cpu) / len(cpu)
    gpu_avg = sum(sum(r) for r in gpu) / len(gpu)
    say(f'idle check: CPU {cpu_avg:.1f}%, GPU (all engines, summed) {gpu_avg:.1f}%')
    return cpu_avg < 10 and gpu_avg < 5


def kill_tree(process):
    subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)


class Runner:
    def __init__(self, args, steps):
        self.args = args
        self.steps = steps
        self.head = git_head()
        self.hashes = ''
        self.runner = None
        self.runs = ROOT / 'build' / 'paper_runs'
        self.summary = []

    def assert_same(self, where):
        if script_hashes() != self.hashes:
            raise Stop(f'a benchmark script changed before {where}')
        if git_head() != self.head:
            raise Stop(f'the checkout moved from {self.head} to {git_head()} before {where}')
        if git_dirty() and not self.args.allow_dirty:
            raise Stop(f'a tracked file changed before {where}')

    def run_step(self, name, argv, cwd, log_name, env=None):
        self.assert_same(name)
        out = self.runner / f'{log_name}.out.txt'
        err = self.runner / f'{log_name}.err.txt'
        say(f'start {name}')
        start = time.time()
        note = ''
        with open(out, 'wb') as out_file, open(err, 'wb') as err_file:
            try:
                process = subprocess.Popen(argv, cwd=cwd, stdout=out_file, stderr=err_file, env=env)
            except OSError as error:
                say(f'could not start {name}: {error}')
                self.summary.append((name, -1, 0.0, f'could not start: {error}'))
                return -1
            try:
                rc = process.wait(timeout=self.args.step_timeout_seconds)
            except subprocess.TimeoutExpired:
                kill_tree(process)
                process.wait()
                note = f'killed after {self.args.step_timeout_seconds:g} s'
                rc = -1
            except KeyboardInterrupt:
                kill_tree(process)
                raise
        minutes = (time.time() - start) / 60
        say(f'end   {name}: exit {rc}, {minutes:.1f} min {note}')
        self.summary.append((name, rc, minutes, note))
        return rc

    def build(self):
        # build_paper_exes.bat loads the Visual Studio environment itself when the shell has none
        rc = self.run_step('build', ['cmd', '/c', str(HERE / 'build_paper_exes.bat')], ROOT, 'build')
        if rc != 0:
            raise Stop(f'the build failed; see {self.runner / "build.out.txt"}')

    def run_all(self):
        self.runner = ROOT / 'build' / f'runner_{datetime.datetime.now():%Y%m%d_%H%M%S}'
        self.runner.mkdir(parents=True)
        if self.runs.exists():
            old_runs = ROOT / 'build' / f'paper_runs_before_{self.runner.name.removeprefix("runner_")}'
            self.runs.rename(old_runs)
            say(f'earlier runs moved to {old_runs}')
        self.runs.mkdir(parents=True)
        self.hashes = script_hashes()
        (self.runs / 'runner_commit.txt').write_text(f'{self.head} {self.runner.name}\n{self.hashes}\n')

        if self.args.skip_build:
            say('build skipped: the executables in build\\ must be from this commit')
        else:
            self.build()

        for name, kind, arg, folder, _ in self.steps:
            if kind == 'steps':
                self.run_step(name, [sys.executable, str(HERE / 'paper_steps.py')] + arg, ROOT, name)
            else:
                (self.runs / folder).mkdir(exist_ok=True)
                with open(self.runs / 'commits.txt', 'a') as commits:
                    commits.write(f'{self.head}  {name}\n')
                self.run_step(name, [str(ROOT / 'build' / arg)], ROOT / 'build', name)
                log = self.runner / f'{name}.out.txt'
                if log.exists():
                    (self.runs / folder / f'{name}.log').write_bytes(log.read_bytes())

        self.assert_same('the end of the run')

    def finish(self):
        lines = [f'{"step":22} {"exit":>5} {"minutes":>8}  note'] + [f'{n:22} {rc:>5} {m:>8.1f}  {note}' for n, rc, m, note in self.summary]
        text = '\n'.join(lines)
        print('\n' + text)
        if self.runner and self.runner.exists():
            (self.runner / 'summary.txt').write_text(text + '\n')
            if self.runs.exists():
                (self.runs / 'runner_summary.txt').write_text(text + '\n')
        failed = [s for s in self.summary if s[1] != 0]
        say(f'done at commit {self.head}; {len(failed)} of {len(self.summary)} steps failed. runner logs: {self.runner}')
        return 1 if failed else 0


def step_table():
    table = []
    for name, (_, what) in paper_steps.STEPS.items():
        arg = ['default', 'clear'] if name == 'default' else [name]
        table.append((name, 'steps', arg, None, what))
    for name, exe, folder, what in EXE_STEPS:
        table.append((name, 'exe', exe, folder, what))
    return table


def main():
    parser = argparse.ArgumentParser(prog='run_paper_reports.bat', description='Produces every report of the paper.')
    parser.add_argument('--list', action='store_true', help='list the steps')
    parser.add_argument('--dry-run', action='store_true', help='check the preconditions and print the steps without running anything')
    parser.add_argument('--skip-build', action='store_true', help='use the executables already in build\\')
    parser.add_argument('--skip-idle-check', action='store_true', help='start even if the CPU or GPU is busy')
    parser.add_argument('--allow-dirty', action='store_true', help='start with modified tracked files')
    parser.add_argument('--only', nargs='+', default=[], metavar='STEP', help='run only these steps, comma or space separated')
    parser.add_argument('--step-timeout-hours', type=float, default=12, help='kill a step that runs longer than this')
    parser.add_argument('--step-timeout-seconds', type=float, default=None, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.step_timeout_seconds is None:
        args.step_timeout_seconds = args.step_timeout_hours * 3600

    table = step_table()
    if args.list:
        for name, _, _, _, what in table:
            print(f'{name:14} {what}')
        return 0
    only = [s for item in args.only for s in item.replace(',', ' ').split()]
    unknown = [s for s in only if s not in {t[0] for t in table}]
    if unknown:
        print(f'unknown step {", ".join(unknown)}; --list shows the steps')
        return 2
    steps = [t for t in table if not only or t[0] in only]

    os.chdir(ROOT)
    runner = Runner(args, steps)
    try:
        say(f'commit {runner.head}')
        dirty = git_dirty()
        if dirty:
            say('tracked files are modified:')
            print(dirty)
            if not args.allow_dirty:
                print('commit or stash the changes first, or pass --allow-dirty (the logs then name a commit that is not what ran)')
                return 1
        plan = ([] if args.skip_build else ['build']) + [t[0] for t in steps]
        say('steps: ' + ', '.join(plan))
        if args.dry_run:
            for name, _, _, _, what in steps:
                say(f'  {name:14} {what}')
            say('dry run: nothing was built or run')
            return 0
        if not args.skip_idle_check and not machine_is_idle():
            print('the machine is busy: close other programs, wait for it to settle, and run again.')
            print('--skip-idle-check overrides, but the timings are then not usable.')
            return 1
        runner.run_all()
    except Stop as stop:
        print(f'\n{stop}\nthe run was stopped; the steps that finished are listed below')
        runner.finish()
        return 1
    return runner.finish()


if __name__ == '__main__':
    sys.exit(main())
