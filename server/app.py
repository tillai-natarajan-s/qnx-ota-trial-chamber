"""
OEM server - release console, live trial monitor and evidence store.

Vehicle side (QNX `evidence` process) talks to it over plain HTTP/JSON:
  POST /api/v1/ingest/telemetry   live state, 4 Hz. Reply: {"release": N} when a release is queued.
  POST /api/v1/ingest/event       lifecycle events
  POST /api/v1/ingest/evidence    signed trial bundle (X-OTG-SHA256, X-OTG-HMAC)
The browser dashboard uses the /api/v1 read endpoints and the /ws WebSocket.

Run:  uvicorn app:app --host 0.0.0.0 --port 8000      (from the server/ folder)
Env:  OTG_KEY  shared HMAC key (must match the vehicle's otg.key)
      OTG_DB   SQLite file (default otg.db)
"""
import asyncio, hashlib, hmac, json, os, time
from collections import deque
from pathlib import Path

from fastapi import FastAPI, HTTPException, Request, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, JSONResponse, Response
from fastapi.staticfiles import StaticFiles

from store import Store, utc

HERE = Path(__file__).parent
KEY = os.environ.get("OTG_KEY", "otg-demo-key-change-me").encode()
KEY_ID = hashlib.sha256(KEY).hexdigest()[:8]
store = Store(os.environ.get("OTG_DB", str(HERE / "otg.db")))
app = FastAPI(title="OTA Trial Chamber - OEM server", version="1.0")

OFFLINE_AFTER_S = 2.0
HISTORY_S = 300


class Vehicle:
    def __init__(self, vid):
        self.id = vid
        self.telemetry = None
        self.last_seen = 0.0
        self.history = deque()          # (server_ms, rpm, mode, safe)
        self.pending_release = 0
        self.source = "unknown"

    def online(self):
        return time.time() - self.last_seen < OFFLINE_AFTER_S

    def summary(self):
        return {"id": self.id, "online": self.online(), "last_seen_utc": utc(self.last_seen) if self.last_seen else None,
                "age_s": round(time.time() - self.last_seen, 1) if self.last_seen else None,
                "source": self.source, "pending_release": self.pending_release, "telemetry": self.telemetry}


vehicles: dict[str, Vehicle] = {}
clients: set[WebSocket] = set()


def veh(vid):
    if vid not in vehicles:
        vehicles[vid] = Vehicle(vid)
    return vehicles[vid]


async def broadcast(msg):
    dead = []
    data = json.dumps(msg)
    for ws in list(clients):
        try:
            await ws.send_text(data)
        except Exception:
            dead.append(ws)
    for ws in dead:
        clients.discard(ws)


def now_ms():
    return int(time.time() * 1000)


# --------------------------------------------------------------------------- vehicle ingest
@app.post("/api/v1/ingest/telemetry")
async def ingest_telemetry(req: Request):
    t = await req.json()
    v = veh(t.get("vehicle", "unknown"))
    was_online = v.online()
    v.telemetry, v.last_seen, v.source = t, time.time(), t.get("source", "unknown")
    ms = now_ms()
    v.history.append((ms, t.get("wheel", {}).get("rpm", 0), t.get("fw", {}).get("mode", "UNKNOWN"),
                      t.get("wheel", {}).get("safe", 0)))
    while v.history and v.history[0][0] < ms - HISTORY_S * 1000:
        v.history.popleft()
    reply = {"ok": True, "release": 0}
    if v.pending_release:
        reply["release"] = v.pending_release
        store.deployment_status(v.id, v.pending_release, "Sent")
        await broadcast({"type": "deployments", "vehicle": v.id})
        v.pending_release = 0
    await broadcast({"type": "telemetry", "vehicle": v.id, "server_ms": ms, "online": True,
                     "came_online": not was_online, "data": t})
    return reply


@app.post("/api/v1/ingest/event")
async def ingest_event(req: Request):
    e = await req.json()
    vid = e.get("vehicle", "unknown")
    ms = now_ms()
    pk = store.add_event(vid, ms, e)
    kind = e.get("kind")
    try:
        major = int(str(e.get("version", "0")).split(".")[0])
    except ValueError:
        major = 0
    if kind == "ota_start":
        store.deployment_status(vid, major, "Installing")
    elif kind == "trial_start":
        store.deployment_status(vid, major, "In trial")
    await broadcast({"type": "event", "vehicle": vid, "server_ms": ms, "id": pk, "data": e,
                     "received_utc": utc(ms / 1000)})
    await broadcast({"type": "deployments", "vehicle": vid})
    return {"ok": True}


