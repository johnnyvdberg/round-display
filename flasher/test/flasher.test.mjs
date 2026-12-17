// End-to-end tests against a simulated knob (test/fake-board.mjs). Run: npm test
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, writeFileSync, readFileSync, mkdirSync, existsSync, readdirSync, statSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { tmpdir } from 'node:os';
import { fileURLToPath } from 'node:url';
import { parseIdentity } from '../lib/esptool.mjs';
import { createHash } from 'node:crypto';
import { checkBackupFile } from '../lib/verify.mjs';
import { appRegions } from '../lib/engine.mjs';
import { parseIoreg } from '../lib/ports.mjs';
import { commandTimeout, openConsole } from '../lib/console.mjs';
import { parse, runSuite } from '../lib/e2e.mjs';
import { classifyChipName } from '../lib/targets.mjs';
import { parsePyserial, parsePowershell } from '../lib/ports.mjs';
import { inspectImage } from '../lib/image.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const CLI = join(HERE, '..', 'bin', 'knob-flash.mjs');
const FAKE = join(HERE, 'fake-board.mjs');

// ---------- synthetic images ----------
function s3Full(size = 64 * 1024) {
  const b = Buffer.alloc(size, 0xff); b[0] = 0xe9; b.writeUInt16LE(9, 12); return b;
}
function esp32Full(size = 64 * 1024) {
  const b = Buffer.alloc(size, 0xff); b[0x1000] = 0xe9; b.writeUInt16LE(0, 0x1000 + 12); return b;
}
function s3App(size = 64 * 1024) {
  const b = Buffer.alloc(size, 0); b[0] = 0xe9; b.writeUInt16LE(9, 12); b.writeUInt32LE(0xabcd5432, 0x20);
  b.write('my_app', 0x20 + 48); return b;
}

// A valid ESP-IDF image: one segment, XOR checksum, SHA-256 appended.
function espImage(chipId, payload = Buffer.from('hello knob'.repeat(40)), appName = null) {
  let data = payload;
  if (appName) {
    data = Buffer.alloc(256 + payload.length);
    data.writeUInt32LE(0xabcd5432, 0); data.write('1.0', 16); data.write(appName, 48); data.write('Dec  9 2026', 96);
    payload.copy(data, 256);
  }
  const hdr = Buffer.alloc(24); hdr[0] = 0xe9; hdr[1] = 1; hdr.writeUInt16LE(chipId, 12); hdr[23] = 1;
  const seg = Buffer.alloc(8); seg.writeUInt32LE(0x3fc00000, 0); seg.writeUInt32LE(data.length, 4);
  let body = Buffer.concat([hdr, seg, data]);
  let sum = 0xef; for (const b of data) sum ^= b;
  const pad = 15 - (body.length % 16);
  body = Buffer.concat([body, Buffer.alloc(pad), Buffer.from([sum])]);
  return Buffer.concat([body, createHash('sha256').update(body).digest()]);
}

// A complete backup: bootloader, partition table (with MD5), nvs, otadata, app0 (valid), app1 (empty).
function backupImage(key) {
  const size = key === 's3' ? 16 * 1024 * 1024 : 4 * 1024 * 1024;
  const chipId = key === 's3' ? 9 : 0;
  const b = Buffer.alloc(size, 0xff);
  espImage(chipId).copy(b, key === 's3' ? 0 : 0x1000);
  const parts = [[1, 2, 0x9000, 0x5000, 'nvs'], [1, 0, 0xe000, 0x2000, 'otadata'],
    [0, 0x10, 0x10000, 0x100000, 'app0'], [0, 0x11, 0x110000, 0x100000, 'app1']];
  parts.forEach(([type, sub, off, len, label], i) => {
    const e = 0x8000 + i * 32;
    b.writeUInt16LE(0x50aa, e); b[e + 2] = type; b[e + 3] = sub; b.writeUInt32LE(off, e + 4); b.writeUInt32LE(len, e + 8);
    b.fill(0, e + 12, e + 28); b.write(label, e + 12); b.writeUInt32LE(0, e + 28);
  });
  const m = 0x8000 + parts.length * 32;
  b.writeUInt16LE(0xebeb, m); createHash('md5').update(b.subarray(0x8000, m)).digest().copy(b, m + 16);
  b.fill(0, 0x9000, 0x9100);                                 // some NVS content
  espImage(chipId, undefined, 'my_app').copy(b, 0x10000);
  return b;
}
const FAKE_MAC = { s3: '3c8427aabb01', esp32: '240ac4ccdd02' };
function putBackup(dir, key, mutate) {
  const b = backupImage(key); mutate?.(b);
  const f = join(dir, 'bk', `${key}_${FAKE_MAC[key]}_2026-12-09-10-00-00.bin`);
  writeFileSync(f, b); return f;
}

