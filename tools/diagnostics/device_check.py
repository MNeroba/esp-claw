#!/usr/bin/env python3
"""Device regression checks for the ESP-Claw diagnostics API.

Runs read-only checks against a live board and, with `--with-llm`, the three
diagnostic LLM tests (which do spend provider tokens).

Authentication: the firmware accepts a challenge/proof login where the proof is
HMAC-SHA256(stored_verifier, nonce). Pass `--verifier <64 hex chars>` (the 32-byte
hash from an NVS dump) or `--cookie` to reuse a session.

Examples:
    python3 tools/diagnostics/device_check.py --base-url http://192.168.8.207 \\
        --verifier 8ec9... --with-llm
"""
import argparse
import hashlib
import hmac
import json
import re
import sys
import time
import urllib.error
import urllib.request

PASS, FAIL, SKIP = "PASS", "FAIL", "SKIP"
results = []


def record(name, status, detail=""):
    results.append((name, status, detail))
    print(f"[{status}] {name}" + (f" — {detail}" if detail else ""))


def http(base, path, method="GET", body=None, cookie=None, timeout=30):
    headers = {"Accept": "application/json"}
    if body is not None:
        headers["Content-Type"] = "application/json"
        data = json.dumps(body).encode()
    else:
        data = None
    if cookie:
        headers["Cookie"] = cookie
    headers["Origin"] = base
    req = urllib.request.Request(base + path, data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read()
            return resp.status, raw, resp.headers
    except urllib.error.HTTPError as err:
        return err.code, err.read(), err.headers


def login(base, verifier_hex):
    status, raw, _ = http(base, "/api/auth/challenge")
    if status != 200:
        raise SystemExit(f"challenge failed: HTTP {status} {raw[:120]!r}")
    challenge = json.loads(raw)
    nonce = bytes.fromhex(challenge["challenge"])
    proof = hmac.new(bytes.fromhex(verifier_hex), nonce, hashlib.sha256).hexdigest()
    status, raw, headers = http(base, "/api/auth/login", "POST",
                                {"challenge": challenge["challenge"], "proof": proof})
    if status != 200:
        raise SystemExit(f"login failed: HTTP {status} {raw[:120]!r}")
    cookie = headers.get("Set-Cookie", "")
    match = re.search(r"([A-Za-z0-9_]+)=([^;]+)", cookie)
    if not match:
        raise SystemExit("login succeeded but no session cookie was returned")
    return f"{match.group(1)}={match.group(2)}"


def get_status(base, cookie):
    status, raw, _ = http(base, "/api/status", cookie=cookie)
    if status != 200:
        raise SystemExit(f"/api/status failed: HTTP {status}")
    return json.loads(raw), raw.decode("utf-8", "replace")


def check_shape(status):
    if status.get("schema_version") != 2:
        record("schema_version == 2", FAIL, str(status.get("schema_version")))
        return
    record("schema_version == 2", PASS)
    snap = status.get("snapshot") or {}
    interval = snap.get("sample_interval_ms") or 0
    age = snap.get("age_ms")
    if isinstance(age, int) and interval:
        stale = bool(snap.get("stale"))
        expected = age > 3 * interval
        record("snapshot.stale matches age", PASS if stale == expected else FAIL,
               f"age={age}ms stale={stale}")
    else:
        record("snapshot.stale matches age", FAIL, f"age={age!r} interval={interval!r}")
    record("device.build_id present", PASS if status.get("device", {}).get("build_id") else FAIL)
    record("device.git_dirty is boolean",
           PASS if isinstance(status.get("device", {}).get("git_dirty"), bool) else FAIL)


def check_memory(status):
    mem = status.get("memory", {})
    psram = mem.get("psram", {})
    physical = psram.get("physical_total_bytes")
    registered = psram.get("heap_registered_bytes")
    if physical == 8 * 1024 * 1024:
        record("psram physical_total_bytes == 8 MiB", PASS)
    else:
        record("psram physical_total_bytes == 8 MiB", FAIL, repr(physical))
    if isinstance(registered, int) and isinstance(physical, int) and 0 < registered < physical:
        outside = psram.get("outside_heap_bytes")
        ok = outside == physical - registered
        record("psram outside_heap_bytes == physical - heap", PASS if ok else FAIL,
               f"{outside} vs {physical - registered}")
    used = psram.get("used_percent")
    record("psram used_percent has 1 decimal",
           PASS if used is None or round(float(used), 1) == float(used) else FAIL, repr(used))
    record("fragmentation marked as estimate",
           PASS if psram.get("fragmentation_estimate") is True else FAIL)


def check_storage(status):
    storage = status.get("storage", {})
    image = storage.get("firmware_image_bytes")
    part = storage.get("app_partition_bytes")
    if isinstance(image, int) and isinstance(part, int) and 0 < image <= part:
        record("firmware_image_bytes within app partition", PASS, f"{image} <= {part}")
    else:
        record("firmware_image_bytes within app partition", FAIL, f"{image!r} / {part!r}")
    ota = storage.get("ota") or {}
    if isinstance(ota.get("free_bytes"), int) and isinstance(ota.get("size_bytes"), int):
        expected = round((ota["size_bytes"] - ota["free_bytes"]) * 100.0 / ota["size_bytes"], 1)
        record("ota.used_percent consistent", PASS if abs(expected - (ota.get("used_percent") or 0)) <= 0.2
               else FAIL, f"{ota.get('used_percent')} vs {expected}")
    else:
        record("ota.used_percent consistent", FAIL, "missing sizes")
    system = storage.get("system_partition") or {}
    if system.get("used_percent") is not None:
        threshold = 80
        expected = "warning" if 80 <= system["used_percent"] < 92 else (
            "critical" if system["used_percent"] >= 92 else "ok")
        record("system partition status matches threshold",
               PASS if system.get("status") == expected else FAIL,
               f"{system.get('used_percent')}% -> {system.get('status')} (expected {expected})")


def check_network(status):
    net = status.get("network", {})
    internet = net.get("internet") or {}
    record("internet.status is not_checked (no active probe)",
           PASS if internet.get("status") == "not_checked" else FAIL, repr(internet.get("status")))
    record("legacy internet_connected is null",
           PASS if net.get("internet_connected") is None else FAIL)
    if net.get("wifi_connected"):
        record("ssid/ip present while connected", PASS if net.get("ssid") and net.get("ip") else FAIL)
    rssi = net.get("rssi_dbm")
    record("rssi is an integer", PASS if rssi is None or isinstance(rssi, int) else FAIL, repr(rssi))


def check_llm(status):
    llm = status.get("llm", {})
    record("provider is an identity, not 'static'",
           PASS if llm.get("provider") not in ("static", None, "") else FAIL, repr(llm.get("provider")))
    record("provider_identity present", PASS if llm.get("provider_identity") else FAIL)
    record("endpoint_provider reported separately",
           PASS if "endpoint_provider" in llm else FAIL)
    stats = llm.get("statistics") or {}
    record("statistics split production/diagnostics",
           PASS if "production" in stats and "diagnostics" in stats else FAIL)
    allowed = {"success", "incomplete", "cancelled", "timeout", "error", "never", "running", "unavailable"}
    record("last_request_status in enum",
           PASS if llm.get("last_request_status") in allowed else FAIL, repr(llm.get("last_request_status")))


def check_services(status):
    services = status.get("services") or []
    if not services:
        record("services array present", FAIL)
        return
    bad = [s.get("name") for s in services
           if not isinstance(s.get("compiled"), bool) or
           not isinstance(s.get("configured"), bool) or
           s.get("state") not in ("running", "idle", "disabled", "error", "unavailable")]
    record("services expose compiled/configured/state",
           PASS if not bad else FAIL, ", ".join(map(str, bad)))


def check_secrets(raw):
    patterns = [
        (r"sk-[A-Za-z0-9_-]{10,}", "api key"),
        (r"Bearer\s+[A-Za-z0-9._-]{10,}", "bearer token"),
        (r"://[^/\s\"']+:[^/\s\"']+@", "url userinfo"),
        (r"[0-9]{8,10}:[A-Za-z0-9_-]{30,}", "telegram bot token"),
    ]
    hits = [label for pattern, label in patterns if re.search(pattern, raw)]
    record("status payload contains no credentials", PASS if not hits else FAIL, ", ".join(hits))


def check_llm_endpoints(base, cookie):
    status, raw, _ = http(base, "/api/llm/test", "POST",
                          {"check": "definitely-not-a-check", "config": {}}, cookie=cookie)
    record("POST /api/llm/test rejects unknown check", PASS if status == 400 else FAIL, f"HTTP {status}")
    status, _, _ = http(base, "/api/llm/test?id=999999", cookie=cookie)
    record("GET /api/llm/test unknown id -> 404", PASS if status == 404 else FAIL, f"HTTP {status}")
    status, _, _ = http(base, "/api/llm/test?id=999999", "DELETE", cookie=cookie)
    record("DELETE /api/llm/test unknown id -> 404", PASS if status == 404 else FAIL, f"HTTP {status}")


def run_llm_test(base, cookie, kind, timeout_s=180):
    config_status, raw, _ = http(base, "/api/config", cookie=cookie)
    config = json.loads(raw) if config_status == 200 else {}
    fields = {k: config[k] for k in (
        "llm_model", "llm_backend_type", "llm_endpoint_provider", "llm_base_url",
        "llm_auth_type", "llm_max_tokens_field", "llm_timeout_ms", "llm_max_tokens",
        "llm_default_image_max_bytes", "llm_supports_tools", "llm_supports_vision",
        "llm_image_remote_url_only", "llm_reasoning_effort") if k in config}
    status, raw, _ = http(base, "/api/llm/test", "POST", {"check": kind, "config": fields}, cookie=cookie)
    if status != 200:
        record(f"llm test '{kind}' start", FAIL, f"HTTP {status} {raw[:100]!r}")
        return None
    job = json.loads(raw)["job_id"]
    deadline = time.time() + timeout_s
    last = None
    while time.time() < deadline:
        status, raw, _ = http(base, f"/api/llm/test?id={job}", cookie=cookie)
        if status != 200:
            record(f"llm test '{kind}' poll", FAIL, f"HTTP {status}")
            return None
        last = json.loads(raw)
        if last.get("status") in ("completed", "cancelled", "timeout", "error"):
            break
        time.sleep(1)
    record(f"llm test '{kind}' terminal status",
           PASS if last and last.get("status") == "completed" else FAIL,
           f"{last.get('status') if last else 'no result'} ok={last.get('ok') if last else None}")
    if last:
        stages = last.get("stages") or []
        record(f"llm test '{kind}' reports stages",
               PASS if stages and all(s.get("status") in ("passed", "failed", "skipped") for s in stages) else FAIL,
               ",".join(f"{s.get('id')}={s.get('status')}" for s in stages))
    return last


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-url", default="http://192.168.8.207")
    parser.add_argument("--verifier", help="32-byte hex verifier from an NVS dump")
    parser.add_argument("--cookie", help="existing session cookie")
    parser.add_argument("--with-llm", action="store_true", help="run the real LLM checks (spends tokens)")
    args = parser.parse_args()
    base = args.base_url.rstrip("/")

    status, _, _ = http(base, "/api/status")
    record("unauthenticated /api/status -> 401", PASS if status == 401 else FAIL, f"HTTP {status}")

    cookie = args.cookie or (login(base, args.verifier) if args.verifier else None)
    if not cookie:
        record("authentication", SKIP, "no --verifier/--cookie")
        return 2
    record("authentication", PASS)

    first, raw_first = get_status(base, cookie)
    check_shape(first)
    check_memory(first)
    check_storage(first)
    check_network(first)
    check_llm(first)
    check_services(first)
    check_secrets(raw_first)

    time.sleep(1.2)
    second, _ = get_status(base, cookie)
    record("boot_id stable across polls", PASS if first.get("boot_id") == second.get("boot_id") else FAIL)
    up1 = (first.get("snapshot") or {}).get("captured_uptime_ms") or 0
    up2 = (second.get("snapshot") or {}).get("captured_uptime_ms") or 0
    record("snapshot uptime monotonic", PASS if up2 >= up1 else FAIL, f"{up1} -> {up2}")

    check_llm_endpoints(base, cookie)

    if args.with_llm:
        before = get_status(base, cookie)[0]["llm"]["statistics"]
        for kind in ("connection", "tools", "vision"):
            run_llm_test(base, cookie, kind)
        after = get_status(base, cookie)[0]["llm"]["statistics"]
        same_prod = before["production"]["success_count"] == after["production"]["success_count"] and \
            before["production"]["all_tokens_total"] == after["production"]["all_tokens_total"]
        record("diagnostics did not touch production statistics", PASS if same_prod else FAIL,
               f"prod {before['production']['success_count']}->{after['production']['success_count']}, "
               f"diag {before['diagnostics']['success_count']}->{after['diagnostics']['success_count']}")

    failed = [name for name, status, _ in results if status == FAIL]
    print()
    print(f"{len(results)} checks, {len(failed)} failed, "
          f"{sum(1 for _, s, _ in results if s == SKIP)} skipped")
    if failed:
        print("failed:", "; ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
