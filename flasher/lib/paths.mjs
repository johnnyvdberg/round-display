// Where things live, both when run from the repo (`node bin/knob-flash.mjs`) and as a compiled
// single-file binary (`knob-flash` / `knob-flash.exe` unzipped from a release).
//
//   repo layout                         release zip layout
//   <repo>/flasher/bin/knob-flash.mjs   <dir>/knob-flash(.exe)
//   <repo>/firmware/*.bin               <dir>/firmware/*.bin
//   <repo>/backups/                     <dir>/backups/
//   (esptool from PATH / pip)           <dir>/esptool/esptool(.exe)   (bundled, preferred)

import { basename, dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

export const IS_COMPILED = !/^(node|bun|nodejs)(\.exe)?$/i.test(basename(process.execPath));

export const APP_DIR = IS_COMPILED
  ? dirname(process.execPath)
  : resolve(dirname(fileURLToPath(import.meta.url)), '..', '..');

export const REPO_DIR = APP_DIR;
export const FIRMWARE_DIR = process.env.KNOB_FIRMWARE_DIR ?? join(APP_DIR, 'firmware');
export const BACKUP_DIR = process.env.KNOB_BACKUP_DIR ?? join(APP_DIR, 'backups');
export const STATE_FILE = process.env.KNOB_STATE_FILE ??
  (IS_COMPILED ? join(APP_DIR, '.knob-state.json') : join(APP_DIR, 'flasher', '.knob-state.json'));
export const BUNDLED_ESPTOOL_DIR = join(APP_DIR, 'esptool');