function setup(state = {}) {
  const dir = mkdtempSync(join(tmpdir(), 'knob-'));
  mkdirSync(join(dir, 'fw')); mkdirSync(join(dir, 'bk'));
  writeFileSync(join(dir, 'fw', 's3.bin'), s3Full());
  writeFileSync(join(dir, 'fw', 'esp32.bin'), esp32Full());
  writeFileSync(join(dir, 'fw', 'app.bin'), s3App());
  writeFileSync(join(dir, 'state.json'), JSON.stringify({ orientation: 's3', ...state }));
  return dir;
}

// KNOB_CLI_BIN=/path/to/knob-flash runs the whole suite against a compiled binary.
const BIN = process.env.KNOB_CLI_BIN;
function cli(dir, args, input = '') {
  const r = spawnSync(BIN ?? process.execPath, BIN ? ['--plain', ...args] : [CLI, '--plain', ...args], {
    input, encoding: 'utf8', timeout: 60000,
    env: {
      ...process.env,
      FAKE_STATE: join(dir, 'state.json'),
      KNOB_ESPTOOL: `${process.execPath} ${FAKE}`,
      KNOB_LISTPORTS: `${process.execPath} ${FAKE} list`,
      KNOB_FIRMWARE_DIR: join(dir, 'fw'),
      KNOB_BACKUP_DIR: join(dir, 'bk'),
      KNOB_STATE_FILE: join(dir, 'profile.json'),
      KNOB_WAIT_MS: '8000',
      KNOB_MONITOR_MS: '5000',
    },
  });
  const st = JSON.parse(readFileSync(join(dir, 'state.json'), 'utf8'));
  return { code: r.status, out: r.stdout + r.stderr, st };
}

// ---------- unit ----------
test('parse esptool v4 and v5 identity output', () => {
  const v4 = parseIdentity('Detecting chip type... ESP32-S3\nChip is ESP32-S3 (QFN56) (revision v0.2)\nMAC: 3C:84:27:AA:BB:01\nDetected flash size: 16MB');
  assert.deepEqual([v4.target, v4.mac, v4.flashBytes], ['s3', '3c:84:27:aa:bb:01', 16 << 20]);
  const v5 = parseIdentity('Connected to ESP32 on COM7:\nChip type:          ESP32-U4WDH (revision v3.1)\nMAC:                24:0a:c4:cc:dd:02\nDetected flash size: 4MB');
  assert.deepEqual([v5.target, v5.chipName, v5.flashBytes], ['esp32', 'ESP32-U4WDH (revision v3.1)', 4 << 20]);
  const wrong = parseIdentity('A fatal error occurred: This chip is ESP32, not ESP32-S3. Wrong --chip argument?');
  assert.equal(wrong.target, 'esp32');
});

test('chip name classification', () => {
  assert.equal(classifyChipName('ESP32-S3 (QFN56)'), 's3');
  assert.equal(classifyChipName('ESP32-D0WD-V3 (revision v3.0)'), 'esp32');
  assert.equal(classifyChipName('ESP32'), 'esp32');
  assert.equal(classifyChipName('ESP32-S2'), null);
  assert.equal(classifyChipName('ESP32-C3 (QFN32)'), null);
});

test('port list parsing (pyserial + PowerShell)', () => {
  const p = parsePyserial('/dev/ttyACM0\n    desc: USB JTAG/serial debug unit\n    hwid: USB VID:PID=303A:1001 SER=X\nCOM7\n    desc: USB-SERIAL CH340 (COM7)\n    hwid: USB VID:PID=1a86:7523\n2 ports found\n');
  assert.deepEqual(p.map((x) => [x.device, x.usbId]), [['/dev/ttyACM0', '303A:1001'], ['COM7', '1A86:7523']]);
  const w = parsePowershell('USB-SERIAL CH340 (COM7)|USB\\VID_1A86&PID_7523\\5&1\nBluetooth link (COM3)|BTHENUM\\{x}\n');
  assert.deepEqual(w.map((x) => [x.device, x.usbId]), [['COM7', '1A86:7523'], ['COM3', null]]);
});

test('image inspection: full vs app-only, chip type', () => {
  const dir = setup();
  assert.deepEqual(['kind', 'target'].map((k) => inspectImage(join(dir, 'fw', 's3.bin'))[k]), ['full', 's3']);
  assert.deepEqual(['kind', 'target'].map((k) => inspectImage(join(dir, 'fw', 'esp32.bin'))[k]), ['full', 'esp32']);
  const app = inspectImage(join(dir, 'fw', 'app.bin'));
  assert.equal(app.kind, 'app');
  assert.equal(app.app.project, 'my_app');
});

// ---------- end to end ----------
test('flash S3 while the ESP32 side is plugged in: tells user to flip, backs up, writes, verifies', () => {
  const dir = setup({ orientation: 'esp32', expect: 's3', flipAfter: 1 });
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 's3.bin'), '--yes']);
  assert.equal(r.code, 0, r.out);
  assert.match(r.out, /flip/i);
  assert.equal(r.st.written.length, 1);
  assert.equal(r.st.written[0].chip, 's3');
  assert.deepEqual(r.st.written[0].pairs, [['0x0', join(dir, 'fw', 's3.bin')]]);
  const bk = readdirSync(join(dir, 'bk'));
  assert.equal(bk.length, 1);
  assert.equal(statSync(join(dir, 'bk', bk[0])).size, 16 << 20);
  assert.match(r.out, /verified/i);
});

