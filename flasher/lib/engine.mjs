// The flashing workflow. UI-agnostic: talks to the user only through the `ui` object, which the
// Ink front-end and the plain-text front-end both implement:
//
//   ui.step(label)                 start a named step (checklist)
//   ui.info/warn/error/success(m)  messages
//   ui.waiting(m)                  "spinner" text while polling
//   ui.progress(pct, label)        0..100
//   ui.confirm(question) -> bool
//   ui.choose(question, [{label, value, hint}]) -> value
//
// Safety rules enforced here (not in the UI):
//   1. The chip on the port is identified (read-only) before anything else, every time.
//   2. Every image is checked for chip type and completeness against that chip before writing.
//   3. A full flash backup of that chip exists before the first write (per chip MAC).
//   4. esptool is always called with an explicit --chip, so it refuses a mismatched chip itself.
//   5. Success requires esptool's MD5 "Hash of data verified" for every written region.

import { TARGETS, otherTarget } from './targets.mjs';
import { findEsptool, identify, readFlash, writeFlash, cmdName, commandLine } from './esptool.mjs';
import { listPorts } from './ports.mjs';
import { checkImageForTarget, inspectImage, readIdfBuild } from './image.mjs';
import { statSync, rmSync, readFileSync, appendFileSync, renameSync, mkdtempSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { parsePartitionTable } from './verify.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const mb = (b) => `${(b / 1048576).toFixed(b % 1048576 ? 1 : 0)} MB`;

export class FlashError extends Error {}

export async function preflight(ctx) {
  const { ui } = ctx;
  ui.step('Check tools');
  const esp = await findEsptool();
  if (!esp) {
    throw new FlashError(
      'esptool not found. The release zip ships it in the esptool/ folder next to knob-flash;\n' +
      'keep that folder together with the program. When running from source instead:\n' +
      '  python -m pip install --upgrade esptool');
  }
  if (esp.version.major < 4) throw new FlashError(`${esp.version.text} is too old; need esptool 4.x or 5.x`);
  ui.info(`Using ${esp.version.text}${esp.bundled ? ' (bundled)' : ` (${[esp.cmd, ...esp.pre].join(' ')})`}`);
  ctx.esp = esp;
  return esp;
}

/**
 * Wait until the wanted chip is on a port. Guides the user through the USB-C flip.
 * Returns { port, id } where id = { chipName, target, mac, flashBytes }.
 */
export async function acquire(ctx, key) {
  const { ui, esp } = ctx;
  const t = TARGETS[key];
  const other = otherTarget(key);
  ui.step(`Connect ${t.short}`);
  const deadline = Date.now() + (ctx.waitMs ?? 5 * 60 * 1000);
  let lastSig = null;
  let lastProbe = 0;
  let told = '';
  const tell = (kind, msg) => { if (told !== msg) { told = msg; ui[kind](msg); } };

  while (Date.now() < deadline) {
    if (ctx.aborted) throw new FlashError('cancelled');
    const ports = ctx.port ? [{ device: ctx.port, usbId: null, desc: '' }] : await listPorts(esp, { allPorts: ctx.allPorts });
    const sig = ports.map((p) => `${p.device}#${p.usbId}`).join(',');

    if (!ports.length) {
      ui.waiting(`Plug the knob in with a USB-C DATA cable. Waiting for ${t.short}…`);
      lastSig = sig;
      await sleep(1000);
      continue;
    }
    if (sig === lastSig && Date.now() - lastProbe < 4000) { await sleep(700); continue; }
    lastSig = sig;
    lastProbe = Date.now();

    let sawOther = null;
    const failures = [];
    for (const p of ports) {
      ui.waiting(`Identifying the chip on ${p.device}${p.usbId ? ` (USB ${p.usbId})` : ''}…`);
      const r = await identify(esp, p.device);
      if (r.ok) {
        const board = ctx.profile?.remember(r.target, r.mac, r.chipName);
        if (r.target === key) {
          ui.success(`${t.short} found on ${p.device}: ${r.chipName}, MAC ${r.mac}` +
            `${r.flashBytes ? `, ${mb(r.flashBytes)} flash` : ''}${board ? ` [${board.name}]` : ''}`);
          return { port: p.device, id: r };
        }
        sawOther = { p, r };
      } else {
        failures.push({ p, r });
      }
    }
    if (sawOther) {
      tell('warn', `That's the ${other.short} on ${sawOther.p.device}, not the ${t.short}.\n` +
        `→ Unplug the USB-C cable, turn the plug 180° (flip it over), and plug it back in.\n` +
        `  The knob has one USB port; the plug orientation selects which chip is connected.`);
      ui.waiting(`Waiting for you to flip the USB-C plug…`);
    } else if (failures.length) {
      const f = failures[0];
      if (f.r.failure === 'no-permission') {
        tell('warn', `No permission to open ${f.p.device}. Run this once, then log out and back in:\n` +
          `  sudo usermod -aG dialout $USER`);
      } else if (f.r.failure === 'port-busy') {
        tell('warn', `${f.p.device} is in use by another program. Close any serial monitor / Arduino IDE / idf.py monitor.`);
      } else {
        const hint = f.p.usbId === '303A:1001' ? TARGETS.s3.notRespondingHint
          : f.p.usbId && TARGETS.esp32.usbIds.includes(f.p.usbId) ? TARGETS.esp32.notRespondingHint
          : `${TARGETS.s3.notRespondingHint}\n  (If this is the co-processor side: just replug.)`;
        tell('warn', `No answer from the chip on ${f.p.device}.\n→ ${hint}`);
      }
      ui.waiting('Retrying…');
    }
    await sleep(1000);
  }
  throw new FlashError(`Timed out waiting for the ${t.short}.`);
}

/** Make sure a full backup of this chip exists. Returns the backup file path (or null if skipped). */
export async function ensureBackup(ctx, key, port, id) {
  const { ui, esp, profile } = ctx;
  const t = TARGETS[key];
  const size = id.flashBytes ?? t.expectedFlashBytes;
  ui.step(`Back up ${t.short}`);
  const existing = profile.latestBackup(key, id.mac, size);
  if (existing && !ctx.forceBackup) {
    ui.info(`Backup already exists for this chip (${existing.date.toLocaleString()}):\n  ${existing.file}`);
    return existing.file;
  }
  if (ctx.noBackup) {
    const ok = ctx.yes || await ui.confirm(`Skip the backup of ${t.short}? Without it you cannot undo this flash.`);
    if (ok) { ui.warn('Backup skipped at your request.'); return null; }
  }
  const out = profile.backupPath(key, id.mac);
  if (ctx.dryRun) {
    ui.info(`[dry-run] would run: ${commandLine(esp, [...esp.pre, '--chip', t.chipArg, '--port', port, cmdName(esp, 'read_flash'), '0', '0x' + size.toString(16), out])}`);
    return out;
  }
  ui.info(`Reading all ${mb(size)} of flash to ${out}. This takes a few minutes.`);
  const r = t.readChunkBytes
    ? await readInChunks(ctx, t, port, size, out)
    : await readFlash(esp, t, port, { size, outFile: out }, (p) => ui.progress(p, 'Reading flash'));
  let okSize = false;
  try { okSize = statSync(out).size === size; } catch { /* missing */ }
  if (r.code !== 0 || !okSize) {
    rmSync(out, { force: true });
    throw new FlashError(`Backup failed, nothing was written.\n${tail(r.out)}`);
  }
  ui.progress(100, 'Reading flash');
  ui.success(`Backup saved: ${out}`);
  return out;
}

/**
 * Read the whole flash piece by piece, retrying a piece that arrives corrupt. Pieces go into a
 * .partial file (never picked up as a backup) that becomes `out` only once every piece is in.
 */
async function readInChunks(ctx, t, port, size, out) {
  const { ui, esp } = ctx;
  const chunk = t.readChunkBytes;
  const partial = `${out}.partial`;
  const piece = `${out}.piece`;
  const ATTEMPTS = 5;
  rmSync(partial, { force: true });
  let r = { code: 0, out: '' };
  try {
    for (let offset = 0; offset < size; offset += chunk) {
      const len = Math.min(chunk, size - offset);
      for (let attempt = 1; ; attempt++) {
        if (ctx.aborted) return { code: -1, out: 'cancelled' };
        // Later attempts also drop to 115200 in case the bridge is struggling with the speed.
        const baud = attempt > 2 ? 115200 : undefined;
        rmSync(piece, { force: true });
        r = await readFlash(esp, t, port, { offset, size: len, outFile: piece, baud },
          (p) => ui.progress(((offset + (len * p) / 100) / size) * 100, 'Reading flash'));
        let ok = false;
        try { ok = r.code === 0 && statSync(piece).size === len; } catch { /* missing */ }
        if (ok) break;
        if (/This chip is .* not /i.test(r.out) || attempt >= ATTEMPTS) return r;
        ui.warn(`Read of ${(offset / 1024) | 0}–${((offset + len) / 1024) | 0} KB came in corrupt; ` +
          `retrying that piece (${attempt + 1}/${ATTEMPTS}${attempt + 1 > 2 ? ', at 115200 baud' : ''})…`);
      }
      appendFileSync(partial, readFileSync(piece));
    }
    renameSync(partial, out);
    return r;
  } finally {
    rmSync(piece, { force: true });
    rmSync(partial, { force: true });
  }
}

function tail(s, n = 12) {
  return s.split(/\r?\n/).filter((l) => l.trim()).slice(-n).join('\n');
}

/** Write prepared regions with verification, retrying the ESP32 bridge once at a lower baud. */
async function doWrite(ctx, key, port, plan) {
  const { ui, esp } = ctx;
  const t = TARGETS[key];
  ui.step(`Write ${t.short}`);
  const extra = esp.version.major >= 5 ? plan.extraArgs.map((a) => (a.startsWith('--') ? a.replace(/_/g, '-') : a)) : plan.extraArgs;
  const write = { files: plan.files, extraArgs: [...(plan.erase ? ['-e'] : []), ...extra], cwd: plan.cwd };

  if (ctx.dryRun) {
    ui.info(`[dry-run] would write:\n${plan.files.map(([o, f]) => `  ${o}  ${f}`).join('\n')}`);
    return;
  }
  let r = await writeFlash(esp, t, port, write, (p) => ui.progress(p, 'Writing'));
  if (r.code !== 0 && r.verified < r.expectedVerified && key === 'esp32' && /Failed to connect|serial|timed out/i.test(r.out)) {
    ui.warn('Write failed at high speed. Retrying at 115200 baud…');
    r = await writeFlash(esp, t, port, { ...write, baud: 115200 }, (p) => ui.progress(p, 'Writing (slow)'));
  }
  if (r.verified >= r.expectedVerified) {
    ui.progress(100, 'Writing');
    ui.success(`Written and verified (MD5) – ${r.verified} region(s).`);
    if (r.code !== 0) ui.info('The port vanished during the final reset. That is normal for USB re-enumeration.');
    return;
  }
  if (/This chip is .* not /i.test(r.out)) {
    throw new FlashError(`esptool refused: wrong chip on ${port}. Nothing was written.\n${tail(r.out)}`);
  }
  throw new FlashError(`Write failed or could not be verified.\n${tail(r.out)}\n` +
    `Your backup is intact; the board can be restored with the "Restore a backup" option.`);
}

async function confirmPlan(ctx, key, port, id, lines) {
  if (ctx.yes) return;
  const t = TARGETS[key];
  const ok = await ctx.ui.confirm(`Write to ${t.short} on ${port} (MAC ${id.mac})?\n${lines.join('\n')}`);
  if (!ok) throw new FlashError('cancelled, nothing was written');
}

// ------------------------------------------------------------------ jobs ----

/** Identify both chips (asks for one flip) and pair them in the profile. */
export async function jobIdentify(ctx) {
  await preflight(ctx);
  const { ui } = ctx;
  ui.step('Identify the connected chip');
  // Accept whichever chip is connected first.
  const first = await acquireAny(ctx);
  const secondKey = otherTarget(first.id.target).key;
  ui.info(`Now flip the USB-C plug to reach the ${TARGETS[secondKey].short}.`);
  const second = await acquire(ctx, secondKey);
  const s3 = first.id.target === 's3' ? first : second;
  const e32 = first.id.target === 's3' ? second : first;
  const b = ctx.profile.boardOf(s3.id.mac);
  ui.success(`Board ${b?.name ?? ''} identified:\n` +
    `  ESP32-S3 : ${s3.id.chipName}  MAC ${s3.id.mac}  ${s3.id.flashBytes ? mb(s3.id.flashBytes) : '?'}  (${s3.port})\n` +
    `  ESP32    : ${e32.id.chipName}  MAC ${e32.id.mac}  ${e32.id.flashBytes ? mb(e32.id.flashBytes) : '?'}  (${e32.port})`);
  if (s3.id.flashBytes && s3.id.flashBytes !== TARGETS.s3.expectedFlashBytes) ui.warn(`S3 flash is ${mb(s3.id.flashBytes)}, expected 16 MB. Different board?`);
  return { s3, esp32: e32 };
}

async function acquireAny(ctx) {
  // Try S3 first but accept the ESP32 too: identify, then return whichever answered.
  const { ui, esp } = ctx;
  ui.step('Connect the knob');
  const deadline = Date.now() + (ctx.waitMs ?? 5 * 60 * 1000);
  while (Date.now() < deadline) {
    const ports = ctx.port ? [{ device: ctx.port }] : await listPorts(esp, { allPorts: ctx.allPorts });
    for (const p of ports) {
      ui.waiting(`Identifying the chip on ${p.device}…`);
      const r = await identify(esp, p.device);
      if (r.ok) {
        ctx.profile?.remember(r.target, r.mac, r.chipName);
        ui.success(`${TARGETS[r.target].short} on ${p.device}: ${r.chipName}, MAC ${r.mac}`);
        return { port: p.device, id: r };
      }
    }
    ui.waiting(ports.length ? 'Chip not answering yet – replug the cable…' : 'Plug the knob in with a USB-C data cable…');
    await sleep(1500);
  }
  throw new FlashError('Timed out waiting for the knob.');
}

/** Flash a complete image file (factory restore, backup restore, merged build) at 0x0. */
/**
 * The parts of a merged image that are code: bootloader and partition table (0x0-0x9000) and
 * every app partition, each cut at its last non-0xFF 4 KB. A merged image fills the data
 * partitions (NVS, PHY calibration) with 0xFF; writing that would wipe the saved settings,
 * Wi-Fi and trusted proxies. Returns [[offsetHex, Buffer]] or null without a partition table.
 *
 * The OTA data partition (which app slot boots) is written whole, as the image has it (erased,
 * in a build: boot the first slot, where the image's app is). Skipped, a knob that last booted
 * its second slot after an update over Wi-Fi would go on booting that, not what was flashed.
 */
export function appRegions(buf) {
  const pt = parsePartitionTable(buf);
  if (pt.problem || pt.md5 === false || !pt.entries.some((e) => e.type === 0)) return null;
  const trim = (b) => {
    let end = b.length;
    while (end > 0 && b[end - 1] === 0xff) end--;
    return b.subarray(0, Math.min(b.length, Math.ceil(end / 4096) * 4096));
  };
  const out = [['0x0', buf.subarray(0, 0x9000)]];
  for (const e of pt.entries.filter((x) => x.type === 0 && x.offset < buf.length)) {
    const part = trim(buf.subarray(e.offset, Math.min(buf.length, e.offset + e.size)));
    if (part.length) out.push([`0x${e.offset.toString(16)}`, part]);
  }
  for (const e of pt.entries.filter((x) => x.type === 1 && x.subtype === 0)) {
    const part = Buffer.alloc(e.size, 0xff);              // past the image's end: erased
    if (e.offset < buf.length) buf.copy(part, 0, e.offset, Math.min(buf.length, e.offset + e.size));
    out.push([`0x${e.offset.toString(16)}`, part]);
  }
  return out.sort((a, b) => parseInt(a[0], 16) - parseInt(b[0], 16));
}

export async function jobFlashImage(ctx, key, file, { erase = false, keepData = false } = {}) {
  await preflight(ctx);
  const { ui } = ctx;
  const t = TARGETS[key];
  ui.step('Check the image');
  const info = inspectImage(file);
  const pre = checkImageForTarget(info, key, null);
  if (pre.length) throw new FlashError(`Refusing ${file}:\n  - ${pre.join('\n  - ')}`);
  ui.success(`Image OK for ${t.short}: ${info.app ? `${info.app.project} ${info.app.version} (${info.app.date})` : 'no app descriptor'}, ${mb(info.size)}`);

  const { port, id } = await acquire(ctx, key);
  const problems = checkImageForTarget(info, key, id.flashBytes);
  if (problems.length) throw new FlashError(`Refusing ${file}:\n  - ${problems.join('\n  - ')}`);
  await ensureBackup(ctx, key, port, id);
  // An app of ours: only its code goes on, the settings in the data partitions stay.
  const regions = keepData && !erase ? appRegions(readFileSync(info.file)) : null;
  if (keepData && !erase && !regions) ui.warn('No partition table in the image: writing all of it (saved settings will be reset).');
  let tmp = null;
  let files = [['0x0', info.file]];
  if (regions) {
    tmp = mkdtempSync(join(tmpdir(), 'knob-app-'));
    files = regions.map(([off, b], i) => { const f = join(tmp, `part${i}.bin`); writeFileSync(f, b); return [off, f]; });
  }
  const where = regions ? `${regions.map(([o]) => o).join(', ')} (code only; settings in NVS kept)` : `0x0 (complete image)${erase ? ', after erasing the whole chip' : ''}`;
  try {
    await confirmPlan(ctx, key, port, id, [`  image : ${file}`, `  at    : ${where}`]);
    await doWrite(ctx, key, port, { files, extraArgs: [], erase });
  } finally {
    if (tmp) rmSync(tmp, { recursive: true, force: true });
  }
  if (key === 'esp32') ui.info('Done. Flip the USB-C plug back to reach the ESP32-S3 again.');
  return { port, app: info.app };
}

/** Flash an ESP-IDF project build (flasher_args.json). */
export async function jobFlashBuild(ctx, projectDir) {
  await preflight(ctx);
  const { ui } = ctx;
  ui.step('Check the build');
  let b;
  try { b = readIdfBuild(projectDir); } catch (e) { throw new FlashError(e.message); }
  const key = b.target;
  const t = TARGETS[key];
  for (const [off, f] of b.files) {
    const i = inspectImage(f);
    if (i.target && i.target !== key) throw new FlashError(`${f} is built for ${TARGETS[i.target].short}, but the project targets ${t.short}`);
    ui.info(`  ${off.padEnd(8)} ${f}`);
  }
  ui.success(`Build OK: ${b.project ?? 'project'} for ${t.short}${b.app ? ` (${b.app.version}, ${b.app.date} ${b.app.time})` : ''}`);
  const { port, id } = await acquire(ctx, key);
  const end = Math.max(...b.files.map(([o, f]) => parseInt(o, 16) + statSync(f).size));
  const cap = id.flashBytes ?? t.expectedFlashBytes;
  if (end > cap) throw new FlashError(`build ends at ${mb(end)} but the flash is ${mb(cap)}`);
  await ensureBackup(ctx, key, port, id);
  await confirmPlan(ctx, key, port, id, [`  build : ${b.dir}`, ...b.files.map(([o, f]) => `  ${o.padEnd(8)} ${f.split(/[\\/]/).pop()}`)]);
  await doWrite(ctx, key, port, { files: b.files, extraArgs: b.extraArgs, cwd: b.cwd });
  return { port, app: b.app ?? { project: b.project } };
}

/** Only make (or refresh) a backup. */
export async function jobBackup(ctx, key) {
  await preflight(ctx);
  const { port, id } = await acquire(ctx, key);
  ctx.forceBackup = true;
  return ensureBackup(ctx, key, port, id);
}
