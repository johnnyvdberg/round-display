// Menu + argument handling shared by both front-ends.

import { existsSync, readdirSync, statSync } from 'node:fs';
import { join } from 'node:path';
import { TARGETS } from './targets.mjs';
import { imagesFor } from './image.mjs';
import { Profile } from './profile.mjs';
import { listPorts } from './ports.mjs';
import { findEsptool } from './esptool.mjs';
import { jobIdentify, jobFlashImage, jobFlashBuild, jobBackup, FlashError } from './engine.mjs';
import { REPO_DIR, FIRMWARE_DIR, BACKUP_DIR, STATE_FILE } from './paths.mjs';

export { REPO_DIR, FIRMWARE_DIR, BACKUP_DIR };

export const USAGE = `knob-flash — safe flashing for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8

  knob-flash                         interactive menu
  knob-flash identify                identify both chips (you flip the USB-C plug once)
  knob-flash build <project-dir>     flash an ESP-IDF build to the ESP32-S3 (e.g. knob_starter)
  knob-flash image <s3|esp32> <file> flash a complete .bin (factory firmware or a backup)
  knob-flash backup <s3|esp32>       make a fresh full-flash backup
  knob-flash probe                   flash the revision probe and show its report
  knob-flash starter                 flash knob_starter (prebuilt image or local build)
  knob-flash monitor [--log <file>]  show the ESP32-S3 serial output (and save it)
  knob-flash coproc-sleep            put the ESP32 co-processor to sleep permanently

options:
  --port <p>      skip auto-detection (the chip is still identified before writing)
  --dry-run       identify + check everything, print the commands, write nothing
  --erase         erase the whole chip before writing an image (default for factory restores)
  --yes           don't ask for confirmation
  --no-backup     allow writing without a backup (asks once more unless --yes)
  --all-ports     probe every serial port, not only known USB IDs
  --plain         plain text UI instead of the Ink UI
`;

export function parseArgs(argv) {
  const opts = { _: [] };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--port') opts.port = argv[++i];
    else if (a === '--dry-run') opts.dryRun = true;
    else if (a === '--erase') opts.erase = true;
    else if (a === '--yes' || a === '-y') opts.yes = true;
    else if (a === '--no-backup') opts.noBackup = true;
    else if (a === '--all-ports') opts.allPorts = true;
    else if (a === '--plain') opts.plain = true;
    else if (a === '--log') opts.log = argv[++i];
    else if (a === '--help' || a === '-h') opts.help = true;
    else if (a.startsWith('--')) throw new FlashError(`unknown option ${a}\n\n${USAGE}`);
    else opts._.push(a);
  }
  return opts;
}

export function makeCtx(opts, ui) {
  return {
    ui,
    port: opts.port,
    dryRun: !!opts.dryRun,
    yes: !!opts.yes,
    noBackup: !!opts.noBackup,
    allPorts: !!opts.allPorts,
    waitMs: process.env.KNOB_WAIT_MS ? +process.env.KNOB_WAIT_MS : undefined,
    profile: new Profile(STATE_FILE, BACKUP_DIR),
  };
}

/** ESP-IDF projects in the repo (folders with CMakeLists.txt + main/). */
export function findProjects() {
  if (!existsSync(REPO_DIR)) return [];
  return readdirSync(REPO_DIR, { withFileTypes: true })
    .filter((d) => d.isDirectory() && existsSync(join(REPO_DIR, d.name, 'CMakeLists.txt')) && existsSync(join(REPO_DIR, d.name, 'main')))
    .map((d) => ({ name: d.name, dir: join(REPO_DIR, d.name), built: existsSync(join(REPO_DIR, d.name, 'build', 'flasher_args.json')) }));
}

