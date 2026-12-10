// Talking to knob_starter's serial console (knob_starter/main/console.c).
//
// Each command is one line; the knob answers with its output and then exactly one line
//   @ok <command> <ms>        or        @err <command>: <reason>
// Log lines from the rest of the firmware ("I (1234) tag: ...") can come in between: a
// session keeps them apart from the command's own output. Nothing here needs esptool: the
// port is only read and written, never reset.

import { readFileSync } from 'node:fs';
import { openSerial } from './monitor.mjs';

const LOG_LINE = /^[IWEDV] \(\d+\) /;
const DONE = /^@(ok|err) ([^\s:]+):? ?(.*)$/;
/* the firmware fell over: a panic, an assert or a watchdog */
export const CRASH = /Guru Meditation|abort\(\) was called|assert failed|stack overflow|Task watchdog got triggered|rst:0x[0-9a-f]+ \((?!POWERON)/i;
/* the reset line of a restart the firmware asked for (esp_restart); a panic prints its own line first */
export const SOFT_RESET = /rst:0x[0-9a-f]+ \((RTC_)?SW_(CPU|SYS)_RST/i;

/** Commands from a script file: one per line, # comments and blank lines skipped. */
export function readScript(file) {
  return readFileSync(file, 'utf8').split(/\r?\n/).map((l) => l.trim()).filter((l) => l && !l.startsWith('#'));
}

/** How long a command may take: its own wait plus room for the link. */
export function commandTimeout(cmd, base = 15000) {
  const [name, ...args] = cmd.trim().split(/\s+/);
  const n = (i, def) => (args[i] !== undefined && !Number.isNaN(+args[i]) ? +args[i] : def);
  switch (name) {
    case 'wait': return n(0, 1000) + base;
    case 'top': return n(0, 2000) + base;
    case 'perf': return n(0, 3000) + base;
    case 'knob': return Math.abs(n(0, 1)) * (n(1, 80) + 20) + base;
    case 'press': return n(2, 800) + base;
    case 'swipe': return n(4, 300) + base;
    case 'bench': return n(0, 1) * commandTimeout(args.slice(1).join(' '), 0) + base;
    default: return base;
  }
}

/**
 * An open console: `run(cmd)` resolves to { cmd, ok, ms, error, lines, logs }, where lines
 * are the command's output and logs the firmware's log lines that came meanwhile. `logs` and
 * `crashed` collect everything since the session started.
 */
export async function openConsole(port, { onLine = null, open = openSerial } = {}) {
  let buf = '';
  let waiter = null;            // { resolve, name, lines, logs }
  // expectRestart: set while a restart is asked for (the radar's way in and out), so its reset
  // line is not taken for a crash
  const session = { logs: [], crashed: null, gone: false, expectRestart: false };
  const take = (line) => {
    onLine?.(line);
    if (CRASH.test(line) && !session.crashed && !(session.expectRestart && SOFT_RESET.test(line))) session.crashed = line;
    const m = DONE.exec(line);
    if (m && waiter && (m[2] === waiter.name || m[3].startsWith('unknown command'))) {
      const w = waiter;
      waiter = null;
      w.resolve(m[1] === 'ok' ? { ok: true, ms: +m[3] || 0 } : { ok: false, error: m[3] });
      return;
    }
    if (LOG_LINE.test(line) || line.startsWith('@console') || CRASH.test(line)) {
      session.logs.push(line);
      waiter?.logs.push(line);
      return;
    }
    if (waiter && line.trim()) waiter.lines.push(line);
  };
  const serial = open(port, (data) => {
    buf += data.toString('utf8');
    let i;
    while ((i = buf.indexOf('\n')) >= 0) {
      take(buf.slice(0, i).replace(/\r$/, ''));
      buf = buf.slice(i + 1);
    }
  });
  serial.closed.then(() => { session.gone = true; waiter?.resolve({ ok: false, error: 'the port went away' }); });
  await new Promise((r) => setTimeout(r, 300));
  serial.send('\n');            // ends anything half-typed before us

  session.run = async (cmd, { timeoutMs } = {}) => {
    const name = cmd.trim().split(/\s+/)[0];
    if (session.gone) return { cmd, ok: false, error: 'the port went away', lines: [], logs: [] };
    const limit = timeoutMs ?? commandTimeout(cmd);
    const lines = [], logs = [];
    const r = await new Promise((resolve) => {
      waiter = { resolve, name, lines, logs };
      serial.send(cmd + '\n');
      setTimeout(() => {
        if (waiter?.resolve === resolve) { waiter = null; resolve({ ok: false, error: `no answer in ${Math.round(limit / 1000)} s` }); }
      }, limit);
    });
    await new Promise((res) => setTimeout(res, 20));   // log lines right behind the answer
    return { cmd, ...r, lines, logs };
  };
  session.close = () => serial.close();
  return session;
}

/**
 * Run `commands` in order on the knob at `port`, printing as it goes. Stops at the first
 * failure unless keepGoing. Returns { ok, results: [{ cmd, ok, ms, error, lines }] }.
 */
export async function runCommands(port, commands, { out = process.stdout, logs = false, keepGoing = false, open } = {}) {
  const c = await openConsole(port, {
    open,
    onLine: logs ? (l) => { if (LOG_LINE.test(l) || CRASH.test(l)) out.write(`  ${l}\n`); } : null,
  });
  const results = [];
  try {
    for (const cmd of commands) {
      out.write(`> ${cmd}\n`);
      const r = await c.run(cmd);
      for (const l of r.lines) out.write(`  ${l}\n`);
      results.push(r);
      if (!r.ok) out.write(`  ! ${r.error}\n`);
      if (!r.ok && !keepGoing) break;
      if (cmd.trim().split(/\s+/)[0] === 'reboot') break;
    }
  } finally {
    c.close();
  }
  const ran = results.length === commands.length || results.at(-1)?.cmd.trim().split(/\s+/)[0] === 'reboot';
  return { ok: ran && results.every((r) => r.ok), results };
}