test('refuses an ESP32 image for the S3 before touching the board', () => {
  const dir = setup();
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 'esp32.bin'), '--yes']);
  assert.equal(r.code, 1);
  assert.match(r.out, /built for ESP32 \(co-processor\)/);
  assert.equal(r.st.calls ?? 0, 0);
});

test('refuses an application-only image', () => {
  const dir = setup();
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 'app.bin'), '--yes']);
  assert.equal(r.code, 1);
  assert.match(r.out, /application-only/);
  assert.equal(r.st.written, undefined);
});

test('incomplete backup aborts before any write', () => {
  const dir = setup({ shortBackup: true });
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 's3.bin'), '--yes']);
  assert.equal(r.code, 1);
  assert.match(r.out, /Backup failed, nothing was written/);
  assert.equal(r.st.written, undefined);
});

test('ESP32 backup is read in pieces; a corrupt piece is retried, slower after two tries', () => {
  const dir = setup({ orientation: 'esp32', corruptReads: [3, 4, 5] });
  const r = cli(dir, ['backup', 'esp32']);
  assert.equal(r.code, 0, r.out);
  assert.match(r.out, /came in corrupt; retrying that piece/);
  const reads = r.st.log.filter((l) => l.includes('read_flash'));
  assert.equal(reads.length, 16 + 3);              // 16 pieces of 256 KB, 3 retries
  assert.match(reads[2], /0x80000 0x40000/);       // third call: third piece, comes in corrupt
  assert.match(reads[3], /--baud 460800 read_flash 0x80000/); // second try: same piece, same speed
  assert.match(reads[4], /--baud 115200 read_flash 0x80000/); // third try: slow
  const files = readdirSync(join(dir, 'bk'));
  assert.deepEqual(files.filter((f) => !f.endsWith('.bin')), []);
  const bin = readFileSync(join(dir, 'bk', files[0]));
  assert.equal(bin.length, 4 * 1024 * 1024);
  for (const off of [0, 0x3f000, 0x40000, 0x7f000, 0x3ff000]) assert.equal(bin.readUInt32LE(off), off >>> 12);
});

test('ESP32 backup that keeps failing leaves no partial file', () => {
  const dir = setup({ orientation: 'esp32', corruptReads: 'all' });
  const r = cli(dir, ['backup', 'esp32']);
  assert.equal(r.code, 1);
  assert.match(r.out, /Backup failed, nothing was written/);
  assert.equal(r.st.reads, 5);
  assert.deepEqual(readdirSync(join(dir, 'bk')), []);
});

test('verify: file check accepts an intact backup and lists its regions', () => {
  const dir = setup();
  const r = checkBackupFile(putBackup(dir, 'esp32'));
  assert.deepEqual(r.problems, []);
  assert.equal(r.target, 'esp32');
  assert.equal(r.mac, '24:0a:c4:cc:dd:02');
  const app0 = r.regions.find((x) => x.label === 'app0');
  assert.equal(app0.status, 'ok');
  assert.match(app0.note, /my_app 1\.0/);
  assert.equal(r.regions.find((x) => x.label === 'app1').status, 'empty');
  assert.equal(r.regions.find((x) => x.label === 'partition table').status, 'ok');
});

test('verify: file check catches a flipped byte, a truncated file and a broken partition table', () => {
  const dir = setup();
  const flipped = checkBackupFile(putBackup(dir, 's3', (b) => { b[0x10000 + 400] ^= 0x01; }));
  assert.match(flipped.problems.join('\n'), /app0 .*(checksum|SHA-256)/);
  const pt = checkBackupFile(putBackup(dir, 'esp32', (b) => { b[0x8000 + 40] ^= 0x01; }));
  assert.match(pt.problems.join('\n'), /partition table .*MD5 mismatch/);
  const f = putBackup(dir, 'esp32');
  writeFileSync(f, readFileSync(f).subarray(0, 1024 * 1024));
  assert.match(checkBackupFile(f).problems.join('\n'), /1 MB, but a full ESP32 \(co-processor\) backup is 4 MB/);
});

test('verify --offline fails on a damaged backup and never touches the knob', () => {
  const dir = setup();
  const f = putBackup(dir, 's3', (b) => { b[100] ^= 0xff; });
  const r = cli(dir, ['verify', f, '--offline']);
  assert.equal(r.code, 1);
  assert.match(r.out, /damaged or incomplete; do not restore it/);
  assert.equal(r.st.calls, undefined);
});

