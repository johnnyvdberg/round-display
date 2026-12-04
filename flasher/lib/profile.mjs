// Remembers which two chips (by MAC) belong to one physical knob, and where its backups are.
// Stored in <repo>/flasher/.knob-state.json (git-ignored), so it survives between runs.

import { readFileSync, writeFileSync, existsSync, mkdirSync, readdirSync, statSync } from 'node:fs';
import { join } from 'node:path';

export class Profile {
  constructor(stateFile, backupDir) {
    this.stateFile = stateFile;
    this.backupDir = backupDir;
    this.data = { boards: [] };
    if (existsSync(stateFile)) {
      try { this.data = JSON.parse(readFileSync(stateFile, 'utf8')); } catch { /* corrupt: start fresh */ }
    }
  }

  save() {
    writeFileSync(this.stateFile, JSON.stringify(this.data, null, 2));
  }

  /** Board record containing this MAC, if any. */
  boardOf(mac) {
    return this.data.boards.find((b) => b.s3 === mac || b.esp32 === mac) ?? null;
  }

  /**
   * Record a chip sighting. A new S3 or ESP32 MAC seen within 10 minutes of the other chip of an
   * incomplete board record is paired with it (same knob, cable just flipped).
   */
  remember(target, mac, chipName) {
    if (!mac) return null;
    let b = this.boardOf(mac);
    const now = Date.now();
    if (!b) {
      b = this.data.boards.find((x) => !x[target] && now - (x.lastSeen ?? 0) < 10 * 60 * 1000) ?? null;
      if (!b) { b = { name: `knob-${this.data.boards.length + 1}` }; this.data.boards.push(b); }
      b[target] = mac;
    }
    b[`${target}Chip`] = chipName;
    b.lastSeen = now;
    this.save();
    return b;
  }

  backupPath(target, mac) {
    mkdirSync(this.backupDir, { recursive: true });
    const stamp = new Date().toISOString().replace(/[:T]/g, '-').slice(0, 19);
    return join(this.backupDir, `${target}_${mac.replace(/:/g, '')}_${stamp}.bin`);
  }

  /** Most recent existing full backup for this chip, or null. */
  latestBackup(target, mac, minBytes) {
    if (!mac || !existsSync(this.backupDir)) return null;
    const prefix = `${target}_${mac.replace(/:/g, '')}_`;
    const hits = readdirSync(this.backupDir)
      .filter((f) => f.startsWith(prefix) && f.endsWith('.bin'))
      .map((f) => ({ file: join(this.backupDir, f), st: statSync(join(this.backupDir, f)) }))
      .filter((x) => !minBytes || x.st.size >= minBytes)
      .sort((a, b) => b.st.mtimeMs - a.st.mtimeMs);
    return hits[0] ? { file: hits[0].file, date: hits[0].st.mtime } : null;
  }
}
