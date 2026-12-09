#!/usr/bin/env node
// Entry point. Uses the Ink UI when available and interactive, otherwise plain text.
import { parseArgs, runCommand, USAGE } from '../lib/menu.mjs';
import { FlashError } from '../lib/engine.mjs';
import { createPlainUi } from '../ui/plain.mjs';
import { monitor } from '../lib/monitor.mjs';
import { IS_COMPILED } from '../lib/paths.mjs';

const major = +process.versions.node.split('.')[0];
if (major < 18) {
  console.error(`Node.js ${process.versions.node} is too old; install Node 18 or newer.`);
  process.exit(1);
}

let opts;
try { opts = parseArgs(process.argv.slice(2)); } catch (e) { console.error(e.message); process.exit(2); }
if (opts.help) { console.log(USAGE); process.exit(0); }

let ui = null;
if (!opts.plain && process.stdout.isTTY && process.stdin.isTTY) {
  try {
    const { createInkUi } = await import('../ui/ink.mjs');
    ui = await createInkUi();
  } catch (e) {
    console.error(`(Ink UI unavailable: ${e.code === 'ERR_MODULE_NOT_FOUND' ? 'run "npm install" in flasher/' : e.message}. Using plain text.)`);
  }
}
ui ??= createPlainUi();

let code = 0;
let result = null;
try {
  result = await runCommand(opts, ui);
} catch (e) {
  code = 1;
  if (e instanceof FlashError) ui.error(e.message);
  else ui.error(`Unexpected error: ${e.stack ?? e}`);
} finally {
  await ui.close?.();
}
// The serial monitor runs after the UI is gone: it streams raw device output to the terminal.
if (!code && result?.monitor && result.port && !opts.dryRun) {
  await monitor(result.port, {
    stopWhen: result.stopWhen,
    input: result.input === 'line' ? 'line' : !!result.input,
    logFile: result.log,
    untilMs: process.env.KNOB_MONITOR_MS ? +process.env.KNOB_MONITOR_MS : 0,
  });
}
// Double-clicked on Windows: keep the console window open so the result can be read.
if (IS_COMPILED && process.platform === 'win32' && process.argv.length <= 2 && process.stdin.isTTY) {
  process.stdout.write('\nPress Enter to close this window.');
  await new Promise((r) => { process.stdin.resume(); process.stdin.once('data', r); });
}
process.exit(code);
