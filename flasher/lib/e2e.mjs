// End-to-end tests for knob_starter, run on a real knob over its serial console
// (lib/console.mjs). "knob-flash test" runs them; each test drives the knob the way a person
// would (turns, taps, long presses, screens, Wi-Fi) and checks what the firmware reports.
//
// The suite leaves the knob as it found it: home screen, Wi-Fi off, stress test off. Tests
// that need something the knob may not have (energy data from Home Assistant, a haptic
// driver) are skipped, not failed, when it isn't there. Any crash, assert or watchdog line in
// the log fails the test that was running.

import { openConsole } from './console.mjs';

export class Skip extends Error {}
class Fail extends Error {}

const check = (cond, msg) => { if (!cond) throw new Fail(msg); };

/* ---- parsers for the console's output ---- */
const num = (re, text) => { const m = re.exec(text); return m ? +m[1] : NaN; };
export const parse = {
  mem: (t) => ({
    internal: num(/internal\s+free\s+(\d+)/, t), internalMin: num(/internal\s+free\s+\d+\s+min\s+(\d+)/, t),
    largest: num(/internal\s+free\s+\d+\s+min\s+\d+\s+largest\s+(\d+)/, t), stack: num(/lvgl stack left (\d+)/, t),
  }),
  perf: (t) => ({ fps: num(/fps ([\d.]+)/, t), lvgl: num(/lvgl ([\d.]+)/, t), stack: num(/lvgl stack left (\d+)/, t) }),
  screen: (t) => (/screen (\S+)/.exec(t)?.[1] ?? '?'),
  asleep: (t) => /\(asleep\)/.test(t),
  uptime: (t) => num(/up ([\d.]+) s/, t),
  wifi: (t) => (/wifi (\S+)/.exec(t)?.[1] ?? '?'),
  listens80: (t) => /listen\s+local\s+80\b/.test(t),
  brightness: (t) => num(/brightness (\d+)/, t),
  rotation: (t) => num(/rotation (\d+)/, t),
};

/* Every test gets `k`: k(cmd) runs a command and returns its output text, failing the test
 * if the command fails. */