@app.post("/api/v1/ingest/evidence")
async def ingest_evidence(req: Request):
    raw = await req.body()
    sha = hashlib.sha256(raw).hexdigest()
    mac = hmac.new(KEY, raw, hashlib.sha256).hexdigest()
    if req.headers.get("x-otg-sha256", "").lower() != sha:
        raise HTTPException(400, "sha256 header does not match body")
    if not hmac.compare_digest(req.headers.get("x-otg-hmac", "").lower(), mac):
        raise HTTPException(401, "HMAC verification failed: bundle not signed by a trusted vehicle key")
    if store.sha_exists(sha):
        return JSONResponse({"ok": True, "duplicate": True}, status_code=409)
    try:
        b = json.loads(raw)
    except ValueError:
        raise HTTPException(400, "bundle is not valid JSON")
    if b.get("schema") != "otg.evidence/1":
        raise HTTPException(400, "unknown bundle schema")
    pk = store.add_trial(b, raw, sha, mac, True)
    try:
        major = int(str(b.get("candidate", "0")).split(".")[0])
    except ValueError:
        major = 0
    store.deployment_status(b.get("vehicle"), major, "Accepted" if b.get("verdict") == "ACCEPT" else "Rejected", pk)
    await broadcast({"type": "evidence", "vehicle": b.get("vehicle"), "id": pk})
    await broadcast({"type": "deployments", "vehicle": b.get("vehicle")})
    return {"ok": True, "id": pk, "sha256": sha}


# --------------------------------------------------------------------------- dashboard API
@app.get("/api/v1/server")
def server_info():
    return {"key_id": KEY_ID, "version": app.version, "time_utc": utc()}


@app.get("/api/v1/vehicles")
def list_vehicles():
    return [v.summary() for v in vehicles.values()]


@app.get("/api/v1/vehicles/{vid}")
def vehicle(vid: str):
    if vid not in vehicles:
        raise HTTPException(404, "unknown vehicle")
    return vehicles[vid].summary()


@app.get("/api/v1/vehicles/{vid}/history")
def history(vid: str):
    if vid not in vehicles:
        return {"now_ms": now_ms(), "samples": []}
    return {"now_ms": now_ms(), "samples": list(vehicles[vid].history)}


@app.get("/api/v1/vehicles/{vid}/events")
def events(vid: str, limit: int = 40):
    return store.events(vid, limit)


@app.get("/api/v1/releases")
def releases():
    return store.releases()


@app.post("/api/v1/releases/{major}/deploy")
async def deploy(major: int, req: Request):
    body = await req.json()
    vid = body.get("vehicle")
    if not vid or vid not in vehicles:
        raise HTTPException(404, "unknown vehicle")
    if not any(r["major"] == major for r in store.releases()):
        raise HTTPException(404, "unknown release")
    v = vehicles[vid]
    if not v.online():
        raise HTTPException(409, "vehicle offline")
    if v.telemetry and v.telemetry.get("fw", {}).get("mode") == "TRIAL":
        raise HTTPException(409, "a trial is already running on this vehicle")
    v.pending_release = major
    pk = store.deploy(vid, major)
    await broadcast({"type": "deployments", "vehicle": vid})
    return {"ok": True, "deployment": pk}


@app.get("/api/v1/deployments")
def deployments(vehicle: str | None = None):
    return store.deployments(vehicle)


@app.get("/api/v1/trials")
def trials():
    return store.trials()


@app.get("/api/v1/trials/{pk}")
def trial(pk: int):
    t = store.trial(pk)
    if not t:
        raise HTTPException(404, "unknown trial")
    raw = t.pop("raw")
    t["bundle"] = json.loads(raw)
    t["recheck_sha256"] = hashlib.sha256(raw).hexdigest() == t["sha256"]
    t["recheck_hmac"] = hmac.compare_digest(hmac.new(KEY, raw, hashlib.sha256).hexdigest(), t["hmac"])
    t["key_id"] = KEY_ID
    return t


@app.get("/api/v1/trials/{pk}/bundle")
def trial_bundle(pk: int):
    t = store.trial(pk)
    if not t:
        raise HTTPException(404, "unknown trial")
    name = f"trial-{t['vehicle']}-{t['trial_id']}.json"
    return Response(t["raw"], media_type="application/json",
                    headers={"Content-Disposition": f'attachment; filename="{name}"',
                             "X-OTG-SHA256": t["sha256"], "X-OTG-HMAC": t["hmac"]})


@app.get("/api/v1/trials/{pk}/signature")
def trial_signature(pk: int):
    t = store.trial(pk)
    if not t:
        raise HTTPException(404, "unknown trial")
    name = f"trial-{t['vehicle']}-{t['trial_id']}.json.sig"
    body = f"sha256 {t['sha256']}\nhmac-sha256 {t['hmac']}\nkey-id {KEY_ID}\n"
    return Response(body, media_type="text/plain", headers={"Content-Disposition": f'attachment; filename="{name}"'})


@app.websocket("/ws")
async def ws(sock: WebSocket):
    await sock.accept()
    clients.add(sock)
    try:
        while True:
            await sock.receive_text()
    except WebSocketDisconnect:
        clients.discard(sock)


async def watchdog():
    """Tell dashboards when a vehicle goes silent."""
    state = {}
    while True:
        await asyncio.sleep(0.5)
        for v in vehicles.values():
            on = v.online()
            if state.get(v.id) != on:
                state[v.id] = on
                await broadcast({"type": "link", "vehicle": v.id, "online": on})


@app.on_event("startup")
async def _start():
    asyncio.create_task(watchdog())


@app.get("/")
def index():
    return FileResponse(HERE / "static" / "index.html")


app.mount("/static", StaticFiles(directory=HERE / "static"), name="static")
