// End-to-end tests for knob_starter, run on a real knob over its serial console
// (lib/console.mjs). "knob-flash test" runs them; each test drives the knob the way a person
// would (turns, taps, long presses, screens, Wi-Fi) and checks what the firmware reports.
//
// The radar is an app of its own that the knob restarts into and out of: its tests run last,
// after a deliberate restart into it, and end with its Exit (another restart). The suite checks
// for unexpected reboots between those.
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
  lit: (t) => (/lit "([^"]*)"/.exec(t)?.[1] ?? null),
  asleep: (t) => /\(asleep\)/.test(t),
  uptime: (t) => num(/up ([\d.]+) s/, t),
  wifi: (t) => (/wifi (\S+)/.exec(t)?.[1] ?? '?'),
  listens80: (t) => /listen\s+local\s+80\b/.test(t),
  /* "ota": the app slots: running / other / boots, each "<label> <version> state <state>" */
  ota: (t) => Object.fromEntries([...t.matchAll(/^(running|other|boots|undone) (\S+) (.+?) state (\S+)$/gm)]
    .map((m) => [m[1], { slot: m[2], version: m[3], state: m[4] }])),
  /* "wifi selftest": the setup page's requests sent by the knob to itself */
  selftest: (t) => {
    const m = /^selftest (.*)$/m.exec(t);
    if (!m) return null;
    const f = Object.fromEntries([...m[1].matchAll(/(\w+)=(\S+)/g)].map((x) => [x[1], x[2]]));
    // "left" appears twice (httpd's, then dns's): matchAll keeps the last; read both in order
    const left = [...m[1].matchAll(/left=(\d+)/g)].map((x) => +x[1]);
    return { httpd: f.httpd, dns: f.dns, httpdLeft: left[0], dnsLeft: left[1], handedOff: +f.handed_off,
      failed: +f.failed, helperLeft: +f.helper_left, internal: +f.internal_free };
  },
  psram: (t) => num(/psram\s+free\s+(\d+)/, t),
  refr: (t) => ({ avg: num(/avg ([\d.]+) ms/, t), max: num(/max ([\d.]+) ms/, t) }),
  /* "radar zoom": the detents' averages (ms), and the profiler's rows: { name: { runs, avg, max } } */
  zoom: (t) => {
    const m = /avg detent ([\d.]+) ms\s+frame ([\d.]+) ms\s+total ([\d.]+) ms\s+max total ([\d.]+) ms/.exec(t);
    const rows = {};
    for (const r of t.matchAll(/^(\s?[a-z][a-z ]*?)\s+(\d+)\s+([\d.]+)\s+([\d.]+)\s+[\d.]+\s+[\d.]+%$/gm))
      rows[r[1].trim()] = { runs: +r[2], avg: +r[3], max: +r[4] };
    return m ? { detent: +m[1], frame: +m[2], total: +m[3], max: +m[4], rows } : null;
  },
  /* "radar": the scope's state (null outside the radar) */
  radar: (t) => {
    const m = /^radar (scope|loading)/m.exec(t);
    if (!m) return null;
    const word = (re) => re.exec(t)?.[1] ?? null;
    const here = /centre_here (\d+) (\d+)/.exec(t);
    return {
      scope: m[1] === 'scope', zoom: num(/zoom (\d+)/, t), range: num(/range ([\d.]+)/, t),
      aircraft: num(/aircraft (\d+)/, t), poll: num(/poll (-?\d+)/, t), hover: num(/hover (-?\d+)/, t),
      centre: word(/centre (\S+)/), sel: word(/sel (\S+)/), airport: word(/airport (\S+)/), open: word(/open (\S+)/),
      layers: word(/layers (\d+)/), centreHere: here ? [+here[1], +here[2]] : null,
      rows: Object.fromEntries([...t.matchAll(/^row (\S+) (\S+) ?(.*)$/gm)].map((r) => [r[1], { state: r[2], text: r[3] }])),
    };
  },
  /* "radar ac", "radar apt": what is on the scope and where */
  aircraft: (t) => [...t.matchAll(/^ac (\S+) (-?\d+) (-?\d+) (\S+)/gm)].map((m) => ({ hex: m[1], x: +m[2], y: +m[3], cs: m[4] })),
  airports: (t) => [...t.matchAll(/^apt (\S+) (-?\d+) (-?\d+)( centre)?/gm)]
    .map((m) => ({ ident: m[1], x: +m[2], y: +m[3], centre: !!m[4] })),
  radarCentre: (t) => /radar_centre "([^"]*)"/.exec(t)?.[1] ?? null,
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
    name: 'update slots: two of them, the running one boots next and is not on trial for long',
    run: async (k) => {
      const o = parse.ota(await k('ota'));
      check(o.running && o.other && o.boots, 'no slot lines (a knob still on the old one-slot layout? flash it over USB once)');
      check(/^ota_[01]$/.test(o.running.slot) && /^ota_[01]$/.test(o.other.slot) && o.running.slot !== o.other.slot,
        `slots ${o.running.slot} / ${o.other.slot}`);
      check(o.boots.slot === o.running.slot, `runs ${o.running.slot} but boots ${o.boots.slot} next`);
      const up = parse.uptime(await k('info'));
      // a new version is kept after 30 s of running (ota.c): past that it can't still be on trial
      if (up > 35) check(o.running.state !== 'trial', `still on trial after ${up} s`);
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
    name: 'settings: the knob scrolls the list, a tap picks the middle row, Debug nests',
    run: async (k) => {
      const wait = () => k('perf 300');              // the scroll settles (120 ms)
      check(parse.screen(await k('open settings')) === 'settings', 'open settings');
      check(parse.lit(await k('view')) === 'Wi-Fi & setup', 'the first row is not lit');
      await k('knob -1 120');
      check(parse.lit(await k('view')) === 'Wi-Fi & setup', 'turned past the first row');
      await k('knob 5 120'); await wait();
      check(parse.lit(await k('view')) === 'Debug', 'five detents did not reach Debug');
      await k('tap');
      let v = await k('view');
      check(parse.screen(v) === 'debug', `the middle tap opened ${parse.screen(v)}, not Debug`);
      check(parse.lit(v) === 'FPS counter off', `Debug starts with "${parse.lit(v)}"`);
      await k('tap');
      check(parse.lit(await k('view')) === 'FPS counter on', 'the tap did not turn the fps counter on');
      await k('tap');
      check(parse.lit(await k('view')) === 'FPS counter off', 'the fps counter did not go off again');
      await k('knob 9 120'); await wait();
      check(parse.lit(await k('view')) === 'Back', 'the knob did not stop on Back');
      await k('tap');
      v = await k('view');
      check(parse.screen(v) === 'settings' && parse.lit(v) === 'Debug', 'Back did not return to Settings at Debug');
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
      const psramBefore = parse.psram(await k('mem'));
      for (let i = 1; i <= 3; i++) {
        await k('wifi setup');
        check(['setup', 'setup-joined'].includes(parse.wifi(await k('wifi status'))), `round ${i}: not in setup`);
        check(parse.listens80(await k('wifi tcp')), `round ${i}: the setup page server is not listening on port 80`);
        const on = parse.mem(await k('mem'));
        check(on.internal > 6000, `round ${i}: only ${on.internal} B internal RAM with Wi-Fi on`);
        // The page's own requests: its handlers run on a PSRAM stack and hand NVS work off
        // (flash_safe.c). One that touched flash itself would restart the knob right here.
        const st = parse.selftest(await k('wifi selftest'));
        check(st, `round ${i}: no selftest line`);
        check(st.httpd === 'psram', `round ${i}: the web server's stack is in ${st.httpd} RAM, not PSRAM`);
        check(st.dns === 'psram', `round ${i}: the DNS server's stack is in ${st.dns} RAM, not PSRAM`);
        check(st.handedOff >= 2 && st.failed === 0, `round ${i}: flash work handed off ${st.handedOff}, failed ${st.failed}`);
        check(st.httpdLeft > 2048, `round ${i}: web server stack: ${st.httpdLeft} B left`);
        check(st.helperLeft > 1024, `round ${i}: flash helper stack: ${st.helperLeft} B left`);
        await k('wifi off');
        check(!parse.listens80(await k('wifi tcp')), `round ${i}: port 80 still open after Wi-Fi off`);
      }
      const after = parse.mem(await k('mem'));
      check(after.internal > before.internal - 3000,
        `internal RAM ${before.internal} -> ${after.internal} B after 3 Wi-Fi rounds: not given back`);
      // PSRAM stacks are freed by a clean-up task when their task ends (vTaskDeleteWithCaps)
      check(parse.psram(await k('mem')) > psramBefore - 8192,
        'PSRAM not given back after 3 Wi-Fi rounds');
    },
  },
  {
    name: 'Wi-Fi screen joins the saved network and shows the page address',
    run: async (k) => {
      check(parse.screen(await k('open wifi')) === 'wifi', 'open wifi');
      let t = await k('wifi status');
      if (/ssid ""/.test(t)) { await k('open home'); throw new Skip('no saved network'); }
      for (let i = 0; i < 20 && parse.wifi(t) === 'connecting'; i++) { await k('wait 1000'); t = await k('wifi status'); }
      const st = parse.wifi(t);
      await k('open home');
      check(st === 'ready', `still "${st}" after 20 s (${t.trim()})`);
      check(/url http:\/\/\d+\.\d+\.\d+\.\d+\//.test(t), `no page address: ${t.trim()}`);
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

/* ---- the radar ---- */
const d2 = (a, x, y) => (a.x - x) ** 2 + (a.y - y) ** 2;

async function radar(k) { return parse.radar(await k('radar')); }

/** The scope, with nothing open over it; a Skip if it never got past loading. */
async function scope(k) {
  let r = await radar(k);
  check(r, 'the radar command answers nothing like a radar');
  if (!r.scope) throw new Skip(`the radar is still loading (Wi-Fi ${r.rows.wifi?.state} "${r.rows.wifi?.text}", traffic ${r.rows.traffic?.state} "${r.rows.traffic?.text}")`);
  for (let i = 0; i < 3 && r.open !== '-'; i++) {           // a card or the menu left open
    if (['menu', 'layers', 'position', 'settings'].includes(r.open)) await k('tap 180 180');   // a ring: its middle
    else if (r.open === 'details') await k('tap 180 30');
    else await k(`tap ${(await emptySpot(k)).join(' ')}`);
    r = await radar(k);
  }
  check(r.open === '-', `could not close what is open over the scope (${r.open})`);
  return r;
}

/** A point on the scope with no aircraft or airport name near it (a tap there selects nothing). */
async function emptySpot(k) {
  const ac = parse.aircraft(await k('radar ac')), apt = parse.airports(await k('radar apt'));
  for (let r = 40; r <= 130; r += 15)
    for (let a = 0; a < 360; a += 20) {
      const x = Math.round(180 + r * Math.sin(a * Math.PI / 180)), y = Math.round(180 - r * Math.cos(a * Math.PI / 180));
      if (ac.every((p) => d2(p, x, y) > 40 * 40) && apt.every((p) => d2(p, x, y) > 40 * 40 && d2(p, x - 23, y - 10) > 40 * 40)) return [x, y];
    }
  throw new Skip('the scope is too busy to find an empty spot');
}

/** Segment k of n of a radar ring (0 at the bottom, clockwise), as radar_ui.c lays them out. */
function seg(k, n) {
  const a = (90 + 360 * k / n) * Math.PI / 180;
  return [Math.round(180 + 133 * Math.cos(a)), Math.round(180 + 133 * Math.sin(a))];
}
const RING = { exit: 0, layers: 1, position: 2, settings: 3, n: 4 };

/** A long press on a segment of the radar's ring: the finger lifts there, which picks it. */
async function ring(k, item) {
  await k(`press ${seg(RING[item], RING.n).join(' ')} 900`);
  await k('wait 300');
  return radar(k);
}

async function centreHome(k) {
  check((await ring(k, 'position')).open === 'position', 'Position in the ring did not open its ring');
  await k(`tap ${seg(0, 2).join(' ')}`);                     // Home: segment 0, at the bottom whatever n is
  await k('wait 300');
  return radar(k);
}

export const RADAR_ENTER = {
  name: 'radar: the menu item restarts the knob into the radar; its map loads',
  run: async (k) => {
    await k('wake');
    await k.restart('open radar', 'radar');
    let r = null;
    for (let i = 0; i < 45; i++) {                            // Wi-Fi, then the first poll: the scope
      r = await radar(k);
      if (r?.scope || r?.rows.wifi?.state === 'failed') break;
      await k('wait 1000');
    }
    check(r, 'no radar state');
    check(r.rows.map?.state === 'ok' && /\d+ airports/.test(r.rows.map.text), `the map did not load: ${r.rows.map?.text}`);
    const m = parse.mem(await k('mem'));
    check(m.internal > 30000, `internal RAM free ${m.internal} B in the radar, want > 30000`);
    check(m.stack > 1024, `LVGL stack left ${m.stack} B, want > 1024`);
    const ps = parse.psram(await k('mem'));
    check(ps > 1 << 20, `PSRAM free ${ps} B in the radar, want > 1 MB`);
  },
};

export const RADAR_TESTS = [
  {
    name: 'radar: Wi-Fi joins and traffic comes in',
    run: async (k) => {
      const r = await radar(k);
      if (!r.scope) throw new Skip(`no traffic: Wi-Fi ${r.rows.wifi.state} "${r.rows.wifi.text}", traffic ${r.rows.traffic.state} "${r.rows.traffic.text}"`);
      check(r.rows.wifi.state === 'ok', `Wi-Fi row ${r.rows.wifi.state} "${r.rows.wifi.text}"`);
      check(r.poll >= 0 && r.poll < 30, `the last poll was ${r.poll} s ago`);
      await k('wait 12000');                                  // polls go on
      const r2 = await radar(k);
      check(r2.poll >= 0 && r2.poll < 30, `no poll since: the last one ${r2.poll} s ago`);
    },
  },
  {
    name: 'radar: the knob zooms in and out and stops at the ends',
    run: async (k) => {
      const r0 = await scope(k);
      await k('knob 2');
      const r1 = await radar(k);
      check(r1.zoom === r0.zoom - 2 && r1.range < r0.range, `clockwise: zoom ${r0.zoom} -> ${r1.zoom}, want ${r0.zoom - 2}`);
      await k('knob 40 40');
      check((await radar(k)).zoom === 0, 'turning on clockwise did not stop at the closest zoom');
      await k('knob -60 40');
      const far = (await radar(k)).zoom;
      check(far > r0.zoom, `turning on anticlockwise ended at zoom ${far}`);
      await k('knob -3 40');
      check((await radar(k)).zoom === far, 'turning past the farthest zoom changed it');
      await k(`knob ${far - r0.zoom} 40`);
      check((await radar(k)).zoom === r0.zoom, 'did not come back to the zoom it had');
    },
  },
  {
    name: 'radar: tap an aircraft for its card, the card for its details',
    run: async (k) => {
      await scope(k);
      const ac = parse.aircraft(await k('radar ac'));
      const a = ac.find((p) => d2(p, 180, 180) < 130 * 130 && ac.every((q) => q === p || d2(q, p.x, p.y) > 20 * 20));
      if (!a) throw new Skip(`no aircraft to tap on its own (${ac.length} on the scope)`);
      await k(`tap ${a.x} ${a.y}`);
      let r = await radar(k);
      check(r.sel === a.hex && r.open === 'card', `tapped ${a.cs} (${a.hex}) at ${a.x},${a.y}: selected ${r.sel}, open ${r.open}`);
      await k(`tap 180 ${a.y > 180 ? 100 : 280}`);             // the card, on the half the aircraft isn't
      check((await radar(k)).open === 'details', 'a tap on the card did not open the details');
      await k('tap 180 180');
      r = await radar(k);
      check(r.open === 'card', `a tap on the details did not go back to the card (${r.open})`);
      await k(`tap ${(await emptySpot(k)).join(' ')}`);
      r = await radar(k);
      check(r.open === '-' && r.sel === '000000', `a tap on nothing kept ${r.open} (${r.sel})`);
    },
  },
  {
    name: 'radar: tap an airport for its card; Centre here moves the scope there and back',
    run: async (k) => {
      const r0 = await scope(k);
      const ac = parse.aircraft(await k('radar ac'));
      const clear = (x, y) => ac.every((p) => d2(p, x, y) >= 26 * 26);
      let target = null;
      for (const a of parse.airports(await k('radar apt')).sort((p, q) => q.centre - p.centre)) {
        const spot = [[a.x, a.y], [a.x + 23, a.y + 10]].find(([x, y]) => clear(x, y));
        if (spot && a.ident !== r0.centre) { target = { ...a, spot }; break; }
      }
      if (!target) throw new Skip('no airport name on the scope clear of aircraft');
      await k(`tap ${target.spot.join(' ')}`);
      let r = await radar(k);
      check(r.open === 'airport' && r.airport === target.ident, `tapped ${target.ident}: open ${r.open}, airport ${r.airport}`);
      if (!target.centre) {
        check(!r.centreHere, `${target.ident} is no centre of the map, but the card offers Centre here`);
        await k(`tap 180 ${target.y > 180 ? 60 : 300}`);       // the card: closes it
        check((await radar(k)).open === '-', 'a tap on the airport card did not close it');
        return;
      }
      check(r.centreHere, `${target.ident} is a centre, but its card has no Centre here`);
      await k(`tap ${r.centreHere.join(' ')}`);
      await k('wait 300');
      r = await radar(k);
      check(r.centre === target.ident && r.open === '-', `Centre here: centre ${r.centre}, open ${r.open}`);
      check(parse.radarCentre(await k('settings')) === target.ident, 'the new centre was not saved');
      const apt = parse.airports(await k('radar apt')).find((a) => a.ident === target.ident);
      check(!apt || d2(apt, 180, 180) < 12 * 12, `${target.ident} is drawn at ${apt?.x},${apt?.y}, not in the middle`);
      r = await centreHome(k);                                  // the Position ring: Home
      check(r.centre === 'HOME' && r.open === '-', `Position > Home: centre ${r.centre}, open ${r.open}`);
      check(parse.radarCentre(await k('settings')) === '', 'home was not saved as the centre');
    },
  },
  {
    name: 'radar: the ring menu: Layers turns a layer on and off, it is kept',
    run: async (k) => {
      const r0 = await scope(k);
      check((await ring(k, 'layers')).open === 'layers', 'a long press on Layers did not open the Layers ring');
      const paths = seg(2, 6).join(' ');
      await k(`tap ${paths}`);
      const r1 = await radar(k);
      check(r1.layers[2] !== r0.layers[2] && r1.open === 'layers', `Paths: layers ${r0.layers} -> ${r1.layers}`);
      await k(`tap ${paths}`);
      check((await radar(k)).layers === r0.layers, 'Paths again did not put it back');
      await k('tap 180 180');
      check((await radar(k)).open === '-', 'a tap in the middle did not close the ring');
      await k('press 180 180 900');                            // a long press lifted in the middle: nothing
      check((await radar(k)).open === '-', 'a long press lifted in the middle left a ring open');
    },
  },
  {
    name: 'radar: the Weather layer brings RainViewer\'s rain radar, and goes off again',
    run: async (k) => {
      const r0 = await scope(k);
      if (!r0.rows.wifi || r0.rows.wifi.state !== 'ok') throw new Skip('no Wi-Fi');
      const weather = seg(5, 6).join(' ');
      const toggle = async () => {
        check((await ring(k, 'layers')).open === 'layers', 'a long press on Layers did not open the Layers ring');
        await k(`tap ${weather}`);
        await k('tap 180 180');
      };
      const wasOn = r0.layers[5] === '1';
      if (!wasOn) await toggle();
      check((await radar(k)).layers[5] === '1', 'Weather did not go on');
      let t = '';
      for (let i = 0; i < 30 && !/^wx \d+/m.test(t); i++) { await k('wait 1000'); t = await k('radar'); }
      const wx = /^wx (\d+) z(\d) (\d)x(\d)/m.exec(t);
      check(wx, `no rain radar picture in 30 s: ${/^wx .*$/m.exec(t)?.[0] ?? 'nothing'}`);
      check(/^line RainViewer/m.test(t), `no RainViewer credit on the scope: ${/^line .*$/m.exec(t)?.[0]}`);
      check(Math.abs(Date.now() / 1000 - +wx[1]) < 3 * 3600, `the picture is from ${new Date(+wx[1] * 1000).toISOString()}`);
      if (!wasOn) {
        await toggle();
        const r = await radar(k);
        check(r.layers[5] === '0' && !/^line RainViewer/m.test(await k('radar')), 'Weather did not go off, or its credit stayed');
      }
    },
  },
  {
    name: 'radar: drawing cost (full redraw, moving traffic)',
    run: async (k) => {
      const r0 = await scope(k);
      const f = parse.refr(await k('refr full 5'));
      check(f.avg < 60, `a full redraw of the scope takes ${f.avg} ms on average, want < 60`);
      await k('knob 6 40');                                   // closer in: aircraft move more pixels a frame
      try {
        const p = parse.perf(await k('perf 4000'));
        check(p.lvgl < 60, `LVGL busy ${p.lvgl}% of a core with traffic moving, want < 60`);
        check(p.stack > 1024, `LVGL stack left ${p.stack} B`);
      } finally {
        const back = r0.zoom - (await radar(k)).zoom;
        if (back) await k(`knob -${back} 40`);
      }
    },
  },
  {
    name: 'radar: a zoom detent costs the same with the rain on (the task draws it after)',
    run: async (k) => {
      const r0 = await scope(k);
      const wasOn = r0.layers[5] === '1';
      try {
        await k('radar set weather off');
        const off = parse.zoom(await k('radar zoom 3 200'));
        check(off, 'radar zoom printed no averages');
        await k('radar set weather on');
        let t = '';
        for (let i = 0; i < 20 && !/^wx \d+/m.test(t); i++) { await k('wait 1000'); t = await k('radar'); }
        if (!/^wx \d+/m.test(t)) throw new Skip('no rain radar picture in 20 s');
        await k('wait 1500');                                  // its background drawn
        const on = parse.zoom(await k('radar zoom 3 200'));
        check(on, 'radar zoom printed no averages');
        check(!on.rows.rain || on.rows['bg task']?.runs >= 1, 'the rain was drawn, but not by the task');
        check(on.detent < off.detent * 1.5 + 5,
          `a detent takes ${on.detent} ms with the rain, ${off.detent} ms without: the rain is drawn at once again`);
        check(on.total < 120, `a detent and its frame take ${on.total} ms with the rain, want < 120`);
      } finally {
        await k(`radar set weather ${wasOn ? 'on' : 'off'}`, { allowFail: true });
      }
    },
  },
  {
    name: 'radar: sleep and wake keep the scope, and polls start again',
    run: async (k) => {
      const r0 = await scope(k);
      await k('sleep');
      check(parse.asleep(await k('view')), 'sleep did not turn the screen off');
      await k('wait 3000');
      await k('wake');
      let r = await radar(k);
      check(r.scope && r.zoom === r0.zoom && r.centre === r0.centre, `after waking: ${JSON.stringify(r)}`);
      for (let i = 0; i < 30 && !(r.poll >= 0 && r.poll < 5); i++) { await k('wait 1000'); r = await radar(k); }
      check(r.poll >= 0 && r.poll < 5, `no poll in 30 s after waking (Wi-Fi joins again; last ${r.poll} s ago)`);
    },
  },
];

export const RADAR_EXIT = {
  name: 'radar: Exit in the ring menu restarts the knob into its own screens',
  run: async (k) => {
    const r = await radar(k);
    if (r?.scope) {
      await scope(k);                                         // nothing over the middle of the scope
      const t = await k.restart(`press ${seg(RING.exit, RING.n).join(' ')} 900`);   // held on Exit, lifted
      check(parse.screen(t) !== 'radar', 'Exit came back to the radar');
    } else {
      await k.restart('reboot');                              // still loading: no menu to exit from
    }
    check((await k('radar', { allowFail: true })) === null, 'the radar command still answers after Exit');
  },
};

/**
 * Run the suite on the knob at `port`. Returns { passed, failed, skipped, results }.
 * `only`: a substring of test names to run.
 */
export async function runSuite(port, { out = process.stdout, only = null, verbose = false, open, restartMs = 45000, answerMs = 5000 } = {}) {
  let c = await openConsole(port, { open });
  const results = [];
  let baseUp = parse.uptime((await c.run('info')).lines.join('\n'));
  const pick = (list) => list.filter((x) => !only || x.name.toLowerCase().includes(only.toLowerCase()));
  const radarTests = pick(RADAR_TESTS);
  const wantRadar = radarTests.length > 0 || pick([RADAR_ENTER, RADAR_EXIT]).length > 0;
  const plan = [...pick(TESTS), ...(wantRadar ? [RADAR_ENTER, ...radarTests, RADAR_EXIT] : [])];

  /* A restart asked for: run cmd, wait for the knob to come back (the port may go and return),
   * and count the uptime from there. want: the screen it must show then. Returns its info. */
  const restart = async (cmd, want = null) => {
    const upBefore = parse.uptime((await c.run('info')).lines.join('\n'));
    c.expectRestart = true;
    await c.run(cmd, { timeoutMs: answerMs });           // it may restart before it answers
    const t0 = Date.now();
    while (Date.now() - t0 < restartMs) {
      await new Promise((r) => setTimeout(r, 1000));
      if (c.gone) {
        c.close();
        try { c = await openConsole(port, { open }); } catch { continue; }
        c.expectRestart = true;
      }
      const r = await c.run('info', { timeoutMs: 3000 });
      if (!r.ok) continue;
      const t = r.lines.join('\n'), up = parse.uptime(t);
      if (!(up < upBefore)) continue;                    // not restarted yet
      c.expectRestart = false;
      baseUp = up;
      if (want && parse.screen(t) !== want) throw new Fail(`after "${cmd}" the knob shows ${parse.screen(t)}, want ${want}`);
      return t;
    }
    c.expectRestart = false;
    throw new Fail(`the knob did not come back in ${restartMs / 1000} s after "${cmd}"`);
  };

  try {
    let skipRest = null;
    for (const t of plan) {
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
      k.restart = async (cmd, want) => {
        transcript.push(`> ${cmd}  (restarts the knob)`);
        const info = await restart(cmd, want);
        transcript.push(...info.split('\n').map((l) => `  ${l}`));
        return info;
      };
      let status = 'pass', why = '';
      try {
        if (skipRest && t !== RADAR_EXIT) throw new Skip(skipRest);
        await t.run(k);
      } catch (e) {
        status = e instanceof Skip ? 'skip' : 'fail';
        why = e.message;
        if (!(e instanceof Skip) && !(e instanceof Fail)) why = `${e.stack ?? e}`;
        if (t === RADAR_ENTER) skipRest = 'the radar did not open';
      }
      const ms = Date.now() - t0;
      results.push({ name: t.name, status, why, ms, transcript });
      const mark = status === 'pass' ? '✓' : status === 'skip' ? '-' : '✗';
      out.write(`${mark} ${t.name} (${(ms / 1000).toFixed(1)} s)${why ? `\n    ${why.replace(/\n/g, '\n    ')}` : ''}\n`);
      if (status === 'fail' && verbose) out.write(transcript.map((l) => `      ${l}`).join('\n') + '\n');
      if (c.gone) break;
    }
    // Left in the radar (a test failed before its Exit): back to the knob's screens.
    if (parse.screen((await c.run('view')).lines.join('\n')) === 'radar') {
      try { await restart('reboot'); } catch (e) { results.push({ name: 'back out of the radar', status: 'fail', why: e.message, ms: 0, transcript: [] }); }
    }
    // A reboot nobody asked for shows as the uptime going backwards.
    const endUp = parse.uptime((await c.run('info')).lines.join('\n'));
    if (baseUp > 0 && !(endUp > baseUp)) results.push({ name: 'no reboot during the suite', status: 'fail', why: `uptime ${baseUp} s -> ${endUp} s`, ms: 0, transcript: [] });
    await c.run('open home');
  } finally {
    c.close();
  }
  const count = (s) => results.filter((r) => r.status === s).length;
  return { passed: count('pass'), failed: count('fail'), skipped: count('skip'), results, crashed: c.crashed };
}