test('verify compares every region with the chip; NVS differing is explained as expected', () => {
  const dir = setup({ orientation: 'esp32', verifyMismatch: [0x9000], v5: true });
  const r = cli(dir, ['verify', putBackup(dir, 'esp32')]);
  assert.equal(r.code, 0, r.out);
  assert.deepEqual(r.st.verified.slice(0, 5), [0, 0x8000, 0x9000, 0xe000, 0x10000]);
  assert.match(r.out, /nvs: data the firmware changes while it runs/);
  assert.match(r.out, /Identical on the chip: bootloader, partition table, app0/);
  assert.equal(r.st.written, undefined);
});

test('verify with v4 esptool: a perfect match is reported as such', () => {
  const dir = setup({ orientation: 'esp32' });
  const r = cli(dir, ['verify', putBackup(dir, 'esp32')]);
  assert.equal(r.code, 0, r.out);
  assert.match(r.out, /perfect copy/);
});

test('verify refuses to compare a backup with a different chip', () => {
  const dir = setup({ orientation: 'esp32' });
  const f = join(dir, 'bk', 'esp32_aabbccddeeff_2026-12-09-10-00-00.bin');
  writeFileSync(f, backupImage('esp32'));
  const r = cli(dir, ['verify', f]);
  assert.equal(r.code, 1);
  assert.match(r.out, /MAC aa:bb:cc:dd:ee:ff, but the connected one is 24:0a:c4:cc:dd:02/);
  assert.equal(r.st.verified, undefined);
});

test('verify all: checks every backup file and fails if one is damaged', () => {
  const dir = setup();
  putBackup(dir, 's3');
  writeFileSync(join(dir, 'bk', 'esp32_240ac4ccdd02_2026-12-09-11-00-00.bin'), backupImage('esp32').subarray(0, 4096));
  const r = cli(dir, ['verify', 'all']);
  assert.equal(r.code, 1);
  assert.match(r.out, /1 of 2 backup file\(s\) failed/);
});

test('missing MD5 verification is reported as failure', () => {
  const dir = setup({ badVerify: true });
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 's3.bin'), '--yes']);
  assert.equal(r.code, 1);
  assert.match(r.out, /could not be verified/);
});

test('second run reuses the existing backup; ESP32 restore erases and asks to flip back', () => {
  const dir = setup({ orientation: 'esp32' });
  const r1 = cli(dir, ['image', 'esp32', join(dir, 'fw', 'esp32.bin'), '--erase', '--yes']);
  assert.equal(r1.code, 0, r1.out);
  assert.equal(r1.st.written[0].erase, true);
  assert.equal(r1.st.written[0].baud, '460800');
  assert.match(r1.out, /Flip the USB-C plug back/);
  const r2 = cli(dir, ['image', 'esp32', join(dir, 'fw', 'esp32.bin'), '--yes']);
  assert.equal(r2.code, 0, r2.out);
  assert.match(r2.out, /Backup already exists/);
  assert.equal(r2.st.log.filter((l) => l.includes('read_flash')).length, 16); // no new reads
});

test('answering "no" at the confirmation writes nothing', () => {
  const dir = setup();
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 's3.bin')], 'n\n');
  assert.equal(r.code, 1);
  assert.match(r.out, /cancelled, nothing was written/);
  assert.equal(r.st.written, undefined);
});

test('dry run writes nothing and creates no backup', () => {
  const dir = setup();
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 's3.bin'), '--dry-run', '--yes']);
  assert.equal(r.code, 0, r.out);
  assert.match(r.out, /\[dry-run\] would write/);
  assert.equal(r.st.written, undefined);
  assert.equal(readdirSync(join(dir, 'bk')).length, 0);
});

test('ESP-IDF build: uses flasher_args.json, esptool v5 option names', () => {
  const dir = setup({ v5: true });
  const proj = join(dir, 'proj'); const b = join(proj, 'build');
  mkdirSync(join(b, 'bootloader'), { recursive: true }); mkdirSync(join(b, 'partition_table'));
  writeFileSync(join(b, 'bootloader', 'bootloader.bin'), s3Full(8192));
  writeFileSync(join(b, 'partition_table', 'partition-table.bin'), Buffer.alloc(3072, 0xff));
  writeFileSync(join(b, 'knob_starter.bin'), s3App());
  writeFileSync(join(b, 'flasher_args.json'), JSON.stringify({
    write_flash_args: ['--flash_mode', 'dio', '--flash_size', '16MB', '--flash_freq', '80m'],
    flash_files: { '0x10000': 'knob_starter.bin', '0x0': 'bootloader/bootloader.bin', '0x8000': 'partition_table/partition-table.bin' },
    extra_esptool_args: { chip: 'esp32s3' },
  }));
  writeFileSync(join(b, 'project_description.json'), JSON.stringify({ project_name: 'knob_starter' }));
  const r = cli(dir, ['build', proj, '--yes']);
  assert.equal(r.code, 0, r.out);
  const w = r.st.written[0];
  assert.deepEqual(w.pairs.map((p) => p[0]), ['0x0', '0x8000', '0x10000']);
  const call = r.st.log.find((l) => l.includes('write-flash'));
  assert.match(call, /--flash-mode dio --flash-size 16MB --flash-freq 80m/);
});

