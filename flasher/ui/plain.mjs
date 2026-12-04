// Plain-text front-end. Works everywhere (no dependencies), also used when stdout is not a TTY.

import readline from 'node:readline';

export function createPlainUi({ input = process.stdin, output = process.stdout } = {}) {
  const tty = !!output.isTTY;
  let lastWait = '';
  let progressOpen = false;
  let lastQuarter = -1;
  let lastLabel = '';
  let lines = null;
  let pending = [];

  // Line reader that works for both a TTY and piped stdin (scripted answers in tests).
  const rl = readline.createInterface({ input, terminal: false });
  rl.on('line', (l) => { if (pending.length) pending.shift()(l.trim()); else (lines ??= []).push(l.trim()); });
  const ask = (q) => new Promise((res) => {
    endProgress();
    output.write(q);
    if (lines?.length) { const l = lines.shift(); output.write(l + '\n'); res(l); } else pending.push(res);
  });

  const endProgress = () => { if (progressOpen) { output.write('\n'); progressOpen = false; } };
  const say = (prefix, m) => { endProgress(); lastWait = ''; output.write(`${prefix} ${String(m).replace(/\n/g, '\n   ')}\n`); };

  return {
    step: (l) => say('\n==>', l),
    info: (m) => say('   ', m),
    warn: (m) => say(' ! ', m),
    error: (m) => say(' ✗ ', m),
    success: (m) => say(' ✓ ', m),
    waiting: (m) => { if (m !== lastWait) { endProgress(); lastWait = m; output.write(`   … ${m}\n`); } },
    progress: (pct, label) => {
      const p = Math.round(pct);
      if (tty) {
        const w = 30, f = Math.round((p / 100) * w);
        output.write(`\r   ${label.padEnd(16)} [${'#'.repeat(f)}${'.'.repeat(w - f)}] ${String(p).padStart(3)}%`);
        progressOpen = true;
      } else {
        const q = Math.floor(p / 25) * 25;           // log 0/25/50/75/100 once each
        if (q !== lastQuarter || label !== lastLabel) {
          lastQuarter = q; lastLabel = label;
          output.write(`   ${label} ${q}%\n`);
        }
      }
    },
    async confirm(q) {
      const a = (await ask(`\n ? ${q.replace(/\n/g, '\n   ')}\n   [y/N] `)).toLowerCase();
      return a === 'y' || a === 'yes';
    },
    async choose(q, options) {
      for (;;) {
        endProgress();
        output.write(`\n ? ${q}\n`);
        options.forEach((o, i) => output.write(`   ${i + 1}) ${o.label}${o.hint ? `  — ${o.hint}` : ''}\n`));
        const a = await ask('   number: ');
        const n = parseInt(a, 10);
        if (n >= 1 && n <= options.length) return options[n - 1].value;
        output.write('   Please type one of the numbers.\n');
      }
    },
    close: () => { endProgress(); rl.close(); },
  };
}
