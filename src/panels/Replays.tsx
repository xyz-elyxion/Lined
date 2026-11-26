import { useCallback, useEffect, useState } from 'react';
import type { Settings } from '../app-types';
import { DeckButton, ModalShell } from '../deck';
import { sfxProps } from '../deck-core';
import { mapById } from '../game/map';
import {
  MAX_SAVED_REPLAYS,
  deleteSavedReplay,
  listSavedReplays,
  type SavedReplayMeta,
  type SavedReplayMode,
} from '../game/replay-store';
import { PanelState, TableSkeleton } from './parts';
import { ReplayViewerOverlay } from './ReplayOverlay';
import { fmtChallengeTime } from './shared';

// The replay library: every finished match — solo vs bots, the weekly challenge,
// online FFA / TDM / Duel / Ranked — is recorded by the engine and
// saved in this browser, so any of them can be rewatched in the first-person
// viewer. Local by design: it works for guests and offline, and a replay is a
// cosmetic artifact (never a score).

const MODE_LABEL: Record<SavedReplayMode, string> = {
  ffa: 'FFA',
  duel: 'Duel',
  tdm: 'TDM',
  ranked: 'Ranked duel',
};

function whenLabel(ts: number): string {
  const d = new Date(ts);
  const now = new Date();
  const clock = d.toLocaleTimeString(undefined, { hour: '2-digit', minute: '2-digit' });
  const yesterday = new Date(now);
  yesterday.setDate(now.getDate() - 1);
  if (d.toDateString() === now.toDateString()) return `Today ${clock}`;
  if (d.toDateString() === yesterday.toDateString()) return `Yesterday ${clock}`;
  return `${d.toLocaleDateString(undefined, { month: 'short', day: 'numeric' })} · ${clock}`;
}

export function ReplaysModal({ settings, onClose }: { settings: Settings; onClose: () => void }) {
  const [items, setItems] = useState<SavedReplayMeta[] | null>(null);
  const [state, setState] = useState<'loading' | 'ready' | 'error'>('loading');
  const [nonce, setNonce] = useState(0);
  const [watch, setWatch] = useState<SavedReplayMeta | null>(null);
  const [confirmId, setConfirmId] = useState<string | null>(null);

  useEffect(() => {
    let live = true;
    setState('loading');
    listSavedReplays()
      .then((rows) => {
        if (!live) return;
        setItems(rows);
        setState('ready');
      })
      .catch(() => {
        if (live) setState('error');
      });
    return () => {
      live = false;
    };
  }, [nonce]);

  const remove = useCallback((id: string) => {
    setConfirmId(null);
    setItems((cur) => (cur ? cur.filter((r) => r.id !== id) : cur));
    void deleteSavedReplay(id);
  }, []);

  return (
    <>
      <ModalShell title='Replays' size='lg' onClose={onClose} bodyClassName='gap-3'>
        <p className='font-sans text-[12px] leading-relaxed text-white/60'>
          Every match you finish is kept in this browser — solo vs bots, the weekly challenge
          and online. The newest {MAX_SAVED_REPLAYS} are saved.
        </p>

        {state === 'loading' && <TableSkeleton rows={4} />}

        {state === 'error' && (
          <PanelState
            tone='error'
            title='Couldn’t open your replays'
            hint='This browser blocked local storage. Allow site data and try again.'
            action={{ label: 'Retry', onClick: () => setNonce((n) => n + 1) }}
          />
        )}

        {state === 'ready' && (!items || items.length === 0) && (
          <PanelState
            title='No replays yet'
            hint='Finish a match — any mode — and it lands here, ready to rewatch.'
          />
        )}

        {state === 'ready' && items && items.length > 0 && (
          <div className='deck-scroll max-h-[54vh] overflow-y-auto' role='list' aria-label='Saved replays'>
            {items.map((r) => {
              const mapName = mapById(r.mapId).name;
              const mode = MODE_LABEL[r.mode] ?? 'FFA';
              const deleting = confirmId === r.id;
              return (
                <div
                  key={r.id}
                  role='listitem'
                  className='deck-tr flex flex-wrap items-center gap-x-3 gap-y-2 px-1 py-2.5'
                >
                  <span
                    className={`deck-chip shrink-0 ${
                      r.won
                        ? 'border-emerald-400/40 bg-emerald-400/10 text-emerald-200'
                        : 'border-white/15 text-white/50'
                    }`}
                  >
                    {r.won ? 'Win' : 'Loss'}
                  </span>
                  <span className='flex min-w-0 flex-1 flex-col'>
                    <span className='flex min-w-0 items-center gap-2'>
                      <span className='truncate font-display text-[14px] font-semibold text-white/90'>
                        {mapName}
                      </span>
                      {r.challenge && (
                        <span className='deck-chip shrink-0 border-amber-300/40 text-amber-200'>Weekly</span>
                      )}
                    </span>
                    <span className='font-sans truncate text-[11px] text-white/55'>
                      {mode} · {r.kills} K · {r.deaths} D · {fmtChallengeTime(r.durationMs)} ·{' '}
                      {r.actors} {r.actors === 1 ? 'player' : 'players'}
                    </span>
                  </span>
                  <span className='font-sans hidden shrink-0 text-[11px] text-white/40 sm:inline'>
                    {whenLabel(r.createdAt)}
                  </span>
                  {deleting ? (
                    <span className='flex shrink-0 items-center gap-1.5'>
                      <DeckButton
                        onClick={() => remove(r.id)}
                        accent='rose'
                        size='sm'
                        center
                        sound='uiError'
                        aria-label={`Confirm delete ${mapName} replay`}
                      >
                        Delete
                      </DeckButton>
                      <button
                        type='button'
                        onClick={() => setConfirmId(null)}
                        {...sfxProps('uiBack')}
                        className='clip-deck-sm border border-white/15 px-2 py-1 font-mono text-[10px] uppercase tracking-[0.14em] text-white/60 transition hover:border-white/35 hover:text-white/85'
                      >
                        Cancel
                      </button>
                    </span>
                  ) : (
                    <span className='flex shrink-0 items-center gap-1.5'>
                      <button
                        type='button'
                        onClick={() => setWatch(r)}
                        {...sfxProps('uiConfirm')}
                        aria-label={`Watch ${mapName} replay`}
                        className='clip-deck-sm border border-cyan-400/35 px-2.5 py-1 font-mono text-[10px] uppercase tracking-[0.14em] text-cyan-200 transition hover:border-cyan-300/70 hover:bg-cyan-400/15 hover:text-cyan-50'
                      >
                        ▶ Watch
                      </button>
                      <button
                        type='button'
                        onClick={() => setConfirmId(r.id)}
                        {...sfxProps('uiClick')}
                        aria-label={`Delete ${mapName} replay`}
                        title='Delete replay'
                        className='clip-deck-sm border border-white/10 px-2 py-1 font-mono text-[10px] text-white/40 transition hover:border-rose-400/50 hover:text-rose-300'
                      >
                        ✕
                      </button>
                    </span>
                  )}
                </div>
              );
            })}
          </div>
        )}
      </ModalShell>

      {watch && (
        <ReplayViewerOverlay
          key={watch.id} // fresh canvas per replay (the viewer force-loses its context on dispose)
          source={{ kind: 'local', replayId: watch.id }}
          title={`${mapById(watch.mapId).name} · ${MODE_LABEL[watch.mode] ?? 'FFA'}`}
          settings={settings}
          onClose={() => setWatch(null)}
        />
      )}
    </>
  );
}
