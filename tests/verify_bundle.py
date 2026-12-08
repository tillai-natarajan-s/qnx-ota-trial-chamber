import hashlib, hmac, json, sys
sha, mac, n = sys.argv[1], sys.argv[2], int(sys.argv[3])
key = sys.argv[4].encode()
raw = open("tests/bundle.json", "rb").read()
assert len(raw) == n, "length"
assert hashlib.sha256(raw).hexdigest() == sha, "sha256"
assert hmac.compare_digest(hmac.new(key, raw, hashlib.sha256).hexdigest(), mac), "hmac"
b = json.loads(raw)
assert b["verdict"] == "REJECT" and b["shadow_signal"] == 11 and b["candidate"] == "2.0/B"
assert b["timeline"][0]["kind"] == "ota_start" and b["timeline"][0]["t"] == -100
assert b["receiver"]["safe_state_entered"] is False and b["receiver"]["wheel_min_rpm_in_trial"] == 60.0
print("RECORD TEST PASSED: bundle is valid JSON, sha256 + hmac verified in python,", len(b["wheel"]), "wheel samples,", len(b["timeline"]), "events")
