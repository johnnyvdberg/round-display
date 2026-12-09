#!/usr/bin/env node
// Simulated knob for tests. One USB-C port, plug orientation selects the chip (CH445P).
// Acts as both esptool (default) and pyserial list_ports (argv[2] === 'list').
import { readFileSync, writeFileSync, truncateSync, openSync, closeSync, existsSync } from 'node:fs';

const SF = process.env.FAKE_STATE;
const st = JSON.parse(readFileSync(SF, 'utf8'));
const save = () => writeFileSync(SF, JSON.stringify(st, null, 2));
const v5 = !!st.v5;
const CHIPS = {
  s3: { port: '/dev/ttyACM0', usb: '303A:1001', desc: 'USB JTAG/serial debug unit', name: 'ESP32-S3 (QFN56) (revision v0.2)', mac: '3c:84:27:aa:bb:01', flash: '16MB' },
  esp32: { port: '/dev/ttyUSB0', usb: '1A86:7523', desc: 'USB Serial', name: 'ESP32-U4WDH (revision v3.1)', mac: '24:0a:c4:cc:dd:02', flash: '4MB' },
};
for (const k of Object.keys(st.ports ?? {})) CHIPS[k].port = st.ports[k];
const out = (s) => process.stdout.write(s + '\n');
const args = process.argv.slice(2);

if (args[0] === 'list') {
  if (st.unplugged) { out('no ports found'); process.exit(0); }
  const c = CHIPS[st.orientation];
  out(c.port); out(`    desc: ${c.desc}`); out(`    hwid: USB VID:PID=${c.usb} SER=X LOCATION=1-1`); out('1 ports found');
  process.exit(0);
}
if (args[0] === 'version') { out(v5 ? 'esptool v5.0.2' : 'esptool.py v4.8.1'); out(v5 ? '5.0.2' : '4.8.1'); process.exit(0); }

const opt = (name) => { const i = args.indexOf(name); return i >= 0 ? args[i + 1] : null; };
const chipArg = opt('--chip');
const port = opt('--port');
const cmds = ['flash_id', 'flash-id', 'read_flash', 'read-flash', 'write_flash', 'write-flash', 'verify_flash', 'verify-flash'];
const cmd = args.find((a) => cmds.includes(a));
st.calls = (st.calls || 0) + 1;
(st.log ??= []).push(args.join(' '));

const connected = CHIPS[st.orientation];
out(v5 ? 'esptool v5.0.2' : 'esptool.py v4.8.1');
out(`Serial port ${port}`);
if (port !== connected.port) { out(`A fatal error occurred: Could not open ${port}, the port is busy or doesn't exist.`); save(); process.exit(2); }
if (st.silent) { out('Connecting.......'); out('A fatal error occurred: Failed to connect to Espressif device: No serial data received.'); save(); process.exit(2); }
out('Connecting....');
const wantKey = chipArg === 'esp32s3' ? 's3' : chipArg === 'esp32' ? 'esp32' : null;
if (wantKey && wantKey !== st.orientation) {
  const n = { s3: 'ESP32-S3', esp32: 'ESP32' };
  out(`A fatal error occurred: This chip is ${n[st.orientation]}, not ${n[wantKey]}. Wrong --chip argument?`);
  save(); process.exit(2);
}
if (v5) { out(`Connected to ${connected.name.split(' ')[0]} on ${port}:`); out(`Chip type:          ${connected.name}`); out(`MAC:                ${connected.mac}`); }
else { out(`Detecting chip type... ${connected.name.split(' ')[0]}`); out(`Chip is ${connected.name}`); out(`MAC: ${connected.mac}`); }

