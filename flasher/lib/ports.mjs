// List serial ports with USB VID:PID, cross-platform.
// Primary: pyserial's list_ports (ships with esptool). Fallbacks: PowerShell (Windows),
// /dev scan (macOS/Linux). $KNOB_LISTPORTS overrides the command (used by tests).

import { readdirSync, readFileSync, realpathSync, existsSync } from 'node:fs';
import { join, dirname, basename } from 'node:path';
import { run } from './esptool.mjs';
import { KNOWN_USB_IDS } from './targets.mjs';

/** Parse `python -m serial.tools.list_ports -v` output. */
export function parsePyserial(out) {
  const ports = [];
  let cur = null;
  for (const raw of out.split(/\r?\n/)) {
    const line = raw.replace(/\s+$/, '');
    if (!line) continue;
    if (/^\d+ ports? found/.test(line.trim())) continue;
    if (!/^\s/.test(line)) {
      cur = { device: line.trim(), desc: '', usbId: null };
      ports.push(cur);
    } else if (cur) {
      const t = line.trim();
      if (t.startsWith('desc:')) cur.desc = t.slice(5).trim();
      const m = /VID:PID=([0-9A-F]{4}):([0-9A-F]{4})/i.exec(t);
      if (m) cur.usbId = `${m[1]}:${m[2]}`.toUpperCase();
    }
  }
  return ports;
}

/** Linux: walk up sysfs from the tty to the USB device to read VID:PID (no Python needed). */
export function linuxUsbId(dev, sysRoot = '/sys/class/tty') {
  try {
    let d = realpathSync(join(sysRoot, basename(dev), 'device'));
    for (let i = 0; i < 5 && d !== '/'; i++, d = dirname(d)) {
      const v = join(d, 'idVendor');
      if (existsSync(v)) {
        const vid = readFileSync(v, 'utf8').trim();
        const pid = readFileSync(join(d, 'idProduct'), 'utf8').trim();
        return `${vid}:${pid}`.toUpperCase();
      }
    }
  } catch { /* not a USB tty */ }
  return null;
}

/** Parse PowerShell "Name|DeviceID" lines, e.g. "USB-SERIAL CH340 (COM7)|USB\VID_1A86&PID_7523\5&..." */
export function parsePowershell(out) {
  const ports = [];
  for (const line of out.split(/\r?\n/)) {
    const [name, id = ''] = line.split('|');
    const com = /\((COM\d+)\)/.exec(name || '');
    if (!com) continue;
    const v = /VID_([0-9A-F]{4})&PID_([0-9A-F]{4})/i.exec(id);
    ports.push({ device: com[1], desc: name.trim(), usbId: v ? `${v[1]}:${v[2]}`.toUpperCase() : null });
  }
  return ports;
}

export async function listPorts(esp, { allPorts = false } = {}) {
  let ports = null;

  if (process.env.KNOB_LISTPORTS) {
    const [cmd, ...pre] = process.env.KNOB_LISTPORTS.split(' ');
    ports = parsePyserial((await run(cmd, pre, { timeoutMs: 15000 })).out);
  } else if (esp?.python && !esp.bundled) {
    const r = await run(esp.python, ['-m', 'serial.tools.list_ports', '-v'], { timeoutMs: 15000 });
    if (r.code === 0) ports = parsePyserial(r.out);
  }
  if (!ports && !esp?.bundled) {
    for (const py of process.platform === 'win32' ? ['py', 'python'] : ['python3', 'python']) {
      const r = await run(py, ['-m', 'serial.tools.list_ports', '-v'], { timeoutMs: 15000 });
      if (r.code === 0) { ports = parsePyserial(r.out); break; }
    }
  }
  if (!ports && process.platform === 'win32') {
    const ps = "Get-CimInstance Win32_PnPEntity | Where-Object { $_.Name -match '\\(COM\\d+\\)' } | ForEach-Object { $_.Name + '|' + $_.DeviceID }";
    const r = await run('powershell', ['-NoProfile', '-Command', ps], { timeoutMs: 20000 });
    if (r.code === 0) ports = parsePowershell(r.out);
  }
  if (!ports && process.platform !== 'win32') {
    const pat = process.platform === 'darwin' ? /^cu\.(usbmodem|usbserial|wchusbserial|SLAB)/ : /^tty(ACM|USB)\d+$/;
    try {
      ports = readdirSync('/dev').filter((d) => pat.test(d)).map((d) => ({
        device: '/dev/' + d, desc: '',
        usbId: process.platform === 'linux' ? linuxUsbId(d) : null,
      }));
    } catch { ports = []; }
  }
  ports ??= [];
  // Without VID:PID info (bare /dev scan) we cannot filter; keep them all.
  if (allPorts || ports.every((p) => !p.usbId)) return ports;
  return ports.filter((p) => p.usbId && KNOWN_USB_IDS.has(p.usbId));
}
