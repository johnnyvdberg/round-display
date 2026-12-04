#!/usr/bin/env node
// Build self-contained knob-flash release folders + zips.
//
//   node scripts/release.mjs --targets "linux-x64 windows-x64" [--version v1.2.3] [--offline]
//
// Each dist/<target>/ contains:
//   knob-flash(.exe)   single executable (Bun runtime + Ink/React UI compiled in)
//   esptool/           Espressif's standalone esptool for that OS (no Python needed)
//   firmware/          factory images + prebuilt rev_probe.bin / knob_starter.bin (if built)
//   README.txt
// --offline: no esptool download and Ink left out (plain UI only). For local smoke tests.

import { execFileSync, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readdirSync, rmSync, statSync, chmodSync, copyFileSync, writeFileSync } from 'node:fs';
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
const ESPTOOL_ASSET = {
  'linux-x64': /linux-(amd64|x64)/i,
  'linux-arm64': /linux-(aarch64|arm64)/i,
  'windows-x64': /win(dows)?[-_]?(amd64|x64|64)/i,
  'darwin-x64': /mac(os)?[-_]?(amd64|x86_64|x64)/i,
  'darwin-arm64': /mac(os)?[-_]?arm64/i,
};

function arg(name, def) {
  const i = process.argv.indexOf(name);
  return i >= 0 ? process.argv[i + 1] : def;
}
const offline = process.argv.includes('--offline');
const targets = (arg('--targets', Object.keys(BUN_TARGET).join(' '))).split(/[\s,]+/).filter(Boolean);
const version = arg('--version', process.env.GITHUB_REF_NAME?.startsWith('v') ? process.env.GITHUB_REF_NAME : 'dev');

const sh = (cmd, args, opts = {}) => execFileSync(cmd, args, { stdio: 'inherit', ...opts });

async function fetchEsptool(target, dest) {
  const headers = { 'User-Agent': 'knob-flash-release', Accept: 'application/vnd.github+json' };
  if (process.env.GITHUB_TOKEN) headers.Authorization = `Bearer ${process.env.GITHUB_TOKEN}`;
  const rel = await (await fetch('https://api.github.com/repos/espressif/esptool/releases/latest', { headers })).json();
  const asset = (rel.assets || []).find((a) => ESPTOOL_ASSET[target].test(a.name) && /\.(zip|tar\.gz|tgz)$/i.test(a.name));
  if (!asset) throw new Error(`no esptool asset for ${target} in ${rel.tag_name}: ${(rel.assets || []).map((a) => a.name).join(', ')}`);
  console.log(`  esptool ${rel.tag_name}: ${asset.name}`);
  const tmp = join(tmpdir(), `esptool-${target}-${Date.now()}`);
  mkdirSync(tmp, { recursive: true });
  const file = join(tmp, asset.name);
  const res = await fetch(asset.browser_download_url, { headers: { 'User-Agent': headers['User-Agent'] } });
  if (!res.ok) throw new Error(`download failed: ${res.status}`);
  writeFileSync(file, Buffer.from(await res.arrayBuffer()));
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
  if (!home) throw new Error(`${want} not found inside ${asset.name}`);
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
    // Offline + host target: use the local Bun runtime (cross targets need a download).
    const targetArg = offline && t === host ? [] : [`--target=${BUN_TARGET[t]}`];
    const bunArgs = ['build', 'bin/knob-flash.mjs', '--compile', '--minify', ...targetArg,
      '--outfile', join(out, exe)];   // react-devtools-core resolves to stubs/ (see package.json)
    if (offline) bunArgs.push('--external', 'ink', '--external', '@inkjs/ui', '--external', 'react', '--external', 'react-devtools-core');
    sh('bun', bunArgs, { cwd: FLASHER });

    if (!offline) await fetchEsptool(t, join(out, 'esptool'));

    const fwOut = join(out, 'firmware');
    mkdirSync(fwOut);
    for (const f of readdirSync(join(REPO, 'firmware'))) {
      if (/\.(bin|md)$/i.test(f)) copyFileSync(join(REPO, 'firmware', f), join(fwOut, f));
    }
    writeFileSync(join(out, 'README.txt'), README);

    if (t.startsWith('darwin') && process.platform === 'darwin') {
      // Unsigned arm64 binaries are killed by macOS; an ad-hoc signature is enough to run.
      const sign = (p) => sh('codesign', ['--force', '--sign', '-', p]);
      sign(join(out, exe));
      if (existsSync(join(out, 'esptool'))) {
        for (const f of readdirSync(join(out, 'esptool'))) {
          const p = join(out, 'esptool', f);
          if (statSync(p).isFile() && (statSync(p).mode & 0o111)) sign(p);
        }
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
