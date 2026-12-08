"""
Simulated vehicle for the OEM server - speaks exactly the protocol of the QNX
`evidence` process (telemetry, events, HMAC-signed bundles) and reproduces the
behaviour measured on the QNX 8.0 target (timings and reasons from real runs):

  v2  shadow chamber SIGSEGV after ~4.5 s          -> REJECT, rollback
  v3  survives the 8 s window                      -> ACCEPT, goes live
  v4  contract rules R4/R5 broken after ~0.7 s     -> REJECT, rollback
  v5  anomaly model: conn-status rate z=45.9 at 8 s -> REJECT, rollback

It reports source "sim"; the dashboard labels it as a simulator.
Use it to develop or demo the dashboard without the QNX target.

  python simvehicle.py [--server http://127.0.0.1:8000] [--id SIM-01] [--key otg-demo-key-change-me]
"""
import argparse, hashlib, hmac, json, random, time, urllib.request

PROFILES = {
    2: dict(at=4.55, accept=0, signal=11, rate=18.4,
            reason="shadow chamber killed by signal 11 (SIGSEGV) - candidate traffic faults the receiver",
            contract="R2 cmd#3 incomplete: frame 2 missing (got frame 3)", hard_at=4.4, z=0.9),
    3: dict(at=8.09, accept=1, signal=0, rate=18.4,
            reason="chamber survived the window, all commands complete, contract ok",
            contract="rules ok; ML 0 of 7 windows anomalous (baseline 12 windows)", hard_at=None, z=0.9),
    4: dict(at=0.69, accept=0, signal=0, rate=18.4,
            reason="contract violation: R4 cmd#1 accel_rpm_s=500 exceeds 100; R5 cmd#1 target step 60 -> 120 rpm exceeds 40 rpm (+0 more)",
            contract="R4 cmd#1 accel_rpm_s=500 exceeds 100; R5 cmd#1 target step 60 -> 120 rpm exceeds 40 rpm (+0 more)",
            hard_at=0.6, z=0.9),
    5: dict(at=8.09, accept=0, signal=0, rate=63.0,
            reason="contract violation: ML anomaly: 8 of 8 windows abnormal, worst conn-status rate z=45.9",
            contract="ML anomaly: 8 of 8 windows abnormal, worst conn-status rate z=45.9", hard_at=None, z=45.9),
}


