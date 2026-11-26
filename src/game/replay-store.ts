// ── Local replay library ─────────────────────────────────────────────────────
//
// Every finished match is already recorded by MatchRecorder (it powers Play of
// the Match), so the replay for a whole game is free to keep. This module saves
// those recordings in IndexedDB — one metadata row + one blob per match — and
// hands them back to the Replays panel for playback.
//
// It is deliberately local (no server round-trip): it works for guests and for
// offline vs-bots matches, and a replay is a cosmetic artifact, never a score.
// Only the newest MAX_SAVED_REPLAYS are kept (each is well under a megabyte).
// If IndexedDB is unavailable (private mode, blocked storage) the library falls
// back to an in-memory set so replays still work for the rest of the session.

import type { GameMode } from './constants';

export type SavedReplayMode = GameMode | 'ranked';

export type SavedReplayMeta = {
  id: string;
  createdAt: number;
  mapId: string;
  mode: SavedReplayMode;
  won: boolean;
  kills: number;
  deaths: number;
  durationMs: number;
  actors: number; // how many players/bots the recording contains
  bytes: number; // encoded blob size
  name: string; // the POV player's name at the time
  challenge: boolean; // a weekly-challenge run
};

export type NewReplayMeta = Omit<SavedReplayMeta, 'id' | 'createdAt' | 'bytes'>;

export const MAX_SAVED_REPLAYS = 40;

const DB_NAME = 'instagib-replays';
const DB_VERSION = 1;
const META_STORE = 'meta';
const DATA_STORE = 'data';

// In-memory fallback (also the store used when IndexedDB can't open).
const memoryMeta = new Map<string, SavedReplayMeta>();
const memoryData = new Map<string, Uint8Array>();

let dbPromise: Promise<IDBDatabase | null> | null = null;

function openDb(): Promise<IDBDatabase | null> {
  if (dbPromise) return dbPromise;
  dbPromise = new Promise((resolve) => {
    if (typeof indexedDB === 'undefined') {
      resolve(null);
      return;
    }
    let req: IDBOpenDBRequest;
    try {
      req = indexedDB.open(DB_NAME, DB_VERSION);
    } catch {
      resolve(null);
      return;
    }
    req.onupgradeneeded = () => {
      const db = req.result;
      if (!db.objectStoreNames.contains(META_STORE)) {
        db.createObjectStore(META_STORE, { keyPath: 'id' }).createIndex('createdAt', 'createdAt');
      }
      if (!db.objectStoreNames.contains(DATA_STORE)) {
        db.createObjectStore(DATA_STORE);
      }
    };
    req.onsuccess = () => {
      const db = req.result;
      // Another tab upgrading the schema: drop our handle so the next call reopens.
      db.onversionchange = () => {
        db.close();
        dbPromise = null;
      };
      resolve(db);
    };
    req.onerror = () => resolve(null);
    req.onblocked = () => resolve(null);
  });
  return dbPromise;
}

function requestResult<T>(req: IDBRequest<T>): Promise<T> {
  return new Promise((resolve, reject) => {
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error ?? new Error('replay: request failed'));
  });
}

function transactionDone(tx: IDBTransaction): Promise<void> {
  return new Promise((resolve, reject) => {
    tx.oncomplete = () => resolve();
    tx.onerror = () => reject(tx.error ?? new Error('replay: transaction failed'));
    tx.onabort = () => reject(tx.error ?? new Error('replay: transaction aborted'));
  });
}

function newId(): string {
  try {
    if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
      return crypto.randomUUID();
    }
  } catch {
    /* fall through to the timestamp id */
  }
  return `${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 10)}`;
}

function byNewest(a: SavedReplayMeta, b: SavedReplayMeta): number {
  return b.createdAt - a.createdAt;
}

async function writeRecord(db: IDBDatabase, meta: SavedReplayMeta, data: Uint8Array): Promise<void> {
  const tx = db.transaction([META_STORE, DATA_STORE], 'readwrite');
  tx.objectStore(META_STORE).put(meta);
  tx.objectStore(DATA_STORE).put(data.slice().buffer, meta.id);
  await transactionDone(tx);
}

