// Serial monitor with zero dependencies (no pyserial, no native addons), so it works
// inside the compiled binary. The ESP32-S3 console runs over its native USB-Serial/JTAG port,
// which ignores the baud rate, so plain file reads are enough on Linux/macOS. On Windows the
// built-in System.IO.Ports class (PowerShell 5.1+, present on every Windows 10/11) is used.
//
// It never toggles DTR/RTS, so opening the monitor does not reset the chip or force it into
// download mode. With `input`, keys typed in the terminal are sent to the chip (the revision
// probe asks "R = retry, Enter = accept"); with `input: 'line'` whole lines are sent, edited
// by the terminal as usual (knob_starter's command console); otherwise it only reads.

import { existsSync, createWriteStream, openSync, writeSync, closeSync, constants } from 'node:fs';
import { spawn, spawnSync } from 'node:child_process';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function openUnix(port, onData, input) {
  const flag = process.platform === 'darwin' ? '-f' : '-F';
  spawnSync('stty', [flag, port, '115200', 'raw', '-echo', '-hupcl'], { stdio: 'ignore' });
  // Keys are rare: open, write, close per key, so a reconnect (chip reset) never strands them.
  // -hupcl above keeps the close from dropping DTR.
  if (input) {
    openUnix.send = (buf) => {
      try {
        const fd = openSync(port, constants.O_WRONLY | constants.O_NOCTTY | constants.O_NONBLOCK);   // no create/truncate
        try { writeSync(fd, buf); } finally { closeSync(fd); }
      } catch { /* port gone for a moment: the key is lost, the chip asks again */ }
    };
  }
  // Read through `cat`: a read on a serial device that never returns would hold one of
  // Node's worker threads, and the process could not exit. A child can always be killed.
  return new Promise((resolve) => {
    const c = spawn('cat', [port], { stdio: ['ignore', 'pipe', 'ignore'] });
    c.stdout.on('data', onData);
    c.on('error', () => resolve('lost'));
    c.on('close', () => resolve('lost'));
    openUnix.current = { destroy: () => c.kill() };
  });
}

function openWindows(port, onData, input) {
  const ps = [
    `$p = New-Object System.IO.Ports.SerialPort '${port}',115200`,
    '$p.DtrEnable = $false; $p.RtsEnable = $false; $p.ReadTimeout = 200',
    '$p.Open()',
    // keys from our stdin go to the port (async read, so the loop never blocks on it)
    '$in = [Console]::OpenStandardInput(); $b = New-Object byte[] 64; $t = $in.ReadAsync($b, 0, 64)',
    'while ($true) { if ($t -and $t.IsCompleted) { if ($t.Result -gt 0) { $p.Write($b, 0, $t.Result); $t = $in.ReadAsync($b, 0, 64) } else { $t = $null } }; ' +
      '$s = $p.ReadExisting(); if ($s) { [Console]::Out.Write($s); [Console]::Out.Flush() } else { Start-Sleep -Milliseconds 20 } }',
  ].join('; ');
  return new Promise((resolve) => {
    const c = spawn('powershell', ['-NoProfile', '-NonInteractive', '-Command', ps],
      { windowsHide: true, stdio: [input ? 'pipe' : 'ignore', 'pipe', 'pipe'] });
    if (input) openWindows.send = (buf) => { try { c.stdin.write(buf); } catch { /* gone */ } };
    c.stdout.on('data', onData);
    c.on('close', () => resolve('lost'));
    openWindows.current = c;
  });
}

/**
 * Stream `port` to `out` until Ctrl+C, `untilMs` elapses, or `stopWhen(text)` returns true.
 * Re-attaches automatically when the port disappears and comes back (chip reset).
 */
export async function monitor(port, { out = process.stdout, untilMs = 0, stopWhen = null, logFile = null, input = false, note = (m) => out.write(m + '\n') } = {}) {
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
  // Keys go to the chip one at a time (raw mode), so Ctrl+C arrives as a byte: handle it here.
  // Line mode leaves the terminal cooked: it edits the line, Ctrl+C is SIGINT.
  const lines = input === 'line';
  const keys = lines ? true : input && process.stdin.isTTY;
  const onKey = (buf) => {
    if (buf.includes(0x03)) { onSig(); return; }
    (openUnix.send ?? openWindows.send)?.(buf);
  };
  if (keys) {
    if (!lines) process.stdin.setRawMode(true);
    process.stdin.resume();
    process.stdin.on('data', onKey);
  }
  const timer = untilMs ? setTimeout(stop, untilMs) : null;
  let lastChar = '\n';
  const onData = (buf) => {
    const s = buf.toString('utf8');
    if (s) lastChar = s.at(-1);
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
    await (isWin ? openWindows(port, onData, keys) : openUnix(port, onData, keys));
    openWindows.send = null;
    if (!stopped) await sleep(500);
  }
  if (timer) clearTimeout(timer);
  if (lastChar !== '\n') out.write('\n');     // stopped mid-line (e.g. on "Probe finished")
  process.removeListener('SIGINT', onSig);
  if (keys) {
    process.stdin.removeListener('data', onKey);
    if (!lines) process.stdin.setRawMode(false);
    process.stdin.pause();
  }
  if (log) await new Promise((r) => log.end(r));
}

/**
 * Open `port` for a program to talk to: { send(text), close(), closed } where `closed`
 * resolves when the port goes away. Bytes arrive at onData. No DTR/RTS changes.
 */
export function openSerial(port, onData) {
  const isWin = process.platform === 'win32';
  const closed = isWin ? openWindows(port, onData, true) : openUnix(port, onData, true);
  const send = isWin ? openWindows.send : openUnix.send;
  return {
    send: (text) => send?.(Buffer.from(text, 'utf8')),
    close: () => { openUnix.current?.destroy?.(); openWindows.current?.kill?.(); },
    closed,
  };
}
