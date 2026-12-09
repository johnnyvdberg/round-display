// Thin, version-aware wrapper around esptool (v4 "esptool.py" and v5 "esptool").
// Never writes anything unless asked to; every call passes --chip explicitly so esptool itself
// refuses to touch the wrong chip ("This chip is ESP32, not ESP32-S3").

import { spawn } from 'node:child_process';
import { existsSync } from 'node:fs';
import { join } from 'node:path';
import { classifyChipName } from './targets.mjs';
import { BUNDLED_ESPTOOL_DIR } from './paths.mjs';

const IS_WIN = process.platform === 'win32';

/** Run a command, stream lines to onLine, resolve {code, out}. Never rejects on exit code. */
export function run(cmd, args, { cwd, onLine, timeoutMs = 0, env } = {}) {
  return new Promise((resolve) => {
    let out = '';
    let buf = '';
    let child;
    try {
      child = spawn(cmd, args, { cwd, env: { ...process.env, ...env }, windowsHide: true });
    } catch (e) {
      resolve({ code: -1, out: String(e), spawnError: true });
      return;
    }
    let timer = null;
    if (timeoutMs) timer = setTimeout(() => child.kill(), timeoutMs);
    const feed = (chunk) => {
      const s = chunk.toString();
      out += s;
      buf += s;
      // esptool progress uses \r; treat it as a line break so progress is live
      const parts = buf.split(/\r\n|\r|\n/);
      buf = parts.pop();
      for (const p of parts) if (p.trim() && onLine) onLine(p);
    };
    child.stdout.on('data', feed);
    child.stderr.on('data', feed);
    child.on('error', (e) => {
      if (timer) clearTimeout(timer);
      resolve({ code: -1, out: out + String(e), spawnError: true });
    });
    child.on('close', (code) => {
      if (timer) clearTimeout(timer);
      if (buf.trim() && onLine) onLine(buf);
      resolve({ code: code ?? -1, out });
    });
  });
}

/**
 * Find a working esptool. Order: $KNOB_ESPTOOL (tests / custom), `esptool` (v5),
 * `esptool.py` (v4), then `python -m esptool` variants.
 * Returns { cmd, pre: [], version: {major, minor, text}, python: cmd|null }.
 */
export async function findEsptool() {
  const candidates = [];
  // 1. Standalone esptool shipped next to the binary (release zips): no Python needed.
  const bundled = join(BUNDLED_ESPTOOL_DIR, IS_WIN ? 'esptool.exe' : 'esptool');
  if (!process.env.KNOB_ESPTOOL && existsSync(bundled)) candidates.push({ cmd: bundled, pre: [], python: null, bundled: true });
  if (process.env.KNOB_ESPTOOL) {
    const [cmd, ...pre] = process.env.KNOB_ESPTOOL.split(' ');
    candidates.push({ cmd, pre, python: process.env.KNOB_PYTHON || null });
  }
  candidates.push({ cmd: 'esptool', pre: [], python: null });
  candidates.push({ cmd: 'esptool.py', pre: [], python: null });
  for (const py of IS_WIN ? ['py', 'python', 'python3'] : ['python3', 'python']) {
    candidates.push({ cmd: py, pre: ['-m', 'esptool'], python: py });
  }
  for (const c of candidates) {
    const r = await run(c.cmd, [...c.pre, 'version'], { timeoutMs: 15000 });
    const m = /esptool(?:\.py)?\s+v?(\d+)\.(\d+)(?:\.(\d+))?/i.exec(r.out);
    if (r.code === 0 && m) {
      return { ...c, version: { major: +m[1], minor: +m[2], text: m[0] } };
    }
  }
  return null;
}

/** v5 renamed commands to kebab-case; v4 only knows snake_case. */
export function cmdName(esp, snake) {
  return esp.version.major >= 5 ? snake.replace(/_/g, '-') : snake;
}

function base(esp, chipArg, port, baud) {
  const a = [...esp.pre, '--chip', chipArg, '--port', port];
  if (baud) a.push('--baud', String(baud));
  return a;
}

/** Parse chip, MAC and flash size from esptool output (v4 and v5 wording). */
export function parseIdentity(out) {
  const chip =
    /Chip is (.+)/.exec(out)?.[1] ??
    /Chip type:\s+(.+)/.exec(out)?.[1] ??
    /Connected to (ESP32[\w-]*)/.exec(out)?.[1] ??
    /Detecting chip type\.*\s*(ESP32[\w-]*)/.exec(out)?.[1] ??
    null;
  const mac = /MAC:\s+([0-9a-f]{2}(?::[0-9a-f]{2}){5})/i.exec(out)?.[1]?.toLowerCase() ?? null;
  const fs = /Detected flash size:\s*(\d+)\s*([KM])B/i.exec(out);
  const flashBytes = fs ? +fs[1] * (fs[2].toUpperCase() === 'M' ? 1024 * 1024 : 1024) : null;
  const wrongChip = /This chip is (ESP32[\w-]*),? not (ESP32[\w-]*)/i.exec(out);
  return {
    chipName: chip ? chip.trim() : wrongChip ? wrongChip[1] : null,
    target: classifyChipName(chip ?? wrongChip?.[1]),
    mac,
    flashBytes,
  };
}

