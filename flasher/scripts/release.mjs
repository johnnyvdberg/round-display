#!/usr/bin/env node
// Build self-contained knob-flash release folders + zips.
//
//   node scripts/release.mjs --targets "linux-x64 windows-x64" [--version v1.2.3] [--no-ink | --offline]
//
// Each dist/<target>/ contains:
//   knob-flash(.exe)   single executable (Bun runtime + Ink/React UI compiled in)
//   esptool/           Espressif's standalone esptool for that OS (no Python needed)
//   firmware/          factory images + prebuilt rev_probe.bin / knob_starter.bin (if built)
//   README.txt
// --no-ink : Ink/React left out (plain-text UI). For machines without npm registry access.
// --offline: --no-ink and no esptool download either. For quick local smoke tests.

import { execFileSync, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readdirSync, rmSync, statSync, chmodSync, copyFileSync, writeFileSync, openSync, readSync, closeSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { tmpdir } from 'node:os';

const FLASHER = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const REPO = resolve(FLASHER, '..');
const DIST = join(REPO, 'dist');

const BUN_TARGET = {
  'linux-x64': 'bun-linux-x64-baseline',     // baseline = runs on CPUs without AVX2 too
  'linux-arm64': 'bun-linux-arm64',
  'windows-x64': 'bun-windows-x64-baseline',
  'darwin-x64': 'bun-darwin-x64',
  'darwin-arm64': 'bun-darwin-arm64',
};
// esptool is pinned so every build ships the same, tested version. Bump deliberately.
const ESPTOOL_VERSION = 'v5.7.0';
const ESPTOOL_ASSET = {
  'linux-x64': 'linux-amd64.tar.gz',
  'linux-arm64': 'linux-aarch64.tar.gz',
  'windows-x64': 'windows-amd64.zip',
  'darwin-x64': 'macos-amd64.tar.gz',
  'darwin-arm64': 'macos-arm64.tar.gz',
};

// Bun runtime archives on GitHub (fallback when Bun can't download targets from npm).
const BUN_ASSET = {
  'linux-x64': 'bun-linux-x64-baseline', 'linux-arm64': 'bun-linux-aarch64',
  'windows-x64': 'bun-windows-x64-baseline', 'darwin-x64': 'bun-darwin-x64', 'darwin-arm64': 'bun-darwin-aarch64',
};

function bunRuntimeFromGithub(t) {
  const ver = execFileSync('bun', ['--version'], { encoding: 'utf8' }).trim();
  const dir = join(tmpdir(), `bun-rt-${ver}-${t}`);
  const exe = join(dir, BUN_ASSET[t], t.startsWith('windows') ? 'bun.exe' : 'bun');
  if (existsSync(exe)) return exe;
  mkdirSync(dir, { recursive: true });
  const zip = join(dir, 'rt.zip');
  const url = `https://github.com/oven-sh/bun/releases/download/bun-v${ver}/${BUN_ASSET[t]}.zip`;
  console.log(`  fetching Bun runtime ${BUN_ASSET[t]} v${ver} from GitHub`);
  sh('curl', ['-sSfL', '-o', zip, url]);
  sh('unzip', ['-qo', zip, '-d', dir]);
  return exe;
}

function arg(name, def) {
  const i = process.argv.indexOf(name);
  return i >= 0 ? process.argv[i + 1] : def;
}
const offline = process.argv.includes('--offline');                 // no esptool, no Ink
const noInk = offline || process.argv.includes('--no-ink');           // plain-text UI only
const targets = (arg('--targets', Object.keys(BUN_TARGET).join(' '))).split(/[\s,]+/).filter(Boolean);
const version = arg('--version', process.env.GITHUB_REF_NAME?.startsWith('v') ? process.env.GITHUB_REF_NAME : 'dev');

const sh = (cmd, args, opts = {}) => execFileSync(cmd, args, { stdio: 'inherit', ...opts });

async function download(url, file) {
  try {
    const res = await fetch(url, { headers: { 'User-Agent': 'knob-flash-release' } });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    writeFileSync(file, Buffer.from(await res.arrayBuffer()));
  } catch {
    sh('curl', ['-sSfL', '-o', file, url]);          /* honours HTTPS_PROXY */
  }
}

// a macOS executable or library (thin or universal), by its magic number
function isMachO(p) {
  const b = Buffer.alloc(4);
  const fd = openSync(p, 'r');
  try { readSync(fd, b, 0, 4, 0); } finally { closeSync(fd); }
  return [0xfeedfacf, 0xcffaedfe, 0xfeedface, 0xcefaedfe, 0xcafebabe, 0xbebafeca].includes(b.readUInt32BE(0));
}

// what signs macOS binaries here: Apple's codesign on a Mac, else rcodesign (RCODESIGN or PATH)
function macSigner() {
  if (process.platform === 'darwin') return 'codesign';
  const rc = process.env.RCODESIGN || 'rcodesign';
  return spawnSync(rc, ['--version'], { stdio: 'ignore' }).status === 0 ? rc : null;
}

async function fetchEsptool(target, dest) {
  const name = `esptool-${ESPTOOL_VERSION}-${ESPTOOL_ASSET[target]}`;
  const url = `https://github.com/espressif/esptool/releases/download/${ESPTOOL_VERSION}/${name}`;
  console.log(`  esptool ${ESPTOOL_VERSION}: ${name}`);
  const tmp = join(tmpdir(), `esptool-${target}-${Date.now()}`);
  mkdirSync(tmp, { recursive: true });
  const file = join(tmp, name);
  await download(url, file);
  const ex = join(tmp, 'x');
  mkdirSync(ex);
  if (/\.zip$/i.test(file)) sh('unzip', ['-q', file, '-d', ex]);
  else sh('tar', ['-xzf', file, '-C', ex]);
  // Find the folder holding the esptool executable and copy its whole contents.
  const want = target.startsWith('windows') ? 'esptool.exe' : 'esptool';
  const find = (d) => {
    for (const e of readdirSync(d, { withFileTypes: true })) {
      if (e.isFile() && e.name === want) return d;
      if (e.isDirectory()) { const r = find(join(d, e.name)); if (r) return r; }
    }
    return null;
  };
  const home = find(ex);
  if (!home) throw new Error(`${want} not found inside ${name}`);
  cpSync(home, dest, { recursive: true });
  for (const f of readdirSync(dest)) {
    const p = join(dest, f);
    if (statSync(p).isFile() && !target.startsWith('windows') && !/\.(txt|md|json|html)$/i.test(f)) chmodSync(p, 0o755);
  }
}

const README = `knob-flash ${version}: flasher for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8
=====================================================================

Start it and follow the menu. It identifies the chips, backs up before
every write, refuses wrong images and verifies every write.

  Windows : double-click knob-flash.exe (SmartScreen: "More info" -> "Run anyway")
  macOS   : in Terminal, in this folder:  xattr -dr com.apple.quarantine . && ./knob-flash
  Linux   : ./knob-flash   (first time: sudo usermod -aG dialout $USER, then log out/in)

Commands (optional):
  knob-flash identify            identify both chips (you flip the USB-C plug once)
  knob-flash probe               flash + run the hardware revision probe
  knob-flash starter             flash the knob_starter demo
  knob-flash image s3 <file>     flash a complete image (factory restore / backup)
  knob-flash monitor             show the ESP32-S3 serial output (--log file to save it)
  knob-flash coproc-sleep        park the ESP32 co-processor (saves battery, no BT speaker)
  knob-flash --help              everything else

The knob has ONE USB-C port. The plug orientation selects which chip you talk to:
the program tells you when to flip it.

Keep the esptool/ and firmware/ folders next to knob-flash. Backups go to backups/.
`;

async function main() {
  mkdirSync(DIST, { recursive: true });
  for (const t of targets) {
    if (!BUN_TARGET[t]) throw new Error(`unknown target ${t}; use ${Object.keys(BUN_TARGET).join(', ')}`);
    console.log(`\n== ${t}`);
    const out = join(DIST, t);
    rmSync(out, { recursive: true, force: true });
    mkdirSync(out, { recursive: true });
    const exe = t.startsWith('windows') ? 'knob-flash.exe' : 'knob-flash';
    const host = `${process.platform === 'win32' ? 'windows' : process.platform}-${process.arch}`;
    // Offline + host target: use the local Bun runtime as-is (no download at all).
    const targetArg = offline && t === host ? [] : [`--target=${BUN_TARGET[t]}`];
    const bunArgs = ['build', 'bin/knob-flash.mjs', '--compile', '--minify', ...targetArg,
      '--outfile', join(out, exe)];   // react-devtools-core resolves to stubs/ (see package.json)
    if (noInk) bunArgs.push('--external', 'ink', '--external', '@inkjs/ui', '--external', 'react', '--external', 'react-devtools-core');
    try {
      sh('bun', bunArgs, { cwd: FLASHER });
    } catch {
      // Bun downloads cross-target runtimes from npm; without npm access use the GitHub release.
      const rt = bunRuntimeFromGithub(t);
      sh('bun', [...bunArgs, `--compile-executable-path=${rt}`], { cwd: FLASHER });
    }

    if (!offline) await fetchEsptool(t, join(out, 'esptool'));

    const fwOut = join(out, 'firmware');
    mkdirSync(fwOut);
    for (const f of readdirSync(join(REPO, 'firmware'))) {
      if (/\.(bin|md)$/i.test(f)) copyFileSync(join(REPO, 'firmware', f), join(fwOut, f));
    }
    writeFileSync(join(out, 'README.txt'), README);

    if (t.startsWith('darwin')) {
      // Unsigned arm64 binaries are killed by macOS; an ad-hoc signature is enough to run. Bun's
      // own can't be relied on (its x64 one doesn't match what it appends), so sign again: with Apple's codesign on a Mac,
      // elsewhere with rcodesign (apple-codesign), which makes the same ad-hoc signature.
      const signer = macSigner();
      const sign = (p, id) => signer === 'codesign' ? sh('codesign', ['--force', '--sign', '-', p])
        : sh(signer, ['sign', '--binary-identifier', id, p], { stdio: ['ignore', 'ignore', 'inherit'] });
      if (signer) {
        sign(join(out, exe), 'knob-flash');
        if (existsSync(join(out, 'esptool'))) {
          for (const f of readdirSync(join(out, 'esptool'))) {
            const p = join(out, 'esptool', f);
            if (statSync(p).isFile() && isMachO(p)) sign(p, f);
          }
        }
      } else if (process.env.CI) {
        throw new Error('no codesign or rcodesign to sign the macOS binaries: macOS would kill them');
      } else {
        console.warn('  NOT SIGNED (no codesign or rcodesign): Apple Silicon Macs will kill it');
      }
    }

    // Smoke test when the binary can run on this machine.
    if (host === t) {
      const r = spawnSync(join(out, exe), ['--help'], { encoding: 'utf8' });
      if (r.status !== 0) {
        throw new Error(`smoke test failed (exit ${r.status}, signal ${r.signal}):\n${r.stdout}\n${r.stderr}`);
      }
      if (!offline) sh(join(out, 'esptool', exe.replace('knob-flash', 'esptool')), ['version']);
      console.log('  smoke test OK');
    }

    const zip = join(DIST, `knob-flash-${version}-${t}.zip`);
    rmSync(zip, { force: true });
    sh('zip', ['-qr', zip, '.'], { cwd: out });
    console.log(`  -> ${zip}`);
  }
}

main().catch((e) => { console.error(e.message); process.exit(1); });