test('ESP32 build is refused for... a project targeting the wrong chip', () => {
  const dir = setup();
  const b = join(dir, 'p', 'build'); mkdirSync(b, { recursive: true });
  writeFileSync(join(b, 'flasher_args.json'), JSON.stringify({ flash_files: {}, extra_esptool_args: { chip: 'esp32c3' } }));
  const r = cli(dir, ['build', join(dir, 'p'), '--yes']);
  assert.equal(r.code, 1);
  assert.match(r.out, /not a chip on this board/);
});

test('identify: walks through one flip and pairs both MACs as one board', () => {
  const dir = setup({ orientation: 's3', expect: 'esp32', flipAfter: 1 });
  const r = cli(dir, ['identify']);
  assert.equal(r.code, 0, r.out);
  assert.match(r.out, /ESP32-S3 : ESP32-S3 \(QFN56\).*3c:84:27:aa:bb:01/);
  assert.match(r.out, /ESP32\s+: ESP32-U4WDH.*24:0a:c4:cc:dd:02/);
  const prof = JSON.parse(readFileSync(join(dir, 'profile.json'), 'utf8'));
  assert.equal(prof.boards.length, 1);
  assert.equal(prof.boards[0].s3, '3c:84:27:aa:bb:01');
  assert.equal(prof.boards[0].esp32, '24:0a:c4:cc:dd:02');
});

test('chip not answering: gives the BOOT-button hint and times out cleanly', () => {
  const dir = setup({ silent: true });
  const r = cli(dir, ['image', 's3', join(dir, 'fw', 's3.bin'), '--yes']);
  assert.equal(r.code, 1);
  assert.match(r.out, /hold the BOOT button/);
  assert.match(r.out, /Timed out/);
  assert.equal(r.st.written, undefined);
});

test('interactive menu: restore S3 from firmware folder', () => {
  const dir = setup();
  // menu: 3 = Restore ESP32-S3; image list: 1 = s3.bin; confirm: y
  const r = cli(dir, [], '5\n1\ny\n');
  assert.equal(r.code, 0, r.out);
  assert.equal(r.st.written[0].chip, 's3');
  assert.equal(r.st.written[0].erase, true);
});

function appImage(project) {
  // merged S3 image: bootloader header at 0x0, app with descriptor at 0x10000
  const b = s3Full(0x10000 + 0x200);
  b[0x10000] = 0xe9; b.writeUInt16LE(9, 0x10000 + 12);
  b.fill(0, 0x10020, 0x10020 + 256);
  b.writeUInt32LE(0xabcd5432, 0x10020);
  b.write('v1.0', 0x10020 + 16); b.write(project, 0x10020 + 48); b.write('Dec  4 2026', 0x10020 + 96);
  return b;
}