/**
 * Identify whatever is on `port` without assuming a chip (uses --chip auto). Read-only.
 * Returns { ok, chipName, target, mac, flashBytes, out, failure }.
 */
export async function identify(esp, port) {
  const args = [...esp.pre, '--chip', 'auto', '--port', port, cmdName(esp, 'flash_id')];
  const r = await run(esp.cmd, args, { timeoutMs: 45000 });
  const id = parseIdentity(r.out);
  let failure = null;
  if (!id.target) {
    if (/Failed to connect|No serial data received|Timed out waiting for packet/i.test(r.out)) failure = 'no-response';
    else if (process.platform === 'linux' && /Permission denied|Errno 13/i.test(r.out)) failure = 'no-permission';
    else if (/Permission denied|PermissionError|Access is denied|could not open port|Resource busy|port is busy/i.test(r.out)) failure = 'port-busy';
    else failure = 'unknown';
  }
  return { ok: !!id.target, ...id, out: r.out, failure };
}

/** Parse "(42 %)" / "42.5%" style progress. */
export function parseProgress(line) {
  const m = /(\d{1,3}(?:\.\d+)?)\s?%/.exec(line);
  return m ? Math.min(100, parseFloat(m[1])) : null;
}

/** Read `size` bytes from `offset` into outFile. esptool's stub checks the read with MD5 itself. */
export async function readFlash(esp, target, port, { offset = 0, size, outFile, baud }, onProgress) {
  const args = [...base(esp, target.chipArg, port, baud ?? target.defaultBaud), cmdName(esp, 'read_flash'),
    '0x' + offset.toString(16), '0x' + size.toString(16), outFile];
  return run(esp.cmd, args, { onLine: (l) => { const p = parseProgress(l); if (p !== null) onProgress?.(p, l); } });
}

/**
 * Write: either a single full image at 0x0 or an IDF build (flasher_args.json).
 * esptool verifies every region by MD5 after writing ("Hash of data verified").
 */
export async function writeFlash(esp, target, port, { files, extraArgs = [], cwd, baud }, onProgress) {
  const args = [...base(esp, target.chipArg, port, baud ?? target.defaultBaud),
    '--before', esp.version.major >= 5 ? 'default-reset' : 'default_reset',
    '--after', esp.version.major >= 5 ? 'hard-reset' : 'hard_reset',
    cmdName(esp, 'write_flash'), ...extraArgs];
  for (const [offset, file] of files) args.push(offset, file);
  const r = await run(esp.cmd, args, { cwd, onLine: (l) => { const p = parseProgress(l); if (p !== null) onProgress?.(p, l); } });
  const verified = (r.out.match(/Hash of data verified/gi) || []).length;
  return { ...r, verified, expectedVerified: files.length };
}

/**
 * Compare regions of the chip's flash with files, by MD5 computed on the chip (nothing bulk is
 * read back, so it is fast and unaffected by flaky USB-UART bridges). Read-only.
 * regions: [[offset, file], ...]. Returns { code, out, results: [true|false|null per region] }.
 */
export async function verifyFlash(esp, target, port, regions, onProgress) {
  const args = [...base(esp, target.chipArg, port, target.defaultBaud), cmdName(esp, 'verify_flash')];
  for (const [offset, file] of regions) args.push('0x' + offset.toString(16), file);
  let seen = 0;
  const r = await run(esp.cmd, args, {
    timeoutMs: 10 * 60 * 1000,
    onLine: (l) => { if (/^Verifying 0x/i.test(l.trim())) onProgress?.((seen++ / regions.length) * 100, l); },
  });
  // v5: "Verification successful (digest matched)." / "Verification failed (digest mismatch)."
  // v4: "-- verify OK (digest matched)" / "-- verify FAILED (digest mismatch)"
  const verdicts = [...r.out.matchAll(/Verification successful|verify OK|Verification failed \(digest|verify FAILED/gi)]
    .map((m) => /successful|OK/i.test(m[0]));
  return { ...r, results: regions.map((_, i) => verdicts[i] ?? null) };
}

export function commandLine(esp, args) {
  return [esp.cmd, ...args].join(' ');
}
