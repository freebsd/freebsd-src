// SPDX-License-Identifier: BSD-2-Clause
// Tests for ameos/scripts/apply-overlay.sh.
// Runs on any POSIX host (or Windows with Git Bash); no FreeBSD required.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const source = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const tmpRoot = fs.realpathSync(os.tmpdir());
const temp = fs.mkdtempSync(path.join(tmpRoot, 'ameos-overlay-test-'));
const repo = path.join(temp, 'repo');
const shell = process.env.AMEOS_SH || (process.platform === 'win32'
  ? path.join(process.env.ProgramFiles || 'C:\\Program Files', 'Git/bin/sh.exe')
  : 'sh');
const posix = v => process.platform === 'win32'
  ? v.replaceAll('\\', '/').replace(/^([A-Za-z]):/, (_, d) => `/${d.toLowerCase()}`)
  : v;
let passed = 0;

function run(args, options = {}) {
  const env = { ...process.env, ...options.env };
  if (process.platform === 'win32') {
    env.PATH = `/mingw64/bin:/usr/bin:/bin:${env.PATH}`;
  }
  const result = spawnSync(shell, args, {
    cwd: repo, encoding: 'utf8', timeout: 15000, ...options, env,
  });
  if (result.error) throw result.error;
  assert.equal(result.signal, null, `process interrupted: ${result.stderr}`);
  return result;
}

function git(...args) {
  const result = spawnSync('git', [
    '-c', 'core.autocrlf=false', '-c', 'core.hooksPath=/dev/null',
    '-c', 'commit.gpgsign=false', '-c', 'user.name=AmeOS Tests',
    '-c', 'user.email=tests@example.invalid', ...args,
  ], { cwd: repo, encoding: 'utf8' });
  assert.equal(result.status, 0, result.stderr);
  return result.stdout.trim();
}

function write(rel, content) {
  const target = path.join(repo, rel);
  fs.mkdirSync(path.dirname(target), { recursive: true });
  fs.writeFileSync(target, content);
}

function check(name, fn) {
  fn();
  passed += 1;
  console.log(`ok ${passed} - ${name}`);
}

let script = posix(path.join(source, 'scripts/apply-overlay.sh'));