// Drop the oldest rows until at most `keep` remain (both stores).
async function pruneDb(db: IDBDatabase, keep: number): Promise<void> {
  const tx = db.transaction([META_STORE, DATA_STORE], 'readwrite');
  const metaStore = tx.objectStore(META_STORE);
  const dataStore = tx.objectStore(DATA_STORE);
  const all = (await requestResult(metaStore.getAll() as IDBRequest<SavedReplayMeta[]>)).sort(
    (a, b) => a.createdAt - b.createdAt,
  );
  const excess = all.length - Math.max(0, keep);
  for (let i = 0; i < excess; i++) {
    metaStore.delete(all[i].id);
    dataStore.delete(all[i].id);
  }
  await transactionDone(tx);
}

function pruneMemory(keep: number): void {
  const ids = [...memoryMeta.values()].sort((a, b) => a.createdAt - b.createdAt).map((m) => m.id);
  const excess = ids.length - Math.max(0, keep);
  for (let i = 0; i < excess; i++) {
    memoryMeta.delete(ids[i]);
    memoryData.delete(ids[i]);
  }
}

// Save one match's encoded replay. Returns null (and saves nothing) if the
// bytes are empty or storage refuses it — a missing replay is never fatal.
export async function saveMatchReplay(
  bytes: Uint8Array,
  info: NewReplayMeta,
): Promise<SavedReplayMeta | null> {
  if (!bytes || bytes.byteLength === 0) return null;
  const meta: SavedReplayMeta = {
    ...info,
    id: newId(),
    createdAt: Date.now(),
    bytes: bytes.byteLength,
  };
  const data = bytes.slice();
  const db = await openDb();
  if (!db) {
    memoryMeta.set(meta.id, meta);
    memoryData.set(meta.id, data);
    pruneMemory(MAX_SAVED_REPLAYS);
    return meta;
  }
  try {
    // Make room first so the write itself is unlikely to hit the quota.
    await pruneDb(db, MAX_SAVED_REPLAYS - 1);
    await writeRecord(db, meta, data);
    await pruneDb(db, MAX_SAVED_REPLAYS);
    return meta;
  } catch {
    // Quota / transient failure: trim harder, then try once more.
    try {
      await pruneDb(db, Math.floor(MAX_SAVED_REPLAYS / 2));
      await writeRecord(db, meta, data);
      return meta;
    } catch {
      return null;
    }
  }
}

// Metadata for every saved replay, newest first (blobs are not loaded here).
export async function listSavedReplays(): Promise<SavedReplayMeta[]> {
  const db = await openDb();
  if (!db) return [...memoryMeta.values()].sort(byNewest);
  try {
    const tx = db.transaction(META_STORE, 'readonly');
    const rows = await requestResult(tx.objectStore(META_STORE).getAll() as IDBRequest<SavedReplayMeta[]>);
    return rows.filter((r) => r && typeof r.id === 'string').sort(byNewest);
  } catch {
    return [...memoryMeta.values()].sort(byNewest);
  }
}

// The encoded replay-codec bytes for one saved match.
export async function loadSavedReplay(id: string): Promise<Uint8Array | null> {
  const db = await openDb();
  if (!db) return memoryData.get(id) ?? null;
  try {
    const tx = db.transaction(DATA_STORE, 'readonly');
    const buf = await requestResult(tx.objectStore(DATA_STORE).get(id) as IDBRequest<ArrayBuffer | undefined>);
    return buf ? new Uint8Array(buf) : null;
  } catch {
    return memoryData.get(id) ?? null;
  }
}

export async function deleteSavedReplay(id: string): Promise<void> {
  memoryMeta.delete(id);
  memoryData.delete(id);
  const db = await openDb();
  if (!db) return;
  try {
    const tx = db.transaction([META_STORE, DATA_STORE], 'readwrite');
    tx.objectStore(META_STORE).delete(id);
    tx.objectStore(DATA_STORE).delete(id);
    await transactionDone(tx);
  } catch {
    /* the in-memory copy is already gone; the row will age out of the cap */
  }
}
