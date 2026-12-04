#!/usr/bin/env node
// Read the knob's battery logs from its SD card (or a copy of the folder) and summarise them.
// The knob does the learning itself; this is only for looking at what it collected.
//
//   node tools/batt-sd.mjs /path/to/sdcard/battlog
//
// Files (written by knob_starter/main/batlearn.c):
//   sessions.csv  id,full_start,end(u/e),t_on_s,t_off_s,first_mv,last_rest_mv
//   sNNNN.csv     per minute: t_s,mv,mv_rest,screen(o/f),rest(0/1)
//   model.txt     the model the knob currently uses

import { readFileSync, existsSync, readdirSync } from 'node:fs';
import { join } from 'node:path';

const dir = process.argv[2];
if (!dir || !existsSync(dir)) { console.error('usage: batt-sd.mjs <battlog folder>'); process.exit(2); }

const h = (s) => (s / 3600).toFixed(1).padStart(5);
const sessions = existsSync(join(dir, 'sessions.csv'))
  ? readFileSync(join(dir, 'sessions.csv'), 'utf8').trim().split(/\r?\n/).filter(Boolean).map((l) => {
      const [id, full, end, ton, toff, fm, lr] = l.split(',');
      return { id: +id, full: full === '1', end, ton: +ton, toff: +toff, fm: +fm, lr: +lr };
    })
  : [];

console.log(`${sessions.length} finished sessions in ${dir}\n`);
console.log('  id  start   end     screen-on  screen-off  total   first mV  last rest mV  used for learning');
for (const s of sessions) {
  const learn = s.full && s.end === 'e';
  console.log(`${String(s.id).padStart(4)}  ${s.full ? 'full   ' : 'partial'} ${s.end === 'e' ? 'empty ' : 'USB   '} ` +
    `${h(s.ton)} h    ${h(s.toff)} h   ${h(s.ton + s.toff)} h  ${String(s.fm).padStart(7)}   ${String(s.lr || '-').padStart(10)}    ${learn ? 'yes' : ''}`);
}
const open = readdirSync(dir).filter((f) => /^s\d{4}\.csv$/.test(f))
  .filter((f) => !sessions.some((s) => `s${String(s.id % 10000).padStart(4, '0')}.csv` === f));
if (open.length) console.log(`\nunfinished / in-progress session files: ${open.join(', ')}`);

if (existsSync(join(dir, 'model.txt'))) {
  console.log('\nmodel the knob is using now:\n' + readFileSync(join(dir, 'model.txt'), 'utf8'));
} else {
  console.log('\nno model.txt yet: the knob learns after its first full -> empty discharge.');
}