class Sim:
    def __init__(self, server, vid, key):
        self.server, self.id, self.key = server.rstrip("/"), vid, key.encode()
        self.t0 = time.monotonic()
        self.validated, self.slot = 1, "A"
        self.rejected = ""
        self.mode = "NORMAL"
        self.cand = None
        self.trial_t = 0
        self.verdict_t = None
        self.rpm = 0.0
        self.frames_in = self.to_drive = self.to_shadow = self.quar = 0
        self.steps = 0
        self.base = 0
        self.timeline, self.samples = [], []
        self.pre_events = []
        self.post_until = None
        self.pending = []   # (due_time, fn)
        self.trial_no = 0
        self.shadow_frames = 0
        self.cmds = 0

    def ms(self):
        return int((time.monotonic() - self.t0) * 1000)

    def post(self, path, body, headers=None):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        req = urllib.request.Request(self.server + path, data=data, method="POST",
                                     headers={"Content-Type": "application/json", **(headers or {})})
        try:
            with urllib.request.urlopen(req, timeout=2) as r:
                return json.loads(r.read() or b"{}")
        except Exception as e:
            print("post", path, "failed:", e)
            return {}

    def ver(self, major, slot):
        return f"{major}.0/{slot}"

    def event(self, kind, text, **kw):
        e = {"vehicle": self.id, "t_ms": self.ms(), "kind": kind, "text": text,
             "version": kw.pop("version", self.ver(self.cand or self.validated, "B")),
             "accept": 0, "signal": 0, "frames": 0, "cmds_ok": 0, "trial_ms": 0, "contract": ""}
        e.update(kw)
        rec = {"t": self.ms(), "kind": kind, "text": text}
        (self.timeline if (self.mode == "TRIAL" or self.post_until) else self.pre_events).append(rec)
        self.pre_events = self.pre_events[-12:]
        self.post("/api/v1/ingest/event", e)
        print(f"[{self.ms()/1000:7.2f}] {kind}: {text}")

    def later(self, dt, fn):
        self.pending.append((time.monotonic() + dt, fn))

    # ---- lifecycle
    def release(self, major):
        if major == self.validated or self.mode != "NORMAL":
            return
        self.event("release_rx", f"OEM release of v{major}.0 received from server", version=self.ver(major, "B"))
        def ota():
            self.cand = major
            self.event("ota_start", f"telematics module installed v{major}.0 (was v{self.validated}.0)", version=self.ver(major, "B"))
            self.later(0.05, self.start_trial)
        self.later(0.3, ota)

    def start_trial(self):
        self.trial_no += 1
        self.mode = "TRIAL"
        self.trial_t = time.monotonic()
        self.trial_start_ms = self.ms()
        self.trial_id = int(time.time())
        self.started_utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        self.validated_at_start = self.ver(self.validated, self.slot)
        self.timeline = [e for e in self.pre_events if e["t"] >= self.ms() - 5000]
        self.samples = [s for s in self.samples if s[0] >= self.ms() - 3000]
        self.shadow_frames, self.cmds = 0, 0
        self.event("trial_start", f"candidate {self.ver(self.cand, 'B')} quarantined, shadow chamber started")

    def elapsed(self):
        return time.monotonic() - self.trial_t if self.mode == "TRIAL" else 0

    def verdict(self):
        p = PROFILES.get(self.cand, PROFILES[3])
        tm = int(self.elapsed() * 1000)
        self.verdict_ms = self.ms()
        self.event("verdict", ("ACCEPT: " if p["accept"] else "REJECT: ") + p["reason"], accept=p["accept"],
                   signal=p["signal"], frames=self.shadow_frames, cmds_ok=self.cmds, trial_ms=tm, contract=p["contract"])
        self.result = dict(p, trial_ms=tm, frames=self.shadow_frames, cmds_ok=self.cmds)
        self.post_until = time.monotonic() + 2.5
        cand = self.cand
        if p["accept"]:
            self.mode = "ACTIVE_NEW"
            self.validated, self.slot = cand, "B"
            self.rejected = ""
            self.event("guard_sent", f"ACCEPT v{cand} sent to telematics module (guard decision applied to software sender)",
                       accept=1, version=self.ver(cand, "B"))
            def norm():
                self.mode = "NORMAL"
                self.event("active", "new version active, firewall back to NORMAL", version=self.ver(cand, "B"))
            self.later(1.0, norm)
        else:
            self.mode = "NORMAL"
            self.rejected = self.ver(cand, "B")
            self.event("guard_sent", f"ROLLBACK v{cand} sent to telematics module (guard decision applied to software sender)",
                       accept=2, version=self.ver(cand, "B"))
            def rb():
                self.event("rollback", f"telematics module reverted to v{self.validated}.0", version=self.ver(self.validated, self.slot))
                self.rejected = self.ver(cand, "B")
            self.later(0.05, rb)
        self.cand = None
        self.later(2.5, self.bundle)

    def bundle(self):
        r = self.result
        tl = [{"t": e["t"] - self.trial_start_ms, "kind": e["kind"], "text": e["text"]} for e in self.timeline]
        wh = [[s[0] - self.trial_start_ms, round(s[1], 1), s[2], s[3]] for s in self.samples]
        in_trial = [s for s in self.samples if self.trial_start_ms <= s[0] <= self.verdict_ms]
        b = {"schema": "otg.evidence/1", "vehicle": self.id, "trial_id": self.trial_id, "trial_no": self.trial_no,
             "started_utc": self.started_utc, "validated": self.validated_at_start,
             "candidate": self.last_cand,
             "verdict": "ACCEPT" if r["accept"] else "REJECT", "reason": r["reason"], "contract": r["contract"],
             "shadow_signal": r["signal"], "trial_ms": r["trial_ms"], "frames": r["frames"], "cmds_ok": r["cmds_ok"],
             "receiver": {"wheel_min_rpm": min(s[1] for s in self.samples), "wheel_max_rpm": max(s[1] for s in self.samples),
                          "wheel_min_rpm_in_trial": min((s[1] for s in in_trial), default=60.0),
                          "safe_state_entered": any(s[2] for s in self.samples),
                          "max_cmd_age_ms_in_trial": max((s[3] for s in in_trial), default=0)},
             "timeline": tl, "wheel": wh}
        raw = json.dumps(b, separators=(",", ":")).encode()
        sha = hashlib.sha256(raw).hexdigest()
        mac = hmac.new(self.key, raw, hashlib.sha256).hexdigest()
        res = self.post("/api/v1/ingest/evidence", raw, {"X-OTG-SHA256": sha, "X-OTG-HMAC": mac})
        print("bundle delivered", res)
        self.post_until = None
        self.timeline = []

    # ---- 4 Hz loop
    def tick(self):
        now = time.monotonic()
        for due, fn in sorted(self.pending, key=lambda x: x[0]):
            if due <= now:
                self.pending.remove((due, fn))
                fn()
        p = PROFILES.get(self.cand, PROFILES[3]) if self.cand else None
        if self.mode == "TRIAL":
            self.last_cand = self.ver(self.cand, "B")
            el = self.elapsed()
            self.shadow_frames = int(el * p["rate"])
            self.cmds = int((el + 1.5) // 2)
            if el >= p["at"]:
                self.verdict()
            elif int(el * 2) != getattr(self, "_last_half", -1):
                self._last_half = int(el * 2)
                self.post("/api/v1/ingest/event", {"vehicle": self.id, "t_ms": self.ms(), "kind": "shadow",
                          "version": self.ver(self.cand, "B"), "accept": 0, "signal": 0, "frames": self.shadow_frames,
                          "cmds_ok": self.cmds, "trial_ms": int(el * 1000),
                          "text": f"shadow: {self.shadow_frames} frames, {self.cmds} complete commands", "contract": ""})

        target = 60.0
        self.rpm += (target - self.rpm) * 0.5 if abs(target - self.rpm) > 0.05 else target - self.rpm
        rate = (p["rate"] if self.mode == "TRIAL" else 18.4) / 4
        self.frames_in += int(rate)
        if self.mode == "TRIAL":
            self.to_shadow += int(rate)
        else:
            self.to_drive += int(rate)
        self.steps += int(self.rpm * 1600 / 60 / 4)
        self.base += 0.25
        age = random.randint(2, 6)
        self.samples.append((self.ms(), self.rpm, 0, age))
        self.samples = self.samples[-200:]

        el = self.elapsed()
        windows = int(el) if self.mode == "TRIAL" else 0
        hard = 1 if (self.mode == "TRIAL" and p and p["hard_at"] is not None and el >= p["hard_at"]) else 0
        anom = windows if (p and p["z"] > 6) else 0
        z = p["z"] if (p and windows) else 0.0
        if self.mode == "TRIAL":
            reason = p["contract"] if hard else (f"rules ok; ML {anom} of {windows} windows anomalous (baseline {int(self.base)} windows)")
        else:
            reason = f"rules ok; ML 0 of 0 windows anomalous (baseline {int(self.base)} windows)"
        t = {"vehicle": self.id, "source": "sim", "t_ms": self.ms(),
             "links": {"firewall": 1, "wheel": 1, "contract": 1},
             "fw": {"mode": self.mode, "validated": self.ver(self.validated, self.slot),
                    "candidate": self.ver(self.cand, "B") if self.cand else "", "rejected": self.rejected,
                    "in": self.frames_in, "to_drive": self.to_drive, "to_shadow": self.to_shadow,
                    "quarantined": self.quar, "queue_drops": 0},
             "wheel": {"rpm": round(self.rpm, 1), "target_rpm": 60.0, "safe": 0, "enable": 1, "steps": self.steps,
                       "jitter_max_us": 11396, "jitter_p99_us": 2000, "gaps": 0, "cmd_age_ms": age},
             "contract": {"ok": 0 if (hard or anom >= 2) else 1, "hard": hard, "trained": 1 if self.base >= 5 else 0,
                          "base": int(self.base), "windows": windows, "anom": anom, "worst_z": z,
                          "violations": 2 if hard else 0, "reason": reason},
             "trial": {"active": 1 if self.mode == "TRIAL" else 0, "candidate": self.ver(self.cand, "B") if self.cand else "",
                       "elapsed_ms": int(el * 1000)}}
        r = self.post("/api/v1/ingest/telemetry", t)
        if r.get("release"):
            self.release(int(r["release"]))

    def run(self):
        print(f"simulated vehicle {self.id} -> {self.server}")
        nxt = time.monotonic()
        while True:
            self.tick()
            nxt += 0.25
            time.sleep(max(0, nxt - time.monotonic()))


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", default="http://127.0.0.1:8000")
    ap.add_argument("--id", default="SIM-01")
    ap.add_argument("--key", default="otg-demo-key-change-me")
    a = ap.parse_args()
    Sim(a.server, a.id, a.key).run()
