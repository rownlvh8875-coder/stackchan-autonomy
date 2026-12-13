"""Short, atomic SQLite transactions. No secrets or raw observations belong here."""

import math
from contextlib import ExitStack, contextmanager
from pathlib import Path

from .sqlite_runtime import WINDOWS_WAL, sqlite3
from .timing_diagnostics import sqlite_timing

if WINDOWS_WAL:
    from .windows_writer import writer_slot

_BUSY_MS = 250


class StateUnavailable(OSError):
    pass


def finite_time(value: float) -> float:
    if (
        isinstance(value, bool)
        or not isinstance(value, (float, int))
        or not math.isfinite(value)
        or value < 0
    ):
        raise ValueError("expected finite nonnegative wall time")
    return float(value)


class SQLiteState:
    def __init__(self, path: Path):
        if str(path) == ":memory:":
            raise ValueError("coordination requires a persistent file")
        self.path = Path(path).expanduser().resolve()

    def keep_wal_open(self) -> sqlite3.Connection | None:
        """Retain the WAL across lease I/O until the owner drains its worker."""
        if not WINDOWS_WAL:
            return None
        db = None
        try:
            # The keeper has no active transactions. The serial storage worker
            # can start and close it on different executor threads.
            with sqlite_timing("sqlite_connect"):
                self.path.parent.mkdir(parents=True, exist_ok=True)
                db = sqlite3.connect(
                    self.path,
                    timeout=_BUSY_MS / 1000,
                    isolation_level=None,
                    check_same_thread=False,
                )
                db.execute("PRAGMA synchronous=FULL")
                mode = db.execute("PRAGMA journal_mode").fetchone()
                if mode != ("wal",) and db.execute("PRAGMA journal_mode=WAL").fetchone() != (
                    "wal",
                ):
                    raise StateUnavailable("coordination storage unavailable")
                # Switching journal mode alone does not attach this connection to the WAL.
                db.execute("SELECT 1 FROM sqlite_schema LIMIT 1").fetchone()
            return db
        except (sqlite3.Error, OSError):
            if db is not None:
                db.close()
            raise StateUnavailable("coordination storage unavailable") from None

    @contextmanager
    def transaction(self, *, existing: bool = False):
        writer = ExitStack()
        db = None
        try:
            with sqlite_timing("sqlite_connect"):
                if existing:
                    db = sqlite3.connect(
                        self.path.as_uri() + "?mode=rw",
                        uri=True,
                        timeout=_BUSY_MS / 1000,
                        isolation_level=None,
                    )
                else:
                    self.path.parent.mkdir(parents=True, exist_ok=True)
                    db = sqlite3.connect(self.path, timeout=_BUSY_MS / 1000, isolation_level=None)
            with sqlite_timing("sqlite_synchronous"):
                db.execute("PRAGMA synchronous=FULL")
            remaining = _BUSY_MS
            if WINDOWS_WAL:
                with sqlite_timing("sqlite_writer_wait"):
                    remaining = writer.enter_context(writer_slot(self.path, _BUSY_MS))
            with sqlite_timing("sqlite_begin"):
                if remaining < _BUSY_MS:
                    db.execute(f"PRAGMA busy_timeout={remaining}").fetchone()
                db.execute("BEGIN IMMEDIATE")
                if remaining < _BUSY_MS:
                    db.execute(f"PRAGMA busy_timeout={_BUSY_MS}").fetchone()
            if not existing:
                for statement in (
                    "CREATE TABLE IF NOT EXISTS autonomy_clock (scope TEXT PRIMARY KEY, at REAL NOT NULL)",
                    "CREATE TABLE IF NOT EXISTS control_leases (resource TEXT PRIMARY KEY, owner TEXT, "
                    "generation INTEGER NOT NULL, expires_at REAL NOT NULL)",
                    "CREATE TABLE IF NOT EXISTS api_requests (id INTEGER PRIMARY KEY, namespace TEXT NOT NULL, "
                    "at REAL NOT NULL)",
                    "CREATE INDEX IF NOT EXISTS api_requests_time ON api_requests(namespace, at)",
                    "CREATE TABLE IF NOT EXISTS api_usage (namespace TEXT PRIMARY KEY, requests INTEGER NOT NULL, "
                    "input_tokens INTEGER NOT NULL, output_tokens INTEGER NOT NULL, failures INTEGER NOT NULL)",
                ):
                    with sqlite_timing("sqlite_schema"):
                        db.execute(statement)
            with sqlite_timing("sqlite_body"):
                yield db
            with sqlite_timing("sqlite_commit"):
                db.commit()
        except (sqlite3.Error, OSError):
            if db is not None:
                db.rollback()
            raise StateUnavailable("coordination storage unavailable") from None
        except BaseException:
            if db is not None:
                db.rollback()
            raise
        finally:
            with writer:
                if db is not None:
                    with sqlite_timing("sqlite_close"):
                        db.close()

    @staticmethod
    def observed_time(db, scope: str, now: float) -> float:
        now = finite_time(now)
        row = db.execute("SELECT at FROM autonomy_clock WHERE scope=?", (scope,)).fetchone()
        if row is not None:
            try:
                now = max(now, finite_time(row[0]))
            except ValueError:
                raise StateUnavailable("invalid persistent coordination clock") from None
        db.execute(
            "INSERT INTO autonomy_clock(scope,at) VALUES(?,?) ON CONFLICT(scope) "
            "DO UPDATE SET at=excluded.at",
            (scope, now),
        )
        return now