function imageOptions(key) {
  const opts = [];
  for (const i of imagesFor(FIRMWARE_DIR, key).filter((x) => !OWN_APPS.includes(x.app?.project))) {
    opts.push({ label: `${i.file.split(/[\\/]/).pop()}`, value: i.file,
      hint: `${i.app ? `${i.app.project} · built ${i.app.date} · ` : ''}${(i.size / 1048576).toFixed(1)} MB` });
  }
  for (const i of imagesFor(BACKUP_DIR, key)) {
    opts.push({ label: `backup ${i.file.split(/[\\/]/).pop()}`, value: i.file, hint: 'your own full-flash backup' });
  }
  return opts;
}

const OWN_APPS = ['rev_probe', 'knob_starter', 'coproc_sleep'];

/**
 * Sources for one of our own apps (rev_probe / knob_starter): a prebuilt merged image in
 * firmware/ (release zips, built by CI) and/or a local ESP-IDF build in the repo.
 */
function appSources(name, key = 's3') {
  const out = [];
  const local = join(REPO_DIR, name, 'build', 'flasher_args.json');
  if (existsSync(local)) out.push({ kind: 'build', dir: join(REPO_DIR, name), mtime: statSync(local).mtimeMs,
    label: `local build (${join(name, 'build')})` });
  for (const i of imagesFor(FIRMWARE_DIR, key).filter((x) => x.app?.project === name)) {
    out.push({ kind: 'image', file: i.file, mtime: statSync(i.file).mtimeMs,
      label: `prebuilt ${i.file.split(/[\\/]/).pop()} (${i.app.version}, ${i.app.date})` });
  }
  return out.sort((a, b) => b.mtime - a.mtime);
}

async function flashApp(ctx, name, key = 's3') {
  const srcs = appSources(name, key);
  if (!srcs.length) {
    throw new FlashError(`no ${name} image found. Expected firmware/${name}.bin (included in release zips) ` +
      `or a local build: cd ${name} && idf.py set-target esp32s3 && idf.py build`);
  }
  const src = srcs.length === 1 || ctx.yes ? srcs[0]
    : await ctx.ui.choose(`Which ${name}?`, srcs.map((x) => ({ label: x.label, value: x })));
  // App images may only replace the app: keep the rest of the flash, no erase.
  return src.kind === 'build' ? jobFlashBuild(ctx, src.dir) : jobFlashImage(ctx, key, src.file, { erase: false });
}

async function coprocSleep(ctx) {
  ctx.ui.info('This replaces the co-processor\'s Bluetooth speaker / BLE remote firmware with one that\n' +
    'only sleeps (saves an estimated 20-40 mA). A full backup is made first, and the stock\n' +
    'firmware can be restored any time with "Restore ESP32 co-processor".');
  if (!ctx.yes && !(await ctx.ui.confirm('Park the co-processor (deep sleep until reset)?'))) return null;
  const r = await flashApp(ctx, 'coproc_sleep', 'esp32');
  ctx.ui.success('Co-processor parked. Flip the USB-C plug back to reach the ESP32-S3.');
  return r;
}

async function probe(ctx) {
  const r = await flashApp(ctx, 'rev_probe');
  if (ctx.dryRun) return r;
  ctx.ui.info('The probe is running now. Its report follows; keep the USB cable in.\n' +
    'Follow its prompts (Bluetooth music, haptic test, knob turns). It ends with a block to paste\n' +
    'into knob_starter/main/board_config.h.');
  return { ...r, monitor: true, stopWhen: (t) => /Probe finished/.test(t) };
}

async function findS3Port(opts) {
  if (opts.port) return opts.port;
  const esp = await findEsptool();
  const ports = await listPorts(esp, { allPorts: opts.allPorts });
  const s3 = ports.find((p) => p.usbId === '303A:1001') ?? (ports.length === 1 ? ports[0] : null);
  if (!s3) throw new FlashError('ESP32-S3 port not found. Plug in the knob (flip the USB-C plug if needed) or pass --port.');
  return s3.device;
}

