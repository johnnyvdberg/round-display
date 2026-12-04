// Ink + @inkjs/ui front-end. Written without JSX so it runs with plain `node` (no build step).
// The engine drives it through the same `ui` interface as the plain front-end; this file only
// turns those calls into React state.

export async function createInkUi() {
  const React = (await import('react')).default;
  const { render, Box, Text, Static } = await import('ink');
  const { Spinner, ProgressBar, Select, ConfirmInput, StatusMessage } = await import('@inkjs/ui');
  const h = React.createElement;

  // ---- tiny external store --------------------------------------------------
  let state = { log: [], steps: [], waiting: null, progress: null, prompt: null, final: null };
  const subs = new Set();
  const set = (patch) => { state = { ...state, ...patch }; subs.forEach((f) => f()); };
  let seq = 0;
  const push = (kind, text) => set({ log: [...state.log, { id: ++seq, kind, text: String(text) }], waiting: null });

  const VARIANT = { info: 'info', warn: 'warning', error: 'error', success: 'success' };

  function LogLine({ item }) {
    if (item.kind === 'step') return h(Box, { marginTop: 1 }, h(Text, { bold: true, color: 'cyan' }, `▶ ${item.text}`));
    if (item.kind === 'info') return h(Box, { paddingLeft: 2 }, h(Text, { dimColor: true }, item.text));
    return h(Box, { paddingLeft: 2 }, h(StatusMessage, { variant: VARIANT[item.kind] }, item.text));
  }

  function Prompt({ prompt }) {
    if (prompt.type === 'confirm') {
      return h(Box, { flexDirection: 'column', marginTop: 1, borderStyle: 'round', borderColor: 'yellow', paddingX: 1 },
        h(Text, { color: 'yellow' }, prompt.question),
        h(Box, { marginTop: 1 },
          h(Text, null, 'Proceed? '),
          h(ConfirmInput, {
            defaultChoice: 'cancel',                // Enter alone = No
            onConfirm: () => { set({ prompt: null }); push('info', `${prompt.question.split('\n')[0]} → yes`); prompt.resolve(true); },
            onCancel: () => { set({ prompt: null }); push('info', `${prompt.question.split('\n')[0]} → no`); prompt.resolve(false); },
          })));
    }
    return h(Box, { flexDirection: 'column', marginTop: 1 },
      h(Text, { bold: true }, prompt.question),
      h(Select, {
        visibleOptionCount: 8,
        options: prompt.options.map((o) => ({ label: o.hint ? `${o.label}  · ${o.hint}` : o.label, value: String(prompt.options.indexOf(o)) })),
        onChange: (v) => {
          const o = prompt.options[+v];
          set({ prompt: null });
          push('info', `${prompt.question} → ${o.label}`);
          prompt.resolve(o.value);
        },
      }));
  }

  function App() {
    const [, force] = React.useReducer((x) => x + 1, 0);
    React.useEffect(() => { subs.add(force); return () => subs.delete(force); }, []);
    const s = state;
    return h(Box, { flexDirection: 'column' },
      h(Static, { items: [{ id: 0, header: true }, ...s.log] }, (item) => item.header
        ? h(Box, { key: 'hdr', borderStyle: 'double', borderColor: 'cyan', paddingX: 1 },
            h(Text, { bold: true }, 'Knob flasher · Waveshare ESP32-S3-Knob-Touch-LCD-1.8'))
        : h(LogLine, { key: item.id, item })),
      s.progress && !s.prompt
        ? h(Box, { paddingLeft: 2, marginTop: 1 },
            h(Box, { width: 18 }, h(Text, null, s.progress.label)),
            h(Box, { width: 40 }, h(ProgressBar, { value: s.progress.pct })),
            h(Text, null, ` ${Math.round(s.progress.pct)}%`))
        : null,
      s.waiting && !s.prompt && !s.progress ? h(Box, { paddingLeft: 2, marginTop: 1 }, h(Spinner, { label: s.waiting })) : null,
      s.prompt ? h(Prompt, { prompt: s.prompt }) : null,
    );
  }

  const inst = render(h(App));

  const ui = {
    step: (l) => { set({ progress: null }); push('step', l); },
    info: (m) => push('info', m),
    warn: (m) => push('warn', m),
    error: (m) => { set({ progress: null }); push('error', m); },
    success: (m) => { push('success', m); },
    waiting: (m) => set({ waiting: m, progress: null }),
    progress: (pct, label) => set({ progress: pct >= 100 ? null : { pct, label }, waiting: null }),
    confirm: (question) => new Promise((resolve) => set({ prompt: { type: 'confirm', question, resolve }, waiting: null })),
    choose: (question, options) => new Promise((resolve) => set({ prompt: { type: 'choose', question, options, resolve }, waiting: null })),
    close: async () => { set({ waiting: null, progress: null }); await new Promise((r) => setTimeout(r, 50)); inst.unmount(); },
  };
  return ui;
}