try {
  // ── Set up a minimal fixture repository ───────────────────────────────────
  fs.mkdirSync(repo);
  git('init', '-q');
  write('sys/conf/newvers.sh', 'TYPE="FreeBSD"\nREVISION="16.0"\nBRANCH="CURRENT"\n');
  write('ameos/profiles/v0.2-b-amd64.conf',
    'AMEOS_VERSION="0.2-b"\nTARGET="amd64"\nTARGET_ARCH="amd64"\nKERNCONF="GENERIC"\n');
  write('ameos/profiles/desktop-amd64.conf',
    'AMEOS_VERSION="0.3-dev"\nTARGET="amd64"\nTARGET_ARCH="amd64"\nKERNCONF="GENERIC"\n' +
    'WITH_PACKAGES="yes"\nPKG_ABI="FreeBSD:16:amd64"\nPKG_REPO_BRANCH="latest"\n');
  // Minimal overlay with token-bearing files, desktop-only files, and the meta README
  write('ameos/overlay/README.md', '# meta — not installed\n');
  write('ameos/overlay/etc/os-release',
    'NAME="AmeOS"\nVERSION="@AMEOS_VERSION@"\nBUILD_ID="@SOURCE_COMMIT@"\n' +
    'VARIANT="@AMEOS_VARIANT@"\nVARIANT_ID=@AMEOS_VARIANT_ID@\n' +
    'FREEBSD_REVISION="@FREEBSD_REVISION@"\nFREEBSD_BRANCH="@FREEBSD_BRANCH@"\n');
  write('ameos/overlay/etc/pkg/AmeOS.conf',
    '# @PKG_ABI@\nAmeOS: { url: "pkg+https://pkg.FreeBSD.org/${ABI}/@PKG_REPO_BRANCH@", enabled: yes }\n');
  write('ameos/overlay/etc/xdg/wayfire/wayfire-amede.ini', '[core]\nplugins = autostart\n');
  write('ameos/overlay/usr/local/bin/amede-session', '#!/bin/sh\nexec wayfire\n');
  write('ameos/overlay/usr/local/share/wayland-sessions/amede.desktop', '[Desktop Entry]\nName=AmeDE\n');
  write('ameos/overlay/boot/loader.conf.local',
    'loader_menu_title="AmeOS @AMEOS_VERSION@"\n');
  // Binary fixture: NUL and non-UTF-8 bytes, plus a token that must NOT be replaced.
  const binaryBytes = Buffer.concat([
    Buffer.from([0x7f, 0x45, 0x4c, 0x46, 0x00, 0xff, 0x01, 0x0a]),
    Buffer.from('@AMEOS_VERSION@'),
    Buffer.from([0x00, 0xfe, 0x80]),
  ]);
  write('ameos/overlay/usr/local/sbin/sample-bin', binaryBytes);
  git('add', '.');
  git('commit', '-qm', 'fixture');
  const head = git('rev-parse', 'HEAD');

  // Run the script from the fixture repository, not from the source checkout.
  // The script resolves its root relative to its own path and uses HEAD as
  // BUILD_ID, so this makes the expected commit and the script's commit agree.
  const fixtureScript = path.join(repo, 'ameos/scripts/apply-overlay.sh');
  fs.mkdirSync(path.dirname(fixtureScript), { recursive: true });
  fs.copyFileSync(path.join(source, 'scripts/apply-overlay.sh'), fixtureScript);
  fs.chmodSync(fixtureScript, 0o755);
  script = posix(fixtureScript);

  function invoke(extraArgs = [], profile = 'v0.2-b-amd64') {
    const d = path.join(temp, `dest-${passed + 1}-${Math.random().toString(16).slice(2, 8)}`);
    fs.mkdirSync(d, { recursive: true });
    return {
      result: run([script,
        '--profile', profile,
        '--destdir', posix(d),
        ...extraArgs]),
      destdir: d,
    };
  }

  // ── Syntax check ──────────────────────────────────────────────────────────
  check('POSIX shell syntax is valid', () => {
    const r = run(['-n', script]);
    assert.equal(r.status, 0, r.stderr);
  });

  // ── Help / dry-run ────────────────────────────────────────────────────────
  check('--help prints Usage and exits 0', () => {
    const r = run([script, '--help'], { cwd: repo });
    assert.equal(r.status, 0, r.stderr);
    assert.match(r.stdout, /Usage:/);
  });

  check('--dry-run lists files and writes nothing', () => {
    const { result, destdir: d } = invoke(['--dry-run']);
    assert.equal(result.status, 0, result.stderr);
    assert.match(result.stdout, /would install.*os-release/);
    assert.match(result.stdout, /would install.*loader\.conf\.local/);
    assert.match(result.stdout, /would install.*sample-bin/);
    // README.md and desktop-only files are excluded on console profiles
    assert.doesNotMatch(result.stdout, /README/);
    assert.doesNotMatch(result.stdout, /AmeOS\.conf/);
    assert.doesNotMatch(result.stdout, /wayfire-amede\.ini/);
    assert.doesNotMatch(result.stdout, /amede-session/);
    assert.doesNotMatch(result.stdout, /amede\.desktop/);
    // No files should have been written
    assert.equal(fs.readdirSync(d).length, 0);
  });

  // ── Token substitution ────────────────────────────────────────────────────
  check('tokens are substituted in installed files', () => {
    const { result, destdir: d } = invoke();
    assert.equal(result.status, 0, result.stderr);
    const osRelease = fs.readFileSync(path.join(d, 'etc/os-release'), 'utf8');
    assert.match(osRelease, /VERSION="0\.2-b"/);
    assert.match(osRelease, new RegExp(`BUILD_ID="${head}"`));
    assert.match(osRelease, /VARIANT="Console"/);
    assert.match(osRelease, /VARIANT_ID=console/);
    assert.match(osRelease, /FREEBSD_REVISION="16\.0"/);
    assert.match(osRelease, /FREEBSD_BRANCH="CURRENT"/);
    // No raw @TOKEN@ placeholders survive
    assert.doesNotMatch(osRelease, /@\w+@/);
    // Console profile omits pkg and Wayfire files
    assert.equal(fs.existsSync(path.join(d, 'etc/pkg/AmeOS.conf')), false);
    assert.equal(fs.existsSync(path.join(d, 'etc/xdg/wayfire/wayfire-amede.ini')), false);
    assert.equal(fs.existsSync(path.join(d, 'usr/local/bin/amede-session')), false);
    assert.equal(fs.existsSync(path.join(d, 'usr/local/share/wayland-sessions/amede.desktop')), false);
    const loader = fs.readFileSync(path.join(d, 'boot/loader.conf.local'), 'utf8');
    assert.match(loader, /AmeOS 0\.2-b/);
    assert.doesNotMatch(loader, /@\w+@/);
  });

  check('desktop profile installs pkg config and Wayfire session with Desktop variant', () => {
    const { result, destdir: d } = invoke([], 'desktop-amd64');
    assert.equal(result.status, 0, result.stderr);
    const osRelease = fs.readFileSync(path.join(d, 'etc/os-release'), 'utf8');
    assert.match(osRelease, /VERSION="0\.3-dev"/);
    assert.match(osRelease, /VARIANT="Desktop"/);
    assert.match(osRelease, /VARIANT_ID=desktop/);
    assert.doesNotMatch(osRelease, /@\w+@/);
    const pkgConf = fs.readFileSync(path.join(d, 'etc/pkg/AmeOS.conf'), 'utf8');
    assert.match(pkgConf, /FreeBSD:16:amd64/);
    assert.match(pkgConf, /\/latest"/);
    assert.doesNotMatch(pkgConf, /@\w+@/);
    assert.equal(fs.existsSync(path.join(d, 'etc/xdg/wayfire/wayfire-amede.ini')), true);
    assert.equal(fs.existsSync(path.join(d, 'usr/local/bin/amede-session')), true);
    assert.equal(fs.existsSync(path.join(d, 'usr/local/share/wayland-sessions/amede.desktop')), true);
  });

  check('--commit overrides BUILD_ID explicitly', () => {
    const { result, destdir: d } = invoke(['--commit', 'deadbeef1234']);
    assert.equal(result.status, 0, result.stderr);
    const osRelease = fs.readFileSync(path.join(d, 'etc/os-release'), 'utf8');
    assert.match(osRelease, /BUILD_ID="deadbeef1234"/);
  });

  check('binary files are copied byte-for-byte without sed corruption', () => {
    const { result, destdir: d } = invoke();
    assert.equal(result.status, 0, result.stderr);
    const dest = path.join(d, 'usr/local/sbin/sample-bin');
    const actual = fs.readFileSync(dest);
    assert.equal(Buffer.compare(actual, binaryBytes), 0);
    if (process.platform !== 'win32') {
      assert.ok((fs.statSync(dest).mode & 0o111) !== 0, 'binary must be executable');
    }
  });

  check('README.md at overlay root is never installed', () => {
    const { result, destdir: d } = invoke();
    assert.equal(result.status, 0, result.stderr);
    assert.equal(fs.existsSync(path.join(d, 'README.md')), false);
  });

  check('output is written atomically (no .tmp leftovers)', () => {
    const { result, destdir: d } = invoke();
    assert.equal(result.status, 0, result.stderr);
    // Recursively collect every file name
    function walk(dir) {
      return fs.readdirSync(dir, { withFileTypes: true }).flatMap(e =>
        e.isDirectory() ? walk(path.join(dir, e.name)) : [e.name]);
    }
    const names = walk(d);
    assert.ok(names.every(n => !n.endsWith('.apply-overlay.tmp')));
  });

  // ── Error paths ───────────────────────────────────────────────────────────
  check('missing --profile is rejected', () => {
    const d = path.join(temp, 'dest-no-profile');
    fs.mkdirSync(d);
    const r = run([script, '--destdir', posix(d)], { cwd: repo });
    assert.notEqual(r.status, 0);
    assert.match(r.stderr, /--profile is required/);
  });

  check('missing --destdir is rejected', () => {
    const r = run([script, '--profile', 'v0.2-b-amd64'], { cwd: repo });
    assert.notEqual(r.status, 0);
    assert.match(r.stderr, /--destdir is required/);
  });

  check('non-existent destdir is rejected', () => {
    const r = run([script,
      '--profile', 'v0.2-b-amd64',
      '--destdir', posix(path.join(temp, 'does-not-exist'))]);
    assert.notEqual(r.status, 0);
    assert.match(r.stderr, /does not exist/);
  });

  check('unknown profile is rejected', () => {
    const d = path.join(temp, 'dest-bad-profile');
    fs.mkdirSync(d);
    const r = run([script, '--profile', 'nonexistent', '--destdir', posix(d)]);
    assert.notEqual(r.status, 0);
    assert.match(r.stderr, /profile not found/);
  });

  check('path traversal in --profile is rejected', () => {
    const d = path.join(temp, 'dest-traversal-profile');
    fs.mkdirSync(d);
    for (const bad of ['../v0.2-b-amd64', '../../etc/passwd', 'a/b']) {
      const r = run([script, '--profile', bad, '--destdir', posix(d)]);
      assert.notEqual(r.status, 0);
      assert.match(r.stderr, /invalid --profile/);
    }
  });

  check('trailing slash on --destdir is normalized cleanly', () => {
    const d = path.join(temp, 'dest-trailing-slash');
    fs.mkdirSync(d);
    const r = run([script, '--profile', 'v0.2-b-amd64', '--destdir', `${posix(d)}///`]);
    assert.equal(r.status, 0, r.stderr);
    assert.equal(fs.existsSync(path.join(d, 'etc/os-release')), true);
  });

  check('unknown argument is rejected', () => {
    const d = path.join(temp, 'dest-bad-arg');
    fs.mkdirSync(d);
    const r = run([script, '--profile', 'v0.2-b-amd64',
      '--destdir', posix(d), '--unknown-flag']);
    assert.notEqual(r.status, 0);
    assert.match(r.stderr, /unknown argument/);
  });

  console.log(`\n${passed} checks passed.`);
} finally {
  assert.equal(path.dirname(fs.realpathSync(temp)), tmpRoot);
  assert.ok(path.basename(temp).startsWith('ameos-overlay-test-'));
  fs.rmSync(temp, { recursive: true, force: true });
}
