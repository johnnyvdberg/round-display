// End-to-end tests against a simulated knob (test/fake-board.mjs). Run: npm test
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, writeFileSync, readFileSync, mkdirSync, existsSync, readdirSync, statSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { tmpdir } from 'node:os';
import { fileURLToPath } from 'node:url';
import { parseIdentity } from '../lib/esptool.mjs';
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
  assert.equal(r2.st.log.filter((l) => l.includes('read_flash')).length, 1);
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
