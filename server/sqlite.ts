// The shared SQLite connection (one file, WAL). db.ts and the economy modules
// (economy.ts / market.ts / trades.ts) all import it from here so there is a
// single handle and no import cycle between them.
//
// Backed by Node's built-in `node:sqlite` driver (DatabaseSync) — no native
// npm dependency, no prebuilt binary / ABI rebuild step. It is the same SQLite
// engine and file format as before; the small wrapper below restores the two
// better-sqlite3 conveniences the codebase relies on: `pragma()` (expressed as
// exec'd PRAGMA statements) and `transaction()` (BEGIN/COMMIT with savepoints
// for nesting).

import fs from 'node:fs';
import path from 'node:path';
import { DatabaseSync } from 'node:sqlite';

const dataDir = process.env.DATA_DIR
  ? path.resolve(process.env.DATA_DIR)
  : path.join(process.cwd(), 'data');
fs.mkdirSync(dataDir, { recursive: true, mode: 0o700 });

export const databasePath = process.env.DATABASE_PATH
  ? path.resolve(process.env.DATABASE_PATH)
  : path.join(dataDir, 'instagib.sqlite');

// The statement surface the rest of the server is written against (a subset of
// better-sqlite3's Statement). Parameters are untyped because callers bind both
// positional values and named objects; results are cast at the call site, as
// before.
export interface Statement {
  run(...params: any[]): { changes: number; lastInsertRowid: number };
  get(...params: any[]): any;
  all(...params: any[]): any[];
}

class SqliteDatabase {
  private db: DatabaseSync;
  private txDepth = 0;

  constructor(file: string) {
    this.db = new DatabaseSync(file);
    // WAL + NORMAL: fsync only at checkpoint instead of on every commit. Still
    // crash-safe (only an OS/power loss in the small WAL window can lose the
    // last few transactions — acceptable for game stats), and it removes a
    // synchronous fsync from the shared event loop on every write. Match-end
    // stat writes and logins no longer risk stalling the 64Hz game tick on a
    // slow (e.g. network-backed) disk.
    this.db.exec('PRAGMA journal_mode = WAL');
    this.db.exec('PRAGMA busy_timeout = 5000');
    this.db.exec('PRAGMA synchronous = NORMAL');
  }

  exec(sql: string): void {
    this.db.exec(sql);
  }

  prepare(sql: string): Statement {
    return this.db.prepare(sql) as unknown as Statement;
  }

  // better-sqlite3-style transaction: returns a callable that runs `fn` inside
  // one transaction and rolls back if it throws. Nested calls become
  // SAVEPOINTs, so a transaction helper can be composed from smaller ones
  // (e.g. mintItem inside onboardAccount). All callbacks in this codebase are
  // synchronous, which is what makes the single depth counter sufficient.
  transaction<A extends any[], R>(fn: (...args: A) => R): (...args: A) => R {
    return (...args: A): R => {
      const nested = this.txDepth > 0;
      const savepoint = `ig_tx_${this.txDepth}`;
      this.db.exec(nested ? `SAVEPOINT ${savepoint}` : 'BEGIN');
      this.txDepth++;
      try {
        const result = fn(...args);
        this.db.exec(nested ? `RELEASE ${savepoint}` : 'COMMIT');
        this.txDepth--;
        return result;
      } catch (err) {
        try {
          this.db.exec(nested ? `ROLLBACK TO ${savepoint}` : 'ROLLBACK');
          if (nested) this.db.exec(`RELEASE ${savepoint}`);
        } catch {
          // Already rolled back (e.g. SQLite aborted the transaction itself).
        }
        this.txDepth--;
        throw err;
      }
    };
  }

  close(): void {
    this.db.close();
  }
}

export const sqlite = new SqliteDatabase(databasePath);