export async function runCommand(opts, ui) {
  const ctx = makeCtx(opts, ui);
  const [cmd, a1, a2] = opts._;
  const key = (k) => {
    if (!TARGETS[k]) throw new FlashError(`chip must be "s3" or "esp32", got "${k ?? ''}"`);
    return k;
  };
  switch (cmd) {
    case 'identify': return jobIdentify(ctx);
    case 'build': return jobFlashBuild(ctx, a1 ?? join(REPO_DIR, 'knob_starter'));
    case 'image': return jobFlashImage(ctx, key(a1), a2 ?? '', { erase: !!opts.erase });
    case 'backup': return jobBackup(ctx, key(a1));
    case 'probe': return probe(ctx);
    case 'starter': return flashApp(ctx, 'knob_starter');
    case 'monitor': return { port: await findS3Port(opts), monitor: true, log: opts.log };
    case 'coproc-sleep': return coprocSleep(ctx);
    case undefined: return interactive(ctx, opts);
    default: throw new FlashError(`unknown command "${cmd}"\n\n${USAGE}`);
  }
}

async function interactive(ctx, opts) {
  const { ui } = ctx;
  const choice = await ui.choose('What do you want to do?', [
    { label: 'Identify my knob (both chips)', value: 'identify', hint: 'read-only; start here' },
    { label: 'Run the revision probe', value: 'probe', hint: 'flashes rev_probe and shows its report' },
    { label: 'Flash knob_starter', value: 'starter' },
    { label: 'Flash ESP32-S3 with another ESP-IDF project build', value: 'build' },
    { label: 'Restore ESP32-S3 (factory image or backup)', value: 'img-s3' },
    { label: 'Park the ESP32 co-processor (sleep permanently)', value: 'coproc-sleep', hint: 'saves battery; no BT speaker' },
    { label: 'Restore ESP32 co-processor (factory image or backup)', value: 'img-esp32', hint: 'stock BT speaker firmware' },
    { label: 'Back up a chip', value: 'backup' },
    { label: 'Show ESP32-S3 serial output', value: 'monitor' },
    { label: 'Quit', value: 'quit' },
  ]);
  if (choice === 'quit') return;
  if (choice === 'identify') return jobIdentify(ctx);
  if (choice === 'probe') return probe(ctx);
  if (choice === 'coproc-sleep') return coprocSleep(ctx);
  if (choice === 'starter') return flashApp(ctx, 'knob_starter');
  if (choice === 'build') {
    const projects = findProjects();
    if (!projects.length) throw new FlashError(`no ESP-IDF projects found in ${REPO_DIR}`);
    const dir = await ui.choose('Which project?', projects.map((p) => ({
      label: p.name, value: p.dir, hint: p.built ? 'built' : 'NOT BUILT yet: run idf.py build first',
    })));
    return jobFlashBuild(ctx, dir);
  }
  if (choice === 'img-s3' || choice === 'img-esp32') {
    const k = choice === 'img-s3' ? 's3' : 'esp32';
    const options = imageOptions(k);
    if (!options.length) throw new FlashError(`no ${TARGETS[k].short} images in ${FIRMWARE_DIR} or ${BACKUP_DIR}`);
    if (k === 'esp32' && !(await ui.confirm('This puts the stock Bluetooth speaker + BLE remote firmware back on the co-processor. Continue?'))) return;
    const file = await ui.choose(`Which image for the ${TARGETS[k].short}?`, options);
    const erase = opts.erase ?? !file.includes(BACKUP_DIR);   // factory restore: clean slate
    return jobFlashImage(ctx, k, file, { erase });
  }
  if (choice === 'monitor') return { port: await findS3Port(opts), monitor: true };
  if (choice === 'backup') {
    const k = await ui.choose('Which chip?', [
      { label: TARGETS.s3.label, value: 's3' }, { label: TARGETS.esp32.label, value: 'esp32' },
    ]);
    return jobBackup(ctx, k);
  }
}
