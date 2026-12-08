"""SQLite persistence for the OEM server: releases, deployments, trials (evidence), events."""
import sqlite3, threading, time, json

SCHEMA = """
CREATE TABLE IF NOT EXISTS releases (
  major INTEGER PRIMARY KEY, version TEXT, build TEXT, notes TEXT, created_utc TEXT);
CREATE TABLE IF NOT EXISTS deployments (
  id INTEGER PRIMARY KEY AUTOINCREMENT, vehicle TEXT, major INTEGER, requested_utc TEXT,
  status TEXT, trial_pk INTEGER, updated_utc TEXT);
CREATE TABLE IF NOT EXISTS trials (
  id INTEGER PRIMARY KEY AUTOINCREMENT, vehicle TEXT, trial_id INTEGER, candidate TEXT, validated TEXT,
  verdict TEXT, reason TEXT, contract TEXT, decided_by TEXT, trial_ms INTEGER, frames INTEGER,
  cmds_ok INTEGER, signal INTEGER, started_utc TEXT, received_utc TEXT,
  sha256 TEXT UNIQUE, hmac TEXT, verified INTEGER, raw BLOB);
CREATE TABLE IF NOT EXISTS events (
  id INTEGER PRIMARY KEY AUTOINCREMENT, vehicle TEXT, received_utc TEXT, received_ms INTEGER,
  kind TEXT, version TEXT, text TEXT, raw TEXT);
"""

CATALOG = [
    (1, "1.0.0", "tbm-fw 1.0.0+b1102", "Production baseline. Connectivity stack, remote commands, OTA client."),
    (2, "2.0.0", "tbm-fw 2.0.0+b1217", "Remote-command scheduler rework; reduced radio wake time."),
    (3, "3.0.0", "tbm-fw 3.0.0+b1240", "Security patch bundle (TLS library update, certificate pinning)."),
    (4, "4.0.0", "tbm-fw 4.0.0+b1251", "Remote start performance profile for cold-climate markets."),
    (5, "5.0.0", "tbm-fw 5.0.0+b1263", "Connectivity status reporting at higher frequency for fleet analytics."),
]


def utc(ts=None):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(ts or time.time()))


def decided_by(verdict, reason):
    r = (reason or "").lower()
    if verdict == "ACCEPT":
        return "All checks passed"
    if "signal" in r:
        return "Shadow chamber"
    if "ml anomaly" in r:
        return "Anomaly model"
    if "contract violation" in r:
        return "Contract rules"
    if "insufficient" in r:
        return "Trial window"
    return "Guard"


class Store:
    def __init__(self, path):
        self.db = sqlite3.connect(path, check_same_thread=False)
        self.db.row_factory = sqlite3.Row
        self.lock = threading.Lock()
        with self.lock:
            self.db.executescript(SCHEMA)
            if not self.db.execute("SELECT COUNT(*) FROM releases").fetchone()[0]:
                self.db.executemany("INSERT INTO releases VALUES (?,?,?,?,?)",
                                    [(m, v, b, n, utc()) for m, v, b, n in CATALOG])
            self.db.commit()

    def q(self, sql, args=()):
        with self.lock:
            return [dict(r) for r in self.db.execute(sql, args).fetchall()]

    def x(self, sql, args=()):
        with self.lock:
            cur = self.db.execute(sql, args)
            self.db.commit()
            return cur.lastrowid

    # -- releases / deployments
    def releases(self):
        return self.q("SELECT * FROM releases ORDER BY major")

    def deploy(self, vehicle, major):
        return self.x("INSERT INTO deployments (vehicle, major, requested_utc, status, updated_utc) VALUES (?,?,?,?,?)",
                      (vehicle, major, utc(), "Queued", utc()))

    def deployments(self, vehicle=None, limit=50):
        if vehicle:
            return self.q("SELECT * FROM deployments WHERE vehicle=? ORDER BY id DESC LIMIT ?", (vehicle, limit))
        return self.q("SELECT * FROM deployments ORDER BY id DESC LIMIT ?", (limit,))

    def deployment_status(self, vehicle, major, status, trial_pk=None, only_open=True):
        open_states = ("Queued", "Sent", "Installing", "In trial")
        rows = self.q("SELECT id, status FROM deployments WHERE vehicle=? AND major=? ORDER BY id DESC LIMIT 1",
                      (vehicle, major))
        if not rows or (only_open and rows[0]["status"] not in open_states):
            return None
        self.x("UPDATE deployments SET status=?, trial_pk=COALESCE(?, trial_pk), updated_utc=? WHERE id=?",
               (status, trial_pk, utc(), rows[0]["id"]))
        return rows[0]["id"]

    # -- trials
    def add_trial(self, b, raw, sha, mac, verified):
        verdict = b.get("verdict")
        return self.x("""INSERT INTO trials (vehicle, trial_id, candidate, validated, verdict, reason, contract,
                         decided_by, trial_ms, frames, cmds_ok, signal, started_utc, received_utc, sha256, hmac, verified, raw)
                         VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                      (b.get("vehicle"), b.get("trial_id"), b.get("candidate"), b.get("validated"), verdict,
                       b.get("reason"), b.get("contract"), decided_by(verdict, b.get("reason")), b.get("trial_ms"),
                       b.get("frames"), b.get("cmds_ok"), b.get("shadow_signal"), b.get("started_utc"), utc(),
                       sha, mac, 1 if verified else 0, raw))

    def trials(self, limit=200):
        return self.q("""SELECT id, vehicle, trial_id, candidate, validated, verdict, reason, contract, decided_by,
                         trial_ms, frames, cmds_ok, signal, started_utc, received_utc, sha256, verified
                         FROM trials ORDER BY id DESC LIMIT ?""", (limit,))

    def trial(self, pk):
        rows = self.q("SELECT * FROM trials WHERE id=?", (pk,))
        return rows[0] if rows else None

    def sha_exists(self, sha):
        return bool(self.q("SELECT 1 FROM trials WHERE sha256=?", (sha,)))

    # -- events
    def add_event(self, vehicle, ms, e):
        return self.x("INSERT INTO events (vehicle, received_utc, received_ms, kind, version, text, raw) VALUES (?,?,?,?,?,?,?)",
                      (vehicle, utc(ms / 1000), ms, e.get("kind"), e.get("version"), e.get("text"), json.dumps(e)))

    def events(self, vehicle, limit=40):
        return self.q("SELECT id, vehicle, received_utc, received_ms, kind, version, text, raw FROM events "
                      "WHERE vehicle=? ORDER BY id DESC LIMIT ?", (vehicle, limit))