if (cmd === 'flash_id' || cmd === 'flash-id') {
  out(`Detected flash size: ${connected.flash}`);
  // user flips the plug after seeing the wrong chip N times
  if (st.expect && st.expect !== st.orientation) {
    st.wrongSeen = (st.wrongSeen || 0) + 1;
    if (st.wrongSeen >= (st.flipAfter ?? 1)) { st.orientation = st.expect; st.wrongSeen = 0; }
  }
  save(); process.exit(0);
}
if (cmd === 'read_flash' || cmd === 'read-flash') {
  const i = args.indexOf(cmd);
  const offset = parseInt(args[i + 1], 16);
  const size = parseInt(args[i + 2], 16);
  const file = args[i + 3];
  st.reads = (st.reads || 0) + 1;
  // corruptReads: list of read-call numbers (1-based) that come in corrupt, or 'all'
  if (st.corruptReads === 'all' || (st.corruptReads ?? []).includes(st.reads)) {
    out('A fatal error occurred: Corrupt data, expected 0x1000 bytes but received 0xd0c bytes.');
    writeFileSync(file, Buffer.alloc(Math.min(size, 0x1000)));
    save(); process.exit(2);
  }
  for (const p of [10, 50, 100]) out(`${Math.round(size * p / 100)} (${p} %)`);
  if (st.shortBackup) { closeSync(openSync(file, 'w')); truncateSync(file, size - 1); }
  else {
    // every 4 KB sector holds its own sector number, so tests can check pieces landed in order
    const b = Buffer.alloc(size);
    for (let k = 0; k < size; k += 4) b.writeUInt32LE(((offset + k) >>> 12), k);
    writeFileSync(file, b);
  }
  out(`Read ${size} bytes at 0x${offset.toString(16).padStart(8, '0')} in 1.0 seconds`);
  save(); process.exit(0);
}
if (cmd === 'verify_flash' || cmd === 'verify-flash') {
  // verifyMismatch: offsets (numbers) whose region differs on the "chip"
  const rest = args.slice(args.indexOf(cmd) + 1);
  let bad = false;
  (st.verified ??= []);
  for (let k = 0; k + 1 < rest.length; k += 2) {
    const off = parseInt(rest[k], 16);
    const size = existsSync(rest[k + 1]) ? readFileSync(rest[k + 1]).length : 0;
    st.verified.push(off);
    out(`Verifying 0x${size.toString(16)} (${size}) bytes at 0x${off.toString(16).padStart(8, '0')} in flash against '${rest[k + 1]}'...`);
    const same = !(st.verifyMismatch ?? []).includes(off);
    bad ||= !same;
    out(v5 ? (same ? 'Verification successful (digest matched).' : 'Verification failed (digest mismatch).')
      : (same ? '-- verify OK (digest matched)' : '-- verify FAILED (digest mismatch)'));
  }
  out('Hard resetting via RTS pin...');
  if (bad) out('A fatal error occurred: Verification failed.');
  save(); process.exit(bad ? 2 : 0);
}
if (cmd === 'write_flash' || cmd === 'write-flash') {
  const i = args.indexOf(cmd);
  const rest = args.slice(i + 1).filter((a) => !a.startsWith('-') || /^0x/i.test(a));
  // pairs: offset file (skip option values like dio/16MB/80m)
  const pairs = [];
  for (let k = 0; k < rest.length; k++) if (/^0x[0-9a-f]+$/i.test(rest[k]) && rest[k + 1]) { pairs.push([rest[k], rest[k + 1]]); k++; }
  (st.written ??= []).push({ chip: st.orientation, pairs, erase: args.includes('-e'), baud: opt('--baud') });
  for (const [o, f] of pairs) {
    if (!existsSync(f) && !existsSync(process.cwd() + '/' + f)) { out(`A fatal error occurred: No such file: ${f}`); save(); process.exit(2); }
    out(`Writing at ${o}... (50 %)`); out(`Writing at ${o}... (100 %)`);
    if (!st.badVerify) out('Hash of data verified.');
  }
  out('Hard resetting via RTS pin...');
  save(); process.exit(st.exitAfterWrite ?? 0);
}
out('unknown command'); save(); process.exit(2);