export const TESTS = [
  {
    name: 'console answers and reports the firmware',
    run: async (k) => {
      const t = await k('info');
      check(/knob_starter/.test(t), `info does not name knob_starter:\n${t}`);
      check(parse.uptime(t) > 0, 'no uptime');
    },
  },
  {
    name: 'home screen with RAM to spare',
    run: async (k) => {
      await k('wake');
      check(parse.screen(await k('open home')) === 'home', 'open home did not reach home');
      const m = parse.mem(await k('mem'));
      check(m.internal > 30000, `internal RAM free ${m.internal} B at home, want > 30000`);
      check(m.stack > 2048, `LVGL stack left ${m.stack} B, want > 2048`);
    },
  },
  {
    name: 'long press opens the menu, nothing lit under a centred finger',
    run: async (k) => {
      await k('open home');
      await k('touchlog on');
      try {
        await k('hold 180 180 1600');
        const opening = await k('wait 1000', { logs: true });        // the menu opens in here
        check(parse.screen(await k('view')) === 'menu', 'the menu did not open on a long press');
        const held = await k('wait 900', { logs: true });            // and the finger lifts here
        const hovered = `${opening}\n${held}`.split('\n').filter((l) => /menu hover [0-9]/.test(l));
        check(!hovered.length, `a segment lit with the finger in the middle: ${hovered.join('; ')}`);
      } finally {
        await k('touchlog off');
      }
      check(parse.screen(await k('view')) === 'home', 'releasing in the middle did not close the menu');
    },
  },
  {
    name: 'menu: open and back home from the console',
    run: async (k) => {
      check(parse.screen(await k('open menu')) === 'menu', 'open menu');
      check(parse.screen(await k('open home')) === 'home', 'back home from the menu');
    },
  },
  {
    name: 'knob turns on home do not crash or leave home',
    run: async (k) => {
      await k('open home');
      await k('knob 6 60');
      await k('knob -6 60');
      check(parse.screen(await k('view')) === 'home', 'turning the knob left home');
    },
  },
  {
    name: 'energy pages: open, loop round with the knob, back home',
    run: async (k) => {
      const s = parse.screen(await k('open energy'));
      if (s !== 'energy') throw new Skip('no energy data from Home Assistant');
      await k('knob 9 120');                      // more turns than pages: must loop, not stop
      check(parse.screen(await k('view')) === 'energy', 'left the energy screen while turning');
      await k('knob -9 120');
      const p = parse.perf(await k('perf 3000'));
      check(p.stack > 2048, `LVGL stack left ${p.stack} B on the energy page`);
      await k('tap');
      check(parse.screen(await k('view')) === 'home', 'a tap on energy did not go home');
    },
  },
  {
    name: 'settings screen opens and closes',
    run: async (k) => {
      check(parse.screen(await k('open settings')) === 'settings', 'open settings');
      check(parse.screen(await k('open home')) === 'home', 'close settings');
    },
  },
  {
    name: 'display: brightness and rotation with the knob',
    run: async (k) => {
      check(parse.screen(await k('open display')) === 'display', 'open display');
      const b0 = parse.brightness(await k('settings'));
      const r0 = parse.rotation(await k('settings'));
      const dir = b0 > 50 ? -1 : 1;
      await k(`knob ${2 * dir} 120`);
      const b1 = parse.brightness(await k('settings'));
      check(b1 === b0 + 10 * dir, `brightness ${b0} -> ${b1} after two detents`);
      await k(`knob ${-2 * dir} 120`);
      check(parse.brightness(await k('settings')) === b0, 'brightness did not come back');
      await k('tap 244 246');                     // the Rotation choice
      await k('knob 1 120');
      check(parse.rotation(await k('settings')) === (r0 + 90) % 360, 'one detent did not turn the screen 90 degrees');
      check(parse.screen(await k('view')) === 'display', 'left the display screen while turning');
      await k('knob -1 120');
      check(parse.rotation(await k('settings')) === r0, 'rotation did not come back');
      check(parse.screen(await k('open home')) === 'home', 'close display');
    },
  },
  {
    name: 'Wi-Fi setup: page server up, and everything given back when it closes',
    run: async (k) => {
      await k('open home');
      // The first start after boot keeps lwIP's task (tiT) until a restart (netcfg.c; the
      // screen's Done restarts, the console doesn't). A warm-up round first, then nothing may stick.
      await k('wifi setup');
      await k('wifi off');
      const before = parse.mem(await k('mem'));
      for (let i = 1; i <= 3; i++) {
        await k('wifi setup');
        check(['setup', 'setup-joined'].includes(parse.wifi(await k('wifi status'))), `round ${i}: not in setup`);
        check(parse.listens80(await k('wifi tcp')), `round ${i}: the setup page server is not listening on port 80`);
        const on = parse.mem(await k('mem'));
        check(on.internal > 6000, `round ${i}: only ${on.internal} B internal RAM with Wi-Fi on`);
        await k('wifi off');
        check(!parse.listens80(await k('wifi tcp')), `round ${i}: port 80 still open after Wi-Fi off`);
      }
      const after = parse.mem(await k('mem'));
      check(after.internal > before.internal - 3000,
        `internal RAM ${before.internal} -> ${after.internal} B after 3 Wi-Fi rounds: not given back`);
    },
  },
  {
    name: 'Wi-Fi screen from the UI starts Wi-Fi; leaving it stops it',
    run: async (k) => {
      check(parse.screen(await k('open wifi')) === 'wifi', 'open wifi');
      check(parse.wifi(await k('wifi status')) !== 'off', 'the Wi-Fi screen did not start Wi-Fi');
      check(parse.screen(await k('open home')) === 'home', 'close the Wi-Fi screen');
      check(parse.wifi(await k('wifi status')) === 'off', 'Wi-Fi still on after leaving its screen');
    },
  },
  {
    name: 'stress test: full-screen redraw at a usable frame rate',
    run: async (k) => {
      await k('open home');
      await k('stress on');
      try {
        const p = parse.perf(await k('perf 3000'));
        check(p.fps >= 15, `${p.fps} fps under the stress test, want >= 15`);
        check(p.stack > 2048, `LVGL stack left ${p.stack} B`);
      } finally {
        await k('stress off');
      }
    },
  },
  {
    name: 'screen sleeps and wakes',
    run: async (k) => {
      await k('sleep');
      check(parse.asleep(await k('view')), 'sleep did not turn the screen off');
      await k('wake');
      check(!parse.asleep(await k('view')), 'wake did not turn the screen on');
      check(parse.screen(await k('view')) === 'home', 'waking does not show home');
    },
  },
  {
    /* The panel once came back from a restart out of light sleep in its power-on state (white
     * noise on screen). The firmware reads it back and sends the init table again. */
    name: 'panel repairs itself on wake after losing its settings',
    run: async (k) => {
      const heals = (t) => Number((/re-initialised (\d+) times/.exec(t) || [])[1]);
      const good = (t) => /0A RDDPM power mode\s+8C/.test(t) && /0E RDDSM signal mode\s+80/.test(t);
      const n0 = heals(await k('lcd regs', { allowFail: true }) || '');
      if (Number.isNaN(n0)) throw new Skip('firmware has no lcd command');
      await k('sleep');
      await k('lcd swreset');
      await k('wake');
      const t = await k('lcd regs');
      check(heals(t) === n0 + 1 && good(t), `not repaired on wake:\n${t}`);
    },
  },
  {
    name: 'haptics play',
    run: async (k) => {
      const r = await k('haptic 1', { allowFail: true });
      if (r === null) throw new Skip('no haptic driver');
    },
  },
  {
    name: 'settings survive (onboarded, so no setup screen at boot)',
    run: async (k) => {
      const t = await k('settings');
      check(/onboarded 1/.test(t), `onboarded is not set:\n${t}`);
    },
  },
];

