#!/usr/bin/env python3
#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Yuri Tkachenko
#
import argparse
import csv
import io
import json
import math
import statistics
import sys
import tarfile
import zipfile
from collections import Counter, defaultdict
from pathlib import Path, PurePosixPath


def stats(values):
    values = sorted(values)
    n = len(values)
    return (n, statistics.mean(values), statistics.median(values),
            values[math.ceil(.95 * n) - 1], values[math.ceil(.99 * n) - 1],
            values[0], values[-1])


def timing(label, values):
    if not values:
        print(f"  {label}: no samples")
        return
    n, mean, median, p95, p99, low, high = stats(values)
    print(f"  {label}: {n:,} samples; total {sum(values) / 1e9:.3f} s")
    print(f"    ms: mean {mean / 1e6:.3f}, median {median / 1e6:.3f}, "
          f"p95 {p95 / 1e6:.3f}, p99 {p99 / 1e6:.3f}, "
          f"min {low / 1e6:.3f}, max {high / 1e6:.3f}")


def population_bins(rows, population):
    unknown = sum(not r.get(population, '').strip() for r in rows)
    if unknown:
        print(f'    {unknown} samples have unknown population; excluded from population bins')
        rows = [r for r in rows if r.get(population, '').strip()]
    if not rows:
        return
    width = max(1, math.ceil(max(int(r[population]) for r in rows) / 10))
    groups = defaultdict(list)
    for row in rows:
        n = int(row[population])
        groups[max(0, n - 1) // width].append(row)
    print("    population       samples    mean ms  median ms")
    for _, group in sorted(groups.items()):
        counts = [int(r[population]) for r in group]
        values = [int(r['elapsed_ns']) / 1e6 for r in group]
        label = f"{min(counts)}..{max(counts)}"
        print(f"    {label:16} {len(values):7d} {statistics.mean(values):10.3f} "
              f"{statistics.median(values):10.3f}")


def is_trace(filename):
    return (filename.startswith(('jls-', 'enum-', 'lock-', 'cleanup-')) and
            filename.endswith('.json'))


def collection(path):
    # Read selected regular files in place. Never extract archive paths.
    wanted = lambda n: (PurePosixPath(n).name in
                      {'run.json', 'creation.csv', 'queries.csv',
                        'deletion.csv', 'summary.json'}
                        or is_trace(PurePosixPath(n).name)
                        or PurePosixPath(n).name.endswith('.stderr'))
    files = {}
    if path.is_dir():
        for p in sorted(path.rglob('*')):
            if p.is_file() and not p.is_symlink() and wanted(p.name):
                files[p.relative_to(path).as_posix()] = p.read_bytes()
    elif zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as archive:
            for entry in archive.infolist():
                if not entry.is_dir() and wanted(entry.filename):
                    key = PurePosixPath(entry.filename).as_posix()
                    if key in files:
                        raise ValueError(f"duplicate archive member: {entry.filename}")
                    files[key] = archive.read(entry)
    else:
        with tarfile.open(path) as archive:
            for entry in archive:
                if entry.isfile() and wanted(entry.name):
                    key = PurePosixPath(entry.name).as_posix()
                    if key in files:
                        raise ValueError(f"duplicate archive member: {entry.name}")
                    files[key] = archive.extractfile(entry).read()
    # Decode traces inside their per-file error handler.
    return {name: body if is_trace(PurePosixPath(name).name)
            else body.decode('utf-8', errors='replace')
            for name, body in files.items()}


def report_run(base, files, all_checkpoints):
    def name(leaf):
        return str(PurePosixPath(base) / leaf)

    def rows(leaf):
        return list(csv.DictReader(io.StringIO(files.get(name(leaf), ''))))

    info = json.loads(files[name('run.json')]) if name('run.json') in files else {}
    args = info.get('arguments', {})
    print(f"\nRun: {base or '.'}")
    print(f"  status: {info.get('status', 'unknown')}; "
          f"cleanup pending: {info.get('cleanup_pending', 'unknown')}")
    kernel = info.get('kern.version')
    if kernel:
        print('  kernel: ' + kernel.strip().replace('\n', ' '))
    print('  settings: ' + ', '.join(f'{k}={args[k]}' for k in
          ('max_jails', 'list_every', 'repeats', 'warmups', 'cleanup_order', 'keep_jails') if k in args))
    if info.get('error'):
        print('  ERROR: ' + str(info['error']))
    if info.get('stderr'):
        print('  stderr: ' + str(info['stderr']).strip())

    creation = rows('creation.csv')
    if creation:
        timing('creation commands', [int(r['elapsed_ns']) for r in creation])
        population_bins(creation, 'created_jails')

    queries = rows('queries.csv')
    if queries:
        groups = defaultdict(list)
        for row in queries:
            groups[(int(row['created_jails']), row['operation'])].append(int(row['elapsed_ns']))
        checkpoints = sorted({n for n, _ in groups})
        selected = set(checkpoints)
        if not all_checkpoints and len(checkpoints) > 12:
            selected = {min(checkpoints, key=lambda n: abs(n - i * checkpoints[-1] / 10))
                        for i in range(11)}
            selected.add(checkpoints[0])
            if 1 in checkpoints:
                selected.add(1)
        print('  Queries (each time is a complete listing or lookup batch):')
        print('    created operation          samples   median ms      min ms      max ms')
        for (n, op), values in sorted(groups.items()):
            if n in selected:
                print(f"    {n:7d} {op:18} {len(values):7d} "
                      f"{statistics.median(values) / 1e6:11.3f} "
                      f"{min(values) / 1e6:11.3f} {max(values) / 1e6:11.3f}")
        if len(selected) < len(checkpoints):
            print(f'    Showing {len(selected)}/{len(checkpoints)} checkpoints; use --all-checkpoints for all.')

    prefix = name('cleanup') + '/'
    attempts = sorted({str(PurePosixPath(n).parent) for n in files
                       if n.startswith(prefix) and n.endswith(('/deletion.csv', '/summary.json'))})
    for attempt in attempts:
        print(f'  Cleanup attempt: {PurePosixPath(attempt).name}')
        deletion = list(csv.DictReader(io.StringIO(files.get(attempt + '/deletion.csv', ''))))
        print('    statuses: ' + ', '.join(f'{k}={v}' for k, v in sorted(Counter(r['status'] for r in deletion).items())))
        # Skips and failed commands are not successful deletion latency samples.
        removed = [r for r in deletion if r['status'] == 'removed']
        timing('successful removal commands', [int(r['elapsed_ns']) for r in removed])
        population_bins(removed, 'tracked_live_before')
        summary_name = attempt + '/summary.json'
        if summary_name not in files:
            print('    WARNING: missing summary.json; cleanup may be incomplete')
            continue
        summary = json.loads(files[summary_name])
        print(f"    order: {summary.get('order', 'unknown')}; "
              f"drain complete: {summary.get('drain_complete', 'unknown')}; "
              f"failures: {len(summary.get('failures', []))}")
        for key in ('initial_snapshot_ns', 'command_total_ns', 'verification_total_ns',
                    'removal_phase_ns', 'drain_observation_ns', 'total_ns'):
            if key in summary:
                print(f"    {key.removesuffix('_ns')}: {summary[key] / 1e9:.3f} s")
        for key in ('failures', 'remaining_prisons', 'drain_error'):
            if summary.get(key):
                print(f'    WARNING {key}: {summary[key]}')


def report_trace(filename, trace):
    metrics = {
            'calls': 'calls', 'wall_ns': 'elapsed_ns', 'cpu_ns': 'on-CPU_ns',
            'events': 'events', 'wait_ns': 'total_ns',
            'sys_entries': 'entries', 'sys_returns': 'returns',
            'sys_wall_ns': 'elapsed_ns', 'sys_cpu_ns': 'cpu_ns',
            'sys_invalid_cpu': 'cpu_gt_elapsed_samples',
            'kernel_calls': 'calls', 'kernel_ns': 'elapsed_ns',
            'lock_events': 'events', 'lock_ns': 'elapsed_ns',
    }
    groups = defaultdict(dict)
    for probe in trace['dtrace'].get('probes', []):
        if probe.get('provider') == 'dtrace' and probe.get('name') == 'DROP':
            message = probe.get('msg', 'recorded drop').strip()
            print(f'    WARNING: DTrace drop: {message}')
        for action in probe.get('output', []):
            metric = metrics.get((action.get('aggregation-name') or '')
                                 .removeprefix('@'))
            if metric is None:
                continue
            for row in action.get('aggregation-data', []):
                key = tuple(item['value'] for item in row.get('keys', []))
                groups[key][metric] = row['count'] if 'count' in row else row['sum']

    if not groups:
        if filename.startswith('lock-'):
            print(' No instrumented lock waits recorded; this does not measure lock hold time.')
        else:
            print(' WARNING: no trace samples recorded')
    for key, group in sorted(groups.items()):
        label = ' '.join(key[:2]) or 'jail_get'
        if len(key) == 3:
            label += f' mode={key[2]}'
        for metric, value in group.items():
            if metric.endswith('_ns'):
                print(f"    {label} {metric.removesuffix('_ns')}: {value / 1e6:.3f} ms")
            else:
                print(f'    {label} {metric}: {value}')
        if group.get('entries', 0) != group.get('returns', 0):
            print(' WARNING: entry/return count mismatch')
        if group.get('cpu_gt_elapsed_samples'):
            print(' WARNING: invalid CPU samples; do not attribute CPU time')
        if 'elapsed_ns' in group:
            elapsed = group['elapsed_ns']
            if group.get('on-CPU_ns', 0) > elapsed:
                print(' WARNING: on-CPU time exceeds elapsed time')
            count = group.get('calls', group.get('returns', 0))
            if count and filename.startswith('cleanup-'):
                print(f'    {label} mean elapsed: {elapsed / count / 1000:.3f} us/call')


def report_traces(files, source):
    failed = False
    for name, body in sorted(files.items()):
        filename = PurePosixPath(name).name
        if filename.endswith('.stderr'):
            print(f"\nDiagnostics: {name}: {'NONEMPTY' if body.strip() else 'empty'}")
            if body.strip():
                print(body.strip())
        elif is_trace(filename):
            print(f'\nTrace: {name}')
            try:
                report_trace(filename, json.loads(body.decode('utf-8')))
            except (AttributeError, KeyError, TypeError, ValueError) as ex:
                print(f'ERROR {source}: {name}: invalid DTrace JSON: {ex}', file=sys.stderr)
                failed = True
    return failed


parser = argparse.ArgumentParser(description='Summarize jailbench directories, tar archives, or zip archives; read-only.')
parser.add_argument('inputs', nargs='+', type=Path)
parser.add_argument('--all-checkpoints', action='store_true')
args = parser.parse_args()
failed = False
for source in args.inputs:
    try:
        files = collection(source)
        bases = sorted({str(PurePosixPath(n).parent) for n in files
                        if PurePosixPath(n).name in {'run.json', 'creation.csv', 'queries.csv'}})
        traces = any(is_trace(PurePosixPath(n).name) for n in files)
        if not bases and not traces:
            raise ValueError('no benchmark runs or trace reports found')
        print(f'Collection: {source}')
        for base in bases:
            report_run(base, files, args.all_checkpoints)
        failed |= report_traces(files, source)
    except (OSError, ValueError, KeyError, TypeError, csv.Error, tarfile.TarError, zipfile.BadZipFile) as exc:
        print(f'ERROR {source}: {exc}', file=sys.stderr)
        failed = True
print('\nNotes: command timings include process startup; query timings are batch totals.')
print('Percentiles use nearest rank. Cleanup phases and inclusive trace timings overlap; do not sum them.')
print('Keep instrumented and uninstrumented trials separate. Labels do not establish indexed/unindexed status.')
sys.exit(1 if failed else 0)
