// Verify full-flash backups, at two levels:
//
//   1. File check (no knob needed): right size for the chip, and every part that carries its own
//      checksum is intact: the bootloader and each app (XOR checksum + SHA-256 appended by
//      ESP-IDF) and the partition table (MD5 entry). Data partitions (NVS, PHY data, OTA data)
//      have no checksum of their own and are only listed.
//   2. Compare with the chip (read-only): esptool computes an MD5 of each region on the chip and
//      compares it with the same region of the backup. Only the digests cross the USB cable.

import { readFileSync, writeFileSync, mkdtempSync, rmSync, existsSync, readdirSync, statSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { join, basename } from 'node:path';
import { tmpdir } from 'node:os';
import { TARGETS } from './targets.mjs';
import { findAppDesc } from './image.mjs';
import { verifyFlash } from './esptool.mjs';
import { preflight, acquire, FlashError } from './engine.mjs';

const PT_OFFSET = 0x8000;
const PT_SIZE = 0xc00;
const IMAGE_MAGIC = 0xe9;

const kb = (b) => (b >= 1048576 && b % 1048576 === 0 ? `${b / 1048576} MB` : `${Math.round(b / 1024)} KB`);
const hex = (n) => '0x' + n.toString(16).padStart(6, '0');

/** "esp32_b48a0a1adfd0_2026-12-09-13-01-13.bin" -> { target, mac, date } (or nulls). */
export function parseBackupName(file) {
  const m = /^(s3|esp32)_([0-9a-f]{12})_(\d{4}-\d\d-\d\d)-(\d\d)-(\d\d)-(\d\d)\.bin$/i.exec(basename(file));
  if (!m) return { target: null, mac: null, date: null };
  return {
    target: m[1].toLowerCase(),
    mac: m[2].toLowerCase().match(/../g).join(':'),
    date: new Date(`${m[3]}T${m[4]}:${m[5]}:${m[6]}Z`),
  };
}

/** Backups in `dir`, newest first. */
export function listBackups(dir) {
  if (!existsSync(dir)) return [];
  return readdirSync(dir)
    .filter((f) => f.toLowerCase().endsWith('.bin'))
    .map((f) => ({ file: join(dir, f), ...parseBackupName(f), size: statSync(join(dir, f)).size, mtime: statSync(join(dir, f)).mtimeMs }))
    .sort((a, b) => b.mtime - a.mtime);
}

/**
 * Check one ESP-IDF image (bootloader or app) starting at `start`.
 * Returns { ok, empty, length, chipId, problem }.
 */
export function checkEspImage(buf, start, limit = buf.length) {
  limit = Math.min(limit, buf.length);
  if (start + 24 > limit) return { ok: false, problem: 'missing: the file ends before it' };
  if (buf[start] === 0xff && buf.subarray(start, Math.min(limit, start + 4096)).every((b) => b === 0xff)) {
    return { ok: true, empty: true };
  }
  if (buf[start] !== IMAGE_MAGIC) return { ok: false, problem: `no image header (byte 0x${buf[start].toString(16)})` };
  const segments = buf[start + 1];
  const chipId = buf.readUInt16LE(start + 12);
  const hashAppended = buf[start + 23] === 1;
  if (segments === 0 || segments > 16) return { ok: false, chipId, problem: `implausible segment count ${segments}` };
  let pos = start + 24;
  let sum = 0xef;
  for (let i = 0; i < segments; i++) {
    if (pos + 8 > limit) return { ok: false, chipId, problem: `segment ${i} header runs past the end` };
    const len = buf.readUInt32LE(pos + 4);
    pos += 8;
    if (pos + len > limit) return { ok: false, chipId, problem: `segment ${i} (${len} bytes) runs past the end` };
    for (let k = pos; k < pos + len; k++) sum ^= buf[k];
    pos += len;
  }
  // Pad so the checksum byte is the last byte of a 16-byte block.
  pos += 15 - ((pos - start) % 16);
  if (pos >= limit) return { ok: false, chipId, problem: 'checksum byte missing' };
  if (buf[pos] !== sum) return { ok: false, chipId, problem: `checksum mismatch (stored 0x${buf[pos].toString(16)}, computed 0x${sum.toString(16)})` };
  pos += 1;
  if (hashAppended) {
    if (pos + 32 > limit) return { ok: false, chipId, problem: 'SHA-256 missing' };
    const want = buf.subarray(pos, pos + 32);
    const got = createHash('sha256').update(buf.subarray(start, pos)).digest();
    if (!got.equals(want)) return { ok: false, chipId, problem: 'SHA-256 mismatch' };
    pos += 32;
  }
  return { ok: true, length: pos - start, chipId, hashed: hashAppended };
}

/** Parse the partition table at 0x8000. Returns { entries, md5: true|false|null, problem }. */
export function parsePartitionTable(buf) {
  const entries = [];
  if (buf.length < PT_OFFSET + PT_SIZE) return { entries, md5: null, problem: 'file too short for a partition table' };
  for (let i = 0; i < PT_SIZE / 32; i++) {
    const e = PT_OFFSET + i * 32;
    const magic = buf.readUInt16LE(e);
    if (magic === 0x50aa) {
      entries.push({
        type: buf[e + 2], subtype: buf[e + 3],
        offset: buf.readUInt32LE(e + 4), size: buf.readUInt32LE(e + 8),
        label: buf.subarray(e + 12, e + 28).toString('latin1').replace(/\0.*$/s, ''),
      });
    } else if (magic === 0xebeb) {
      const want = buf.subarray(e + 16, e + 32);
      const got = createHash('md5').update(buf.subarray(PT_OFFSET, e)).digest();
      return { entries, md5: got.equals(want) };
    } else if (magic === 0xffff) {
      break;
    } else {
      return { entries, md5: null, problem: `entry ${i} is corrupt (magic 0x${magic.toString(16)})` };
    }
  }
  if (!entries.length) return { entries, md5: null, problem: 'no partition table at 0x8000' };
  return { entries, md5: null };
}

const DATA_KIND = { 0: 'OTA data', 1: 'PHY data', 2: 'NVS', 3: 'core dump', 4: 'NVS keys', 0x81: 'FAT', 0x82: 'SPIFFS', 0x83: 'LittleFS' };

/**
 * Check a backup file without the knob. Returns
 * { file, target, mac, size, problems: [], regions: [{ label, offset, size, kind, status, note }] }
 * where status is 'ok' | 'empty' | 'bad' | 'unchecked' (no checksum to check).
 */
export function checkBackupFile(file) {
  const name = parseBackupName(file);
  const buf = readFileSync(file);
  const problems = [];
  const regions = [];
  let target = name.target;

  // Which chip: the name says it; the bootloader confirms it.
  const byBoot = Object.values(TARGETS).find((t) => buf.length > t.bootloaderOffset + 24 &&
    buf[t.bootloaderOffset] === IMAGE_MAGIC && buf.readUInt16LE(t.bootloaderOffset + 12) === t.imageChipId);
  if (!target) target = byBoot?.key ?? null;
  if (!target) return { file, ...name, size: buf.length, problems: ['not a backup of either chip: no bootloader found'], regions };
  const t = TARGETS[target];
  if (byBoot && byBoot.key !== target) problems.push(`the name says ${t.short}, but the bootloader inside is for ${byBoot.short}`);
  if (buf.length !== t.expectedFlashBytes) {
    problems.push(`${kb(buf.length)}, but a full ${t.short} backup is ${kb(t.expectedFlashBytes)}`);
  }

  const boot = checkEspImage(buf, t.bootloaderOffset, PT_OFFSET);
  regions.push({ label: 'bootloader', offset: 0, size: PT_OFFSET, kind: 'bootloader',
    status: boot.ok && !boot.empty ? 'ok' : 'bad',
    note: boot.empty ? 'erased: no bootloader' : boot.ok ? (boot.hashed ? 'checksum + SHA-256 OK' : 'checksum OK') : boot.problem });
  if (boot.ok && !boot.empty && boot.chipId !== t.imageChipId) {
    regions.at(-1).status = 'bad'; regions.at(-1).note = `built for another chip (id ${boot.chipId})`;
  }

  const pt = parsePartitionTable(buf);
  regions.push({ label: 'partition table', offset: PT_OFFSET, size: 0x1000, kind: 'partition table',
    status: pt.problem || pt.md5 === false ? 'bad' : pt.md5 ? 'ok' : 'unchecked',
    note: pt.problem ?? (pt.md5 === false ? 'MD5 mismatch' : pt.md5 ? `${pt.entries.length} partitions, MD5 OK` : `${pt.entries.length} partitions (no MD5 entry)`) });

  let end = PT_OFFSET + 0x1000;
  for (const p of [...pt.entries].sort((a, b) => a.offset - b.offset)) {
    if (p.offset > end) regions.push({ label: '(unpartitioned)', offset: end, size: p.offset - end, kind: 'gap', status: 'unchecked', note: '' });
    const r = { label: p.label || '?', offset: p.offset, size: p.size };
    if (p.offset + p.size > buf.length) {
      Object.assign(r, { kind: p.type === 0 ? 'app' : 'data', status: 'bad', note: 'runs past the end of the file' });
    } else if (p.type === 0) {
      const img = checkEspImage(buf, p.offset, p.offset + p.size);
      const app = img.ok && !img.empty ? findAppDesc(buf.subarray(p.offset, p.offset + Math.min(p.size, 0x1000))) : null;
      Object.assign(r, { kind: 'app', status: img.empty ? 'empty' : img.ok ? 'ok' : 'bad',
        note: img.empty ? 'empty slot' : img.ok
          ? `${app ? `${app.project} ${app.version} (${app.date}), ` : ''}${img.hashed ? 'checksum + SHA-256 OK' : 'checksum OK'}`
          : img.problem });
      if (img.ok && !img.empty && img.chipId !== t.imageChipId) Object.assign(r, { status: 'bad', note: `built for another chip (id ${img.chipId})` });
    } else {
      Object.assign(r, { kind: DATA_KIND[p.subtype] ?? 'data', status: 'unchecked', note: '' });
    }
    regions.push(r);
    end = Math.max(end, p.offset + p.size);
  }
  if (pt.entries.length && end < buf.length) regions.push({ label: '(unpartitioned)', offset: end, size: buf.length - end, kind: 'gap', status: 'unchecked', note: '' });
  for (const r of regions) if (r.status === 'bad') problems.push(`${r.label} at ${hex(r.offset)}: ${r.note}`);
  if (!regions.some((r) => r.kind === 'app' && r.status === 'ok')) problems.push('no intact app in any app partition');
  return { file, target, mac: name.mac, date: name.date, size: buf.length, problems, regions };
}

function regionTable(regions, chip) {
  const mark = { ok: '✔', empty: '·', bad: '✘', unchecked: ' ' };
  return 'Regions:\n' + regions.map((r) => {
    const c = chip ? (r.chip === true ? '  same on chip' : r.chip === false ? '  DIFFERS on chip' : '  (not compared)') : '';
    return `  ${mark[r.status]} ${hex(r.offset)} ${kb(r.size).padStart(8)}  ${r.label.padEnd(16)} ${(r.kind ?? '').padEnd(15)} ${r.note}${c}`;
  }).join('\n');
}

/** Why a region may differ on the chip without the backup being wrong. */
function explainDiff(r) {
  if (['NVS', 'OTA data', 'PHY data', 'core dump', 'NVS keys', 'FAT', 'SPIFFS', 'LittleFS', 'data'].includes(r.kind)) {
    return 'data the firmware changes while it runs (settings, pairings, calibration): expected';
  }
  if (r.kind === 'gap') return 'outside every partition: usually leftovers, harmless';
  return 'different firmware is on the chip now (flashed since this backup)';
}

// ------------------------------------------------------------------ jobs ----

/** File check of every backup in `dir`. */
export async function jobVerifyAllFiles(ctx, dir) {
  const { ui } = ctx;
  const all = listBackups(dir);
  if (!all.length) throw new FlashError(`no backups in ${dir}`);
  ui.step(`Check ${all.length} backup file(s)`);
  let bad = 0;
  for (const b of all) {
    const r = checkBackupFile(b.file);
    const label = `${basename(b.file)}  (${r.target ? TARGETS[r.target].short : '?'}, ${kb(r.size)})`;
    if (r.problems.length) { bad++; ui.error(`${label}\n    - ${r.problems.join('\n    - ')}`); }
    else ui.success(label);
  }
  if (bad) throw new FlashError(`${bad} of ${all.length} backup file(s) failed the check.`);
  ui.success(`All ${all.length} backup files are intact.`);
  return { checked: all.length };
}

/**
 * Check one backup file, then (unless offline) compare it with the chip it came from.
 * compare: true | false | 'ask'
 */
export async function jobVerifyBackup(ctx, file, { compare = true } = {}) {
  const { ui } = ctx;
  if (!existsSync(file)) throw new FlashError(`no such file: ${file}`);
  ui.step('Check the backup file');
  const r = checkBackupFile(file);
  const t = r.target ? TARGETS[r.target] : null;
  ui.info(`${file}\n  ${t?.short ?? 'unknown chip'}${r.mac ? `, MAC ${r.mac}` : ''}${r.date ? `, made ${r.date.toLocaleString()}` : ''}, ${kb(r.size)}`);
  if (r.regions.length) ui.info(regionTable(r.regions, false));
  if (r.problems.length) throw new FlashError(`This backup is damaged or incomplete; do not restore it:\n  - ${r.problems.join('\n  - ')}`);
  ui.success('File check passed: bootloader, partition table and apps are intact.');

  if (compare === 'ask') {
    compare = await ui.confirm(`Also compare it with the ${t.short} itself? It only reads (MD5 per region) and takes about a minute.`);
  }
  if (!compare) return { file, check: r };

  await preflight(ctx);
  const { port, id } = await acquire(ctx, r.target);
  if (r.mac && id.mac && r.mac !== id.mac) {
    throw new FlashError(`This backup is from the ${t.short} with MAC ${r.mac}, but the connected one is ${id.mac}.\n` +
      'Comparing them would say nothing about the backup. Connect the knob it came from.');
  }
  ui.step(`Compare with the ${t.short}`);
  if (ctx.dryRun) { ui.info(`[dry-run] would compare ${r.regions.length} regions with the chip on ${port}`); return { file, check: r }; }
  const buf = readFileSync(file);
  const dir = mkdtempSync(join(tmpdir(), 'knob-verify-'));
  let v;
  try {
    const pieces = r.regions.map((g, i) => {
      const f = join(dir, `${i}.bin`);
      writeFileSync(f, buf.subarray(g.offset, Math.min(buf.length, g.offset + g.size)));
      return [g.offset, f];
    });
    v = await verifyFlash(ctx.esp, t, port, pieces, (p) => ui.progress(p, 'Comparing'));
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
  if (v.results.every((x) => x === null)) {
    throw new FlashError(`Could not compare with the chip.\n${v.out.split(/\r?\n/).filter((l) => l.trim()).slice(-8).join('\n')}`);
  }
  r.regions.forEach((g, i) => { g.chip = v.results[i]; });
  ui.progress(100, 'Comparing');
  ui.info(regionTable(r.regions, true));
  const diff = r.regions.filter((g) => g.chip === false);
  const missing = r.regions.filter((g) => g.chip === null);
  if (!diff.length && !missing.length) {
    ui.success('The chip holds exactly what is in this backup: it is a perfect copy.');
  } else {
    if (diff.length) ui.warn(`Differs from the chip now:\n${diff.map((g) => `  - ${g.label}: ${explainDiff(g)}`).join('\n')}`);
    if (missing.length) ui.warn(`Not compared: ${missing.map((g) => g.label).join(', ')}`);
    const same = r.regions.filter((g) => g.chip === true && g.status === 'ok').map((g) => g.label);
    if (same.length) ui.success(`Identical on the chip: ${same.join(', ')}.`);
  }
  return { file, check: r, port };
}