/**
 * Run the suite on the knob at `port`. Returns { passed, failed, skipped, results }.
 * `only`: a substring of test names to run.
 */
export async function runSuite(port, { out = process.stdout, only = null, verbose = false, open } = {}) {
  const c = await openConsole(port, { open });
  const results = [];
  const startUp = parse.uptime((await c.run('info')).lines.join('\n'));
  try {
    for (const t of TESTS.filter((x) => !only || x.name.toLowerCase().includes(only.toLowerCase()))) {
      const t0 = Date.now();
      const crashedBefore = c.crashed;
      const transcript = [];
      const k = async (cmd, { logs = false, allowFail = false } = {}) => {
        const r = await c.run(cmd);
        transcript.push(`> ${cmd}`, ...r.lines.map((l) => `  ${l}`), ...(r.ok ? [] : [`  ! ${r.error}`]));
        if (c.crashed && c.crashed !== crashedBefore) throw new Fail(`the knob crashed: ${c.crashed}`);
        if (!r.ok) { if (allowFail) return null; throw new Fail(`"${cmd}" failed: ${r.error}`); }
        return [...r.lines, ...(logs ? r.logs : [])].join('\n');
      };
      let status = 'pass', why = '';
      try {
        await t.run(k);
      } catch (e) {
        status = e instanceof Skip ? 'skip' : 'fail';
        why = e.message;
        if (!(e instanceof Skip) && !(e instanceof Fail)) why = `${e.stack ?? e}`;
      }
      const ms = Date.now() - t0;
      results.push({ name: t.name, status, why, ms, transcript });
      const mark = status === 'pass' ? '✓' : status === 'skip' ? '-' : '✗';
      out.write(`${mark} ${t.name} (${(ms / 1000).toFixed(1)} s)${why ? `\n    ${why.replace(/\n/g, '\n    ')}` : ''}\n`);
      if (status === 'fail' && verbose) out.write(transcript.map((l) => `      ${l}`).join('\n') + '\n');
      if (c.gone) break;
    }
    // A reboot in the middle shows as the uptime going backwards.
    const endUp = parse.uptime((await c.run('info')).lines.join('\n'));
    if (startUp > 0 && !(endUp > startUp)) results.push({ name: 'no reboot during the suite', status: 'fail', why: `uptime ${startUp} s -> ${endUp} s`, ms: 0, transcript: [] });
    await c.run('open home');
  } finally {
    c.close();
  }
  const count = (s) => results.filter((r) => r.status === s).length;
  return { passed: count('pass'), failed: count('fail'), skipped: count('skip'), results, crashed: c.crashed };
}
