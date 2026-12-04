// Read-only serial monitor with zero dependencies (no pyserial, no native addons), so it works
// inside the compiled binary. The ESP32-S3 console runs over its native USB-Serial/JTAG port,
// which ignores the baud rate, so plain file reads are enough on Linux/macOS. On Windows the
// built-in System.IO.Ports class (PowerShell 5.1+, present on every Windows 10/11) is used.
//
// It never toggles DTR/RTS, so opening the monitor does not reset the chip or force it into
// download mode.

import { createReadStream, existsSync, createWriteStream } from 'node:fs';
import { spawn, spawnSync } from 'node:child_process';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function openUnix(port, onData) {
  const flag = process.platform === 'darwin' ? '-f' : '-F';
  spawnSync('stty', [flag, port, '115200', 'raw', '-echo', '-hupcl'], { stdio: 'ignore' });
  return new Promise((resolve) => {
    const s = createReadStream(port, { highWaterMark: 256 });
    s.on('data', onData);
    s.on('error', () => resolve('lost'));
    s.on('end', () => resolve('lost'));
    s.on('close', () => resolve('lost'));
    openUnix.current = s;
  });
}

function openWindows(port, onData) {
  const ps = [
    `$p = New-Object System.IO.Ports.SerialPort '${port}',115200`,
    '$p.DtrEnable = $false; $p.RtsEnable = $false; $p.ReadTimeout = 200',
    '$p.Open()',
    'while ($true) { $s = $p.ReadExisting(); if ($s) { [Console]::Out.Write($s); [Console]::Out.Flush() } else { Start-Sleep -Milliseconds 20 } }',
  ].join('; ');
  return new Promise((resolve) => {
    const c = spawn('powershell', ['-NoProfile', '-NonInteractive', '-Command', ps], { windowsHide: true });
    c.stdout.on('data', onData);
    c.on('close', () => resolve('lost'));
    openWindows.current = c;
  });
}

/**
 * Stream `port` to `out` until Ctrl+C, `untilMs` elapses, or `stopWhen(text)` returns true.
 * Re-attaches automatically when the port disappears and comes back (chip reset).
 */
export async function monitor(port, { out = process.stdout, untilMs = 0, stopWhen = null, logFile = null, note = (m) => out.write(m + '\n') } = {}) {
  let stopped = false;
  const log = logFile ? createWriteStream(logFile, { flags: 'a' }) : null;
  let tail = '';
  const stop = () => {
    stopped = true;
    openUnix.current?.destroy?.();
    openWindows.current?.kill?.();
  };
  const onSig = () => { note('\n[monitor closed]'); stop(); };
  process.once('SIGINT', onSig);
  const timer = untilMs ? setTimeout(stop, untilMs) : null;
  const onData = (buf) => {
    const s = buf.toString('utf8');
    out.write(s);
    log?.write(s);
    if (stopWhen) {
      tail = (tail + s).slice(-4096);
      if (stopWhen(tail)) stop();
    }
  };

  note(`[monitor ${port} – press Ctrl+C to quit]${logFile ? ` (saving to ${logFile})` : ''}`);
  while (!stopped) {
    const isWin = process.platform === 'win32';
    if (!isWin && !existsSync(port)) {
      // port vanished (USB re-enumeration after reset): wait up to 15 s for it
      let back = false;
      for (let i = 0; i < 30 && !stopped; i++) { await sleep(500); if (existsSync(port)) { back = true; break; } }
      if (!back) { note(`[${port} did not come back]`); break; }
    }
    await (isWin ? openWindows(port, onData) : openUnix(port, onData));
    if (!stopped) await sleep(500);
  }
  if (timer) clearTimeout(timer);
  process.removeListener('SIGINT', onSig);
  if (log) await new Promise((r) => log.end(r));
}