test('probe: flashes the prebuilt rev_probe image (no erase) and streams its report', () => {
  const dir = setup();
  const portFile = join(dir, 'fake-ttyACM0');
  writeFileSync(portFile, 'ESP32-S3 Knob 1.8" revision probe\n...\nProbe finished. Nothing was driven\n');
  writeFileSync(join(dir, 'state.json'), JSON.stringify({ orientation: 's3', ports: { s3: portFile } }));
  writeFileSync(join(dir, 'fw', 'rev_probe.bin'), appImage('rev_probe'));
  const r = cli(dir, ['probe', '--yes']);
  assert.equal(r.code, 0, r.out);
  assert.equal(r.st.written[0].erase, false);
  assert.match(r.st.written[0].pairs[0][1], /rev_probe\.bin$/);
  assert.match(r.out, /\[monitor /);
  assert.match(r.out, /Probe finished/);
});

test('factory restore list hides our own app images', () => {
  const dir = setup();
  writeFileSync(join(dir, 'fw', 'knob_starter.bin'), appImage('knob_starter'));
  const r = cli(dir, [], '5\n9\n1\nn\n');
  assert.doesNotMatch(r.out.split('Which image')[1] ?? '', /knob_starter/);
});

test('starter: explains how to build when no image exists', () => {
  const dir = setup();
  const r = cli(dir, ['starter', '--yes']);
  assert.equal(r.code, 1);
  assert.match(r.out, /no knob_starter image found/);
});

function esp32AppImage(project) {
  // merged ESP32 image: 4 KB padding, bootloader at 0x1000, app with descriptor at 0x10000
  const b = esp32Full(0x10000 + 0x200);
  b[0x10000] = 0xe9; b.writeUInt16LE(0, 0x10000 + 12);
  b.fill(0, 0x10020, 0x10020 + 256);
  b.writeUInt32LE(0xabcd5432, 0x10020);
  b.write('v1.0', 0x10020 + 16); b.write(project, 0x10020 + 48); b.write('Dec  4 2026', 0x10020 + 96);
  return b;
}

test('coproc-sleep: flips to the ESP32, backs up, writes the sleep image (no erase), tells to flip back', () => {
  const dir = setup({ orientation: 's3', expect: 'esp32', flipAfter: 1 });
  writeFileSync(join(dir, 'fw', 'coproc_sleep.bin'), esp32AppImage('coproc_sleep'));
  const r = cli(dir, ['coproc-sleep', '--yes']);
  assert.equal(r.code, 0, r.out);
  assert.match(r.out, /flip/i);
  assert.equal(r.st.written[0].chip, 'esp32');
  assert.equal(r.st.written[0].erase, false);
  assert.match(r.st.written[0].pairs[0][1], /coproc_sleep\.bin$/);
  assert.equal(readdirSync(join(dir, 'bk')).filter((f) => f.startsWith('esp32_')).length, 1);
  assert.match(r.out, /Co-processor parked/);
});

test('ESP32 restore list shows factory images but not coproc_sleep', () => {
  const dir = setup();
  writeFileSync(join(dir, 'fw', 'coproc_sleep.bin'), esp32AppImage('coproc_sleep'));
  // menu: 7 = Restore ESP32 co-processor; confirm y; pick image 1; then decline the write
  const r = cli(dir, [], '7\ny\n1\nn\n');
  const list = r.out.split('Which image for the ESP32')[1] ?? '';
  assert.match(list, /esp32\.bin/);
  assert.doesNotMatch(list, /coproc_sleep/);
});

test('monitor --log saves the serial output', () => {
  const dir = setup();
  const portFile = join(dir, 'fake-tty');
  writeFileSync(portFile, 'BATLOG,1000,3912,3910,rest,0,72\n');
  const logFile = join(dir, 'capture.txt');
  const r = cli(dir, ['monitor', '--port', portFile, '--log', logFile]);
  assert.equal(r.code, 0, r.out);
  assert.match(readFileSync(logFile, 'utf8'), /BATLOG,1000,3912/);
});

test('app flash writes code only: bootloader + table and app partitions, never NVS', () => {
  const b = backupImage('s3');
  const r = appRegions(b);
  assert.deepEqual(r.map(([o]) => o), ['0x0', '0xe000', '0x10000']);  // app1 is empty: skipped
  assert.equal(r[0][1].length, 0x9000);                                // stops where NVS starts
  assert.equal(r[1][1].length, 0x2000, 'otadata whole');
  assert.ok(r[1][1].every((x) => x === 0xff), 'otadata erased: boot the first slot');
  assert.equal(r[2][1].length % 4096, 0);
  assert.ok(r[2][1].length < 0x100000, 'trailing 0xFF cut off');
  const noTable = Buffer.alloc(0x20000, 0xff);
  assert.equal(appRegions(noTable), null);
});

test('app flash resets otadata even past the end of a short merged image', () => {
  // knob_starter's layout: otadata before the apps, so a merged build ends with the app
  const b = Buffer.alloc(0x30000, 0xff);
  espImage(9).copy(b, 0);
  const parts = [[1, 2, 0x9000, 0x6000, 'nvs'], [1, 0, 0xf000, 0x2000, 'otadata'],
    [0, 0x10, 0x20000, 0x7e0000, 'ota_0'], [0, 0x11, 0x800000, 0x7e0000, 'ota_1']];
  parts.forEach(([type, sub, off, len, label], i) => {
    const e = 0x8000 + i * 32;
    b.writeUInt16LE(0x50aa, e); b[e + 2] = type; b[e + 3] = sub; b.writeUInt32LE(off, e + 4); b.writeUInt32LE(len, e + 8);
    b.fill(0, e + 12, e + 28); b.write(label, e + 12); b.writeUInt32LE(0, e + 28);
  });
  const m = 0x8000 + parts.length * 32;
  b.writeUInt16LE(0xebeb, m); createHash('md5').update(b.subarray(0x8000, m)).digest().copy(b, m + 16);
  espImage(9, undefined, 'knob_starter').copy(b, 0x20000);
  const r = appRegions(b);
  assert.deepEqual(r.map(([o]) => o), ['0x0', '0xf000', '0x20000']);   // ota_1 is past the image: left alone
  assert.ok(r[1][1].every((x) => x === 0xff) && r[1][1].length === 0x2000);
  // an image that stops before otadata still erases it
  const short = Buffer.from(b.subarray(0, 0x9000));
  assert.deepEqual(appRegions(short).map(([o, x]) => [o, x.length]), [['0x0', 0x9000], ['0xf000', 0x2000]]);
});

test('macOS port USB IDs from ioreg', () => {
  const text = [
    '  |   "idProduct" = 39481', '  |   "idVendor" = 1086', '  |     "IOCalloutDevice" = "/dev/cu.usbmodemLG"',
    '  | |   "idProduct" = 4097', '  | |   "idVendor" = 12346', '  | |       "IOCalloutDevice" = "/dev/cu.usbmodem1101"',
  ].join('\n');
  const m = parseIoreg(text);
  assert.equal(m.get('/dev/cu.usbmodem1101'), '303A:1001');
  assert.equal(m.get('/dev/cu.usbmodemLG'), '043E:9A39');
});

test('console command timeouts grow with what the command waits for', () => {
  assert.equal(commandTimeout('info'), 15000);
  assert.equal(commandTimeout('perf 5000'), 20000);
  assert.equal(commandTimeout('knob -10 100'), 10 * 120 + 15000);
  assert.ok(commandTimeout('bench 3 wait 1000') >= 3 * 1000);
});

/* A pretend knob console: answers each line after a log line, like the firmware does. */
function fakeConsole(answers) {
  return (port, onData) => {
    let close;
    const closed = new Promise((r) => { close = r; });
    const say = (t) => setTimeout(() => onData(Buffer.from(t)), 1);
    return {
      send: (text) => {
        for (const line of text.split('\n').filter(Boolean)) {
          const name = line.split(' ')[0];
          const a = answers[line] ?? answers[name] ?? `@err ${name}: unknown command (try help)\n`;
          say(`I (123) app: 1 fps  0% scr/s\n${a}`);
        }
      },
      close: () => close(), closed,
    };
  };
}

test('console session: output, interleaved logs, errors and crashes kept apart', async () => {
  const c = await openConsole('fake', { open: fakeConsole({
    mem: 'internal  free   51543  min    9783  largest   17408\nlvgl stack left 6568\n@ok mem 1\n',
    knob: '@err knob: the knob queue is full\n',
    view: 'screen energy\n@ok view 0\n',
    boom: 'Guru Meditation Error: Core  0 panic\'ed (LoadProhibited)\n@ok boom 0\n',
  }) });
  const m = await c.run('mem');
  assert.equal(m.ok, true);
  assert.equal(m.lines.length, 2);                         // the fps log line is not output
  assert.equal(m.logs.length, 1);
  assert.deepEqual(parse.mem(m.lines.join('\n')), { internal: 51543, internalMin: 9783, largest: 17408, stack: 6568 });
  const k = await c.run('knob 3');
  assert.equal(k.ok, false);
  assert.equal(k.error, 'the knob queue is full');
  assert.equal((await c.run('nope')).ok, false);
  assert.equal(parse.screen((await c.run('view')).lines.join('\n')), 'energy');
  assert.equal(c.crashed, null);
  await c.run('boom');
  assert.match(c.crashed, /Guru Meditation/);
  c.close();
});

test('radar console output parses', () => {
  const st = parse.radar([
    'radar scope  zoom 12  range 20.0  centre EHRD  aircraft 41  poll 2  sel 484000  airport EHAM  open airport  hover -1  layers 11001',
    'centre_here 179 306', 'row wifi ok MyNet', 'row map ok 399 airports', 'row traffic ok 41 aircraft'].join('\n'));
  assert.deepEqual({ ...st, rows: undefined }, {
    scope: true, zoom: 12, range: 20, aircraft: 41, poll: 2, hover: -1, centre: 'EHRD', sel: '484000', airport: 'EHAM',
    open: 'airport', layers: '11001', centreHere: [179, 306], rows: undefined });
  assert.deepEqual(st.rows.map, { state: 'ok', text: '399 airports' });
  assert.equal(parse.radar('radar loading\nrow wifi busy joining\nrow map ok 399 airports\nrow traffic wait \n').scope, false);
  assert.equal(parse.radar('screen home'), null);
  assert.deepEqual(parse.aircraft('ac 484000 200 150 KLM100 labelled\nac 3C6444 -5 20 DLH4\n'),
    [{ hex: '484000', x: 200, y: 150, cs: 'KLM100' }, { hex: '3C6444', x: -5, y: 20, cs: 'DLH4' }]);
  assert.deepEqual(parse.airports('apt EHRD 244 122 centre\napt EHLE 10 300\n'),
    [{ ident: 'EHRD', x: 244, y: 122, centre: true }, { ident: 'EHLE', x: 10, y: 300, centre: false }]);
  assert.equal(parse.radarCentre('name "Knob"  haptics 1  onboarded 1  radar_centre ""'), '');
  assert.equal(parse.psram('psram     free 5123456  min 5000000  largest 4000000'), 5123456);
  assert.deepEqual(parse.refr('refr full 5 x  avg 21.40 ms  max 23.10 ms  screen radar'), { avg: 21.4, max: 23.1 });
  const z = parse.zoom('zoom: 3 in, 3 out, 200 ms apart\n  in    23.8 NM  detent   6.10 ms  frame  20.00 ms  total  26.10 ms\n'
    + '  avg detent 6.20 ms  frame 21.30 ms  total 27.50 ms  max total 31.00 ms\nradar prof, 2.1 s:\n'
    + 'section         runs    avg ms    max ms   last ms % time\nzoom               6      6.20      7.00      6.10   1.8%\n'
    + 'bg task            2     80.00     82.00     79.00   7.6%\n rain              2     60.00     61.00     59.00   5.7%\n');
  assert.deepEqual([z.detent, z.frame, z.total, z.max], [6.2, 21.3, 27.5, 31]);
  assert.deepEqual(z.rows.zoom, { runs: 6, avg: 6.2, max: 7 });
  assert.deepEqual(z.rows.rain, { runs: 2, avg: 60, max: 61 });
  assert.equal(z.rows['bg task'].runs, 2);
  assert.equal(parse.zoom('radar: not in the radar'), null);
});

test('console session: a restart it asked for is no crash; one it did not is', async () => {
  const c = await openConsole('fake', { open: fakeConsole({
    soft: 'ESP-ROM:esp32s3-20210327\nrst:0x3 (RTC_SW_SYS_RST),boot:0x8 (SPI_FAST_FLASH_BOOT)\n@ok soft 0\n',
  }) });
  c.expectRestart = true;
  await c.run('soft');
  assert.equal(c.crashed, null);
  c.expectRestart = false;
  await c.run('soft');
  assert.match(c.crashed, /RTC_SW_SYS_RST/);
  c.close();
});

/* A knob that restarts into the radar and out of it, keeping its state across connections. With
 * drop, the port goes away at each restart and comes back, as USB may. */
function restartingKnob({ drop = false } = {}) {
  const st = { mode: 'home', up: 100, open: '-', opens: 0 };
  return (port, onData) => {
    st.opens++;
    let close;
    const closed = new Promise((r) => { close = r; });
    let alive = true;
    const say = (t) => setTimeout(() => alive && onData(Buffer.from(t)), 1);
    const restart = (mode) => {
      say('ESP-ROM:esp32s3-20210327\nrst:0x3 (RTC_SW_SYS_RST),boot:0x8 (SPI_FAST_FLASH_BOOT)\n');
      st.mode = mode; st.up = 1; st.open = '-';
      if (drop) setTimeout(() => { alive = false; close(); }, 5);
    };
    const answer = (line) => {
      const [name, ...a] = line.split(' ');
      st.up += 1;
      switch (name) {
        case 'info': return `knob_starter 1.0\nup ${st.up}.0 s  reset reason 3  screen ${st.mode === 'radar' ? 'radar' : 'home'}\n@ok info 1\n`;
        case 'view': return `screen ${st.mode === 'radar' ? 'radar' : 'home'}\n@ok view 0\n`;
        case 'open':
          if (a[0] === 'radar' && st.mode === 'home') { restart('radar'); return ''; }
          return `screen ${st.mode}\n@ok open 1\n`;
        case 'reboot': restart('home'); return '@ok reboot 0\n';
        case 'wake': case 'wait': return `@ok ${name} 0\n`;
        case 'mem': return 'internal  free   91543  min    9783  largest   47408\ndma       free   61543  min    9783  largest   17408\n'
          + 'psram     free 6123456  min 6000000  largest 5000000\nlvgl stack left 6568\n@ok mem 1\n';
        case 'radar':
          if (st.mode !== 'radar') return '@err radar: not in the radar (open radar)\n';
          return `radar scope  zoom 12  range 20.0  centre HOME  aircraft 3  poll 1  sel 000000  airport -  open ${st.open}  hover -1  layers 11001\n`
            + 'row wifi ok Net\nrow map ok 399 airports\nrow traffic ok 3 aircraft\n@ok radar 2\n';
        case 'press':                    // a long press opens the ring; lifted on Exit (the bottom): out
          if (st.mode === 'radar' && Math.abs(+a[0] - 180) < 30 && +a[1] > 290 && +a[2] >= 500) { restart('home'); return ''; }
          return '@ok press 900\n';
        case 'tap':
          if (st.open !== '-') st.open = '-';
          return '@ok tap 140\n';
        default: return `@err ${name}: unknown command (try help)\n`;
      }
    };
    return {
      send: (text) => { for (const line of text.split('\n').filter(Boolean)) say(answer(line)); },
      close: () => { alive = false; close(); }, closed, st,
    };
  };
}

for (const drop of [false, true]) {
  test(`e2e suite: into the radar and out again${drop ? ', the port going away each time' : ''}`, async () => {
    const open = restartingKnob({ drop });
    let text = '';
    const out = { write: (s) => { text += s; } };
    const r = await runSuite('fake', { open, out, only: 'radar: the menu item', answerMs: 200, restartMs: 8000 });
    assert.equal(r.failed, 0, text);
    assert.equal(r.passed, 2, text);
    assert.equal(r.crashed, null);
    assert.deepEqual(r.results.map((x) => x.name), [
      'radar: the menu item restarts the knob into the radar; its map loads',
      'radar: Exit in the ring menu restarts the knob into its own screens']);
  });
}

test('e2e suite: a reboot nobody asked for still fails it', async () => {
  const knob = restartingKnob();
  const open = (port, onData) => {
    const s = knob(port, onData);
    const send = s.send;
    s.send = (text) => { if (text.trim() === 'mem') s.st.up = 0; send(text); };   // quietly back to 0 s
    return s;
  };
  const r = await runSuite('fake', { open, out: { write() {} }, only: 'home screen with RAM' });
  assert.ok(r.results.some((x) => x.name === 'no reboot during the suite' && x.status === 'fail'),
    JSON.stringify(r.results.map((x) => [x.name, x.status, x.why])));
});
