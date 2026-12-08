# OEM server and dashboard

FastAPI + SQLite + plain HTML/CSS/JS (no build step). Receives telemetry, lifecycle events and
HMAC-signed evidence bundles from the vehicle's `evidence` process, and lets the release engineer
push a firmware release to the vehicle.

## Run (Windows, from this folder)

    pip install -r requirements.txt
    uvicorn app:app --host 0.0.0.0 --port 8000

Open http://localhost:8000. Allow Python through Windows Firewall (Private network) when asked,
so the QNX VM (192.168.56.x) can reach port 8000.

## Without the QNX target

    python simvehicle.py

A simulated vehicle that speaks the same protocol and reproduces the behaviour measured on QNX 8.0.
The dashboard labels it "Simulator".

## Signing key

Vehicle and server share one HMAC key. Default: `otg-demo-key-change-me`.
Production: put a random key in `otg.key` next to the binaries on the vehicle and set `OTG_KEY`
to the same value before starting the server. A bundle whose HMAC does not verify is refused (HTTP 401).

## API

| Method | Path | Used by |
|---|---|---|
| POST | /api/v1/ingest/telemetry | vehicle, 4 Hz; reply carries a queued release |
| POST | /api/v1/ingest/event | vehicle, lifecycle events |
| POST | /api/v1/ingest/evidence | vehicle, signed bundle (X-OTG-SHA256, X-OTG-HMAC) |
| GET | /api/v1/vehicles, /vehicles/{id}, /history, /events | dashboard |
| GET | /api/v1/releases ; POST /api/v1/releases/{major}/deploy | dashboard |
| GET | /api/v1/deployments, /trials, /trials/{id}, /trials/{id}/bundle, /signature | dashboard |
| WS | /ws | dashboard live updates |
