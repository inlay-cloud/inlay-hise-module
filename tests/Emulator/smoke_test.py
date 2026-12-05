#!/usr/bin/env python3
"""Exercise a native HISE Unlocker emulator using an isolated loopback backend."""

import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import parse_qs, urlsplit
from urllib.request import ProxyHandler, build_opener
from uuid import uuid4


PRODUCT = "01ARZ3NDEKTSV4RRFFQ69G5FAV"
DEVICE = "emulator-device"
WRONG_DEVICE = "other-emulator-device"
USER = "emulator@example.test"
METHODS = {
    "startup", "startActivation", "retryUnlocking", "logout", "isLocked",
    "getCurrentUser", "getAppUpdate", "skipCurrentAppUpdateVersion",
}
CONTINUE_PATH = "/appweb/auth/continue"
START_PATH = "/app/auth/start"
COMPLETE_PATH = "/app/auth/complete"
ACCESS_PATH = "/app/auth/access"
SHUTDOWN_TIMEOUT = 5  # Matches the Go emulator runner's default.
STATE_FILES = {
    "id-token", "access-token", "sync-lock.json", "activation-event.json",
    "update.json", "skipped-update.json",
}


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def wait_for(predicate, description, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(0.025)
    raise AssertionError(f"Timed out waiting for {description}")


def atomic_json(path, value):
    pending = path.with_suffix(".tmp")
    with pending.open("w", encoding="utf-8") as file:
        json.dump(value, file)
        file.flush()
        os.fsync(file.fileno())
    pending.replace(path)


def hise_hash(value):
    checksum = 0
    for character in value:
        checksum = (101 * checksum + ord(character)) % (1 << 64)
    if checksum >= 1 << 63:
        checksum -= 1 << 64
    return str(checksum)


class Signer:
    def __init__(self):
        # Keep the new RSA private key in memory. OpenSSL also ships with macOS.
        try:
            private = subprocess.run(
                ["openssl", "genrsa", "2048"], check=True, capture_output=True, timeout=15,
            ).stdout
            description = subprocess.run(
                ["openssl", "rsa", "-text", "-noout"], input=private,
                check=True, capture_output=True, timeout=5,
            ).stdout.decode("ascii")
        except (OSError, subprocess.SubprocessError):
            raise AssertionError("Could not generate an ephemeral RSA key with OpenSSL") from None

        def read_hex(field):
            match = re.search(rf"^{field}:\s*\n((?: +[0-9a-f:]+\n)+)", description, re.M)
            require(match is not None, f"Could not read the RSA {field}")
            return int(re.sub(r"[:\s]", "", match[1]), 16)

        self.modulus = read_hex("modulus")
        self.private_exponent = read_hex("privateExponent")
        exponent = re.search(r"^publicExponent: (\d+)", description, re.M)
        require(exponent is not None, "Could not read the RSA public exponent")
        self.public_key = f"{int(exponent[1]):x},{self.modulus:x}"

    def access_token(self, *, age, refresh_days):
        now = int(time.time())
        payload = json.dumps({
            "p": PRODUCT[20:], "d": DEVICE, "e": now + 86400,
            "i": now - age, "u": USER, "r": refresh_days,
        }, separators=(",", ":"))

        # The backend uses little-endian RSA on the compact claims and on
        # their signed 64-bit JUCE hash string.
        def sign(text):
            plaintext = int.from_bytes(text.encode("ascii"), "little")
            require(plaintext < self.modulus, "The fixture payload exceeds one RSA block")
            return f"{pow(plaintext, self.private_exponent, self.modulus):x}"

        return f"{sign(payload)}.{sign(hise_hash(payload))}"


class Fixture:
    def __init__(self):
        self.signer = Signer()
        self.id_token = f"fixture-id-{uuid4().hex}"
        self.activation_token = f"fixture-activation-{uuid4().hex}"
        self.secret = f"fixture-error-{uuid4().hex}"
        self.auth_header = f"fixture-bearer-{uuid4().hex}"
        self.fresh = self.signer.access_token(age=10, refresh_days=-1)
        self.stale = self.signer.access_token(age=172800, refresh_days=1)
        self.renewed = self.signer.access_token(age=5, refresh_days=-1)
        self.public_update = {
            "version": "2.0.0", "url": "https://downloads.example.test/emulator?channel=stable",
        }
        self.start_mode = "allow"
        self.access_mode = "deny"
        self.requests = []
        self.requests_lock = threading.Lock()
        self.release_start = threading.Event()
        self.continued = threading.Event()

    def records(self, path):
        with self.requests_lock:
            return [body for route, body in self.requests if route == path]

    def respond(self, method, path, body, query):
        with self.requests_lock:
            self.requests.append((path, body))
        error = {"message": self.secret, "accessToken": self.fresh, "idToken": self.id_token}
        if method == "POST" and path == START_PATH:
            if self.start_mode == "hold":
                self.release_start.wait(20)
            if self.start_mode == "deny":
                return 403, error
            return 200, {"activationToken": self.activation_token}
        if method == "GET" and path == CONTINUE_PATH:
            if query.get("activationToken") == [self.activation_token]:
                self.continued.set()
                return 200, {}
            return 400, {}
        if method == "POST" and path == COMPLETE_PATH:
            if not self.continued.is_set():
                return 202, {}
            if body.get("activationToken") == self.activation_token and body.get("deviceId") == DEVICE:
                return 200, {"accessToken": self.fresh, "idToken": self.id_token}
            return 403, error
        if method == "POST" and path == ACCESS_PATH:
            if body.get("deviceId") != DEVICE:
                return 403, error
            if self.access_mode == "renew" and body.get("idToken") == self.id_token:
                return 200, {
                    "accessToken": self.renewed, "idToken": self.id_token,
                    "appUpdate": {
                        "version": self.public_update["version"],
                        "url": self.public_update["url"] + f"&accessToken={self.fresh}",
                    },
                }
            return 500, error
        return 404, {}

    @contextmanager
    def serve(self):
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, _format, *_args):
                pass

            def handle_request(self):
                parts = urlsplit(self.path)
                try:
                    body = {}
                    if self.command == "POST":
                        size = int(self.headers.get("Content-Length", "0"))
                        body = json.loads(self.rfile.read(size))
                    status, payload = fixture.respond(self.command, parts.path, body, parse_qs(parts.query))
                except (ValueError, AttributeError):
                    status, payload = 400, {}
                encoded = json.dumps(payload).encode("utf-8")
                try:
                    self.send_response(status)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(encoded)))
                    if status >= 400:
                        self.send_header("Authorization", f"Bearer {fixture.auth_header}")
                    self.end_headers()
                    self.wfile.write(encoded)
                except OSError:
                    # In-flight shutdown can close the socket before the reply.
                    pass

            do_GET = handle_request
            do_POST = handle_request

        try:
            server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        except PermissionError:
            raise AssertionError("This environment denied binding the loopback HTTP fixture") from None
        with server:
            self.url = f"http://127.0.0.1:{server.server_port}"
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                yield
            finally:
                self.release_start.set()
                server.shutdown()
                thread.join()

    def check_diagnostics(self, root):
        for path in root.rglob("*"):
            if not path.is_file() or "module-state" in path.relative_to(root).parts:
                continue
            data = path.read_bytes()
            # Browser continuation is the sole event allowed to carry the
            # activation credential. The exception applies only to its URL.
            if path.parent.name == "events":
                try:
                    envelope = json.loads(data)
                    if envelope.get("type") == "browser_open_requested":
                        url = envelope["payload"]["url"]
                        envelope["payload"]["url"] = url.replace(
                            f"activationToken={self.activation_token}", "activationToken=[fixture]", 1,
                        )
                        data = json.dumps(envelope).encode()
                except (ValueError, AttributeError, KeyError, TypeError):
                    pass
            secrets = (
                ("identity token", self.id_token), ("access token", self.fresh),
                ("stale access token", self.stale), ("renewed access token", self.renewed),
                ("activation token", self.activation_token), ("server message", self.secret),
                ("authorization header", self.auth_header),
                ("private key", f"{self.signer.private_exponent:x}"),
            )
            for label, secret in secrets:
                # Check both encrypted pieces of an access token independently.
                for piece in secret.split("."):
                    require(piece.encode() not in data, f"Diagnostic leak ({label}) outside module-state")


class Run:
    def __init__(self, path, binary, fixture, *, device=DEVICE, valid=True, persisted=None):
        self.path = path
        self.binary = binary
        self.storage = path / "module-state"
        self.run_id = str(uuid4())
        self.sequence = 0
        self.launches = 0
        for directory in ("commands", "events", "state", "module-state"):
            (path / directory).mkdir(parents=True)
        if persisted:
            shutil.copytree(persisted, self.storage, dirs_exist_ok=True)
        atomic_json(path / "config.json", {
            "protocolVersion": 1 if valid else 2, "runId": self.run_id, "module": "hise",
            "unlocker": {
                "apiUrl": fixture.url, "productId": PRODUCT, "publicKey": fixture.signer.public_key,
                "storageDir": str(self.storage), "deviceIDToUse": device,
            },
        })

    def events(self, kind, after=0):
        matches = []
        for path in sorted((self.path / "events").glob("*.json")):
            event = json.loads(path.read_text(encoding="utf-8"))
            require(event["eventId"] == int(path.stem), "Event filename does not match its event ID")
            require(event["runId"] == self.run_id, "Event carries the wrong run ID")
            require(event["protocolVersion"] == 1, "Event carries the wrong protocol version")
            if event["type"] == kind and event["eventId"] > after:
                matches.append(event)
        return matches

    @contextmanager
    def launch(self):
        self.launches += 1
        with (self.path / f"process-{self.launches}.log").open("xb") as log:
            self.process = subprocess.Popen(
                [str(self.binary), "--run-dir", str(self.path)], stdout=log, stderr=subprocess.STDOUT,
            )
            try:
                yield
            finally:
                if self.process.poll() is None:
                    self.process.send_signal(signal.SIGINT)
                    try:
                        self.process.wait(timeout=SHUTDOWN_TIMEOUT)
                    except subprocess.TimeoutExpired:
                        self.process.kill()
                        self.process.wait(timeout=5)

    def wait_event(self, kind, after=0, **fields):
        def match():
            for event in self.events(kind, after):
                if all(event["payload"].get(key) == value for key, value in fields.items()):
                    return event
            require(self.process.poll() is None, f"Emulator exited before {kind}; code {self.process.returncode}")
            return None

        return wait_for(match, kind)

    def ready(self, after=0):
        event = self.wait_event("ready", after)
        payload = event["payload"]
        require(payload.get("module") == "hise", "Ready reported the wrong module")
        require(payload.get("protocolVersion") == 1, "Ready reported the wrong protocol version")
        require(payload.get("pid") == self.process.pid, "Ready PID does not match the launched native process")
        require(re.fullmatch(r"HISE-\d+\.\d+\.\d+", payload.get("moduleVersion", "")), "Invalid HISE module version")
        methods = payload.get("supportedPublicMethods", [])
        require(len(methods) == len(METHODS) and set(methods) == METHODS, "Ready advertised unexpected methods")
        return event["eventId"]

    def call(self, method, output=None):
        self.sequence += 1
        command_id = str(uuid4())
        atomic_json(self.path / "commands" / f"{self.sequence:012d}.json", {
            "protocolVersion": 1, "runId": self.run_id, "commandId": command_id,
            "sequence": self.sequence, "target": "unlocker", "method": method,
            "arguments": {}, "issuedAt": datetime.now(timezone.utc).isoformat().replace("+00:00", "Z"),
        })

        def completion():
            events = [event for event in self.events("command_completed") if event.get("commandId") == command_id]
            require(len(events) <= 1, f"Duplicate completion for {method}")
            require(events or self.process.poll() is None, f"Emulator exited during {method}")
            return events

        event = wait_for(completion, f"completion of {method}")[0]
        require(event["payload"].get("outcome") == "completed", f"{method} could not complete")
        require(event["payload"].get("output") == ({} if output is None else output), f"Wrong output from {method}")
        return event

    def stop(self, sig=signal.SIGINT):
        reason = "interrupted" if sig == signal.SIGINT else "terminated"
        previous_events = self.events("stopped")
        self.process.send_signal(sig)
        try:
            code = self.process.wait(timeout=SHUTDOWN_TIMEOUT)
        except subprocess.TimeoutExpired:
            raise AssertionError(f"{sig.name} did not stop within {SHUTDOWN_TIMEOUT} seconds") from None
        require(code == 0, f"{sig.name} did not exit cleanly")
        stopped = self.events("stopped")
        require(len(stopped) == len(previous_events) + 1, f"{sig.name} did not emit exactly one stopped event")
        require(stopped[-1]["payload"].get("reason") == reason, f"{sig.name} reported a wrong stop reason")
        return stopped[-1]["eventId"]

    def token_is(self, name, token):
        path = self.storage / name
        return path.is_file() and path.read_text(encoding="utf-8") == token


def test_cli(root, binary, fixture):
    with (root / "invalid-cli.log").open("xb") as log:
        proc = subprocess.run([str(binary), "--run-dir", "relative"], cwd=root,
                              stdout=log, stderr=subprocess.STDOUT, timeout=10)
    require(proc.returncode == 2, "A relative --run-dir did not exit with code 2")
    run = Run(root / "bad-config", binary, fixture, valid=False)
    with run.launch():
        require(run.process.wait(timeout=10) == 1, "An invalid config did not exit with code 1")
        fatal = run.events("fatal")
        require(len(fatal) == 1 and fatal[0]["payload"].get("code") == "invalid_configuration",
                "Invalid config did not emit a single configuration fatal event")
        require(not run.events("ready"), "Invalid config emitted ready")


def test_activation(root, binary, fixture):
    run = Run(root / "activation", binary, fixture)
    with run.launch():
        run.ready()
        run.wait_event("unlocker_changed", status="activation_required", locked=True, currentUser="", appUpdate=None)
        run.call("isLocked", {"locked": True})
        run.call("getCurrentUser", {"currentUser": ""})
        run.call("getAppUpdate", {"appUpdate": None})
        started = run.call("startActivation")
        browser = run.wait_event("browser_open_requested")
        require(browser.get("commandId") == started["commandId"],
                "Browser event lost the command ID of the asynchronous activation")
        require(browser["payload"].get("requestId"), "Browser event has no request ID")
        requests = fixture.records(START_PATH)
        require(len(requests) == 1, "Activation did not issue exactly one start request")
        require(requests[0].get("deviceId") == DEVICE, "Activation requested the wrong device")
        require(requests[0].get("productId") == PRODUCT, "Activation requested the wrong product")
        require(not fixture.records(CONTINUE_PATH), "The emulator made the browser continuation request")

        url = browser["payload"].get("url", "")
        address = urlsplit(url)
        origin = urlsplit(fixture.url)
        require((address.scheme, address.netloc, address.path) == (origin.scheme, origin.netloc, CONTINUE_PATH),
                "Browser event did not target the fixture's continuation endpoint")
        require(parse_qs(address.query).get("activationToken") == [fixture.activation_token],
                "Browser event did not preserve the activation credential")
        with build_opener(ProxyHandler({})).open(url, timeout=5) as response:
            require(response.status == 200, "Fixture rejected browser continuation")
        run.wait_event("unlocker_changed", status="unlocked", locked=False, currentUser=USER, appUpdate=None)
        run.call("isLocked", {"locked": False})
        run.call("getCurrentUser", {"currentUser": USER})
        require(run.token_is("id-token", fixture.id_token), "Activation did not persist the identity token")
        require(run.token_is("access-token", fixture.fresh), "Activation did not persist the signed access token")
        require((run.storage / "activation-event.json").is_file(), "Activation event was not stored in module-state")
        last_event = run.stop()

    # Leave successfully processed commands on disk and restart the same run.
    starts = len(fixture.records(START_PATH))
    completions = run.events("command_completed")
    with run.launch():
        run.ready(after=last_event)
        run.wait_event("unlocker_changed", after=last_event, status="unlocked", locked=False, currentUser=USER)
        run.call("isLocked", {"locked": False})
        run.stop(signal.SIGTERM)
    require(len(fixture.records(START_PATH)) == starts, "Restart invoked an already processed activation")
    require(len(run.events("command_completed")) == len(completions) + 1, "Restart republished a processed command")
    require(not run.events("browser_open_requested", after=last_event), "Same-device restart requested a browser")
    return run.storage


def test_wrong_device(root, binary, fixture, persisted):
    run = Run(root / "wrong-device", binary, fixture, device=WRONG_DEVICE, persisted=persisted)
    with run.launch():
        run.ready()
        run.wait_event("unlocker_changed", status="unlocking", locked=True)
        run.wait_event("unlocker_error", scope="unlock", code="unlock_failed")
        run.call("isLocked", {"locked": True})
        requests = fixture.records(ACCESS_PATH)
        require(requests[-1].get("deviceId") == WRONG_DEVICE, "Access request used the original device")
        require(requests[-1].get("idToken") == fixture.id_token, "Access request did not use the persisted identity")
        require(all(
            event["payload"].get("locked") is True for event in run.events("unlocker_changed")
        ), "A signed token unlocked a different device")
        require((run.storage / "sync-lock.json").is_file(), "Unlock sync lock was not stored in module-state")
        run.stop()


def test_refresh(root, binary, fixture, persisted):
    run = Run(root / "refresh-error", binary, fixture, persisted=persisted)
    (run.storage / "access-token").write_text(fixture.stale, encoding="utf-8")
    with run.launch():
        run.ready()
        run.wait_event("unlocker_changed", status="unlocked", locked=False)
        run.wait_event("unlocker_error", scope="refresh", code="refresh_failed")
        require(run.token_is("access-token", fixture.stale), "Failed refresh overwrote the current valid token")
        run.call("isLocked", {"locked": False})
        run.stop()

    fixture.access_mode = "renew"
    run = Run(root / "refresh-success", binary, fixture, persisted=run.storage)
    before = len(fixture.records(ACCESS_PATH))
    with run.launch():
        run.ready()
        initial = run.wait_event("unlocker_changed", status="unlocked", locked=False, appUpdate=None)
        run.wait_event("unlocker_changed", after=initial["eventId"], status="unlocked",
                       locked=False, currentUser=USER, appUpdate=fixture.public_update)
        wait_for(lambda: run.token_is("access-token", fixture.renewed), "renewed token on disk")
        requests = fixture.records(ACCESS_PATH)[before:]
        require(len(requests) == 1 and requests[0].get("deviceId") == DEVICE,
                "Stale access token did not produce one normal access request")
        require(run.token_is("id-token", fixture.id_token), "Successful refresh lost the identity token")
        run.call("getAppUpdate", {"appUpdate": fixture.public_update})
        run.call("isLocked", {"locked": False})
        run.stop()


def test_activation_error_and_interrupt(root, binary, fixture):
    fixture.start_mode = "deny"
    run = Run(root / "activation-error-and-interrupt", binary, fixture)
    with run.launch():
        run.ready()
        run.wait_event("unlocker_changed", status="activation_required", locked=True)
        run.call("startup")
        run.call("skipCurrentAppUpdateVersion")
        run.call("retryUnlocking")
        run.call("logout")
        run.call("startActivation")
        run.wait_event("unlocker_error", scope="activation", code="activation_failed")
        require(not run.events("browser_open_requested"), "Rejected activation requested a browser")

        fixture.start_mode = "hold"
        before = len(fixture.records(START_PATH))
        run.call("startActivation")
        wait_for(lambda: len(fixture.records(START_PATH)) > before, "in-flight activation HTTP request")
        run.stop()
        require(not run.events("browser_open_requested"), "Interrupted activation requested a browser")
        require((run.path / "config.json").is_file() and all(
            (run.path / name).is_dir() for name in ("commands", "events", "state", "module-state")
        ), "Signal shutdown removed runner-owned state")


def app_data_state():
    if sys.platform == "darwin":
        bases = (Path.home() / "Library/Application Support", Path("/Library/Application Support"))
    elif sys.platform == "win32":
        bases = (Path(os.environ["APPDATA"]), Path(os.environ["PROGRAMDATA"]))
    else:
        bases = (Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")),)
    state = {}
    for base in bases:
        directory = base / "Inlay Emulator Tests/InlayHiseEmulator/.inlay"
        for name in STATE_FILES:
            path = directory / name
            if path.is_file():
                status = path.stat()
                state[path] = (status.st_mtime_ns, status.st_size)
    return state


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    binary = parser.parse_args().binary.resolve()
    root = Path(tempfile.mkdtemp(prefix="inlay-hise-smoke-")).resolve()
    try:
        require(binary.is_file() and os.access(binary, os.X_OK), "An executable emulator binary is required")
        # HISE TestProject control vector for the backend signed hash.
        require(hise_hash('{"p":"prod_123","d":"dev_456","e":1712345678,"i":1712341234}') ==
                "-2888271669555255183", "HISE hash fixture disagrees with the control vector")
        initial_app_data = app_data_state()
        fixture = Fixture()
        with fixture.serve():
            test_cli(root, binary, fixture)
            persisted = test_activation(root, binary, fixture)
            test_wrong_device(root, binary, fixture, persisted)
            test_refresh(root, binary, fixture, persisted)
            test_activation_error_and_interrupt(root, binary, fixture)
        fixture.check_diagnostics(root)
        for path in root.rglob("*"):
            if path.name in STATE_FILES:
                require(path.parent.name == "module-state", "Module state escaped its configured storage directory")
        require(app_data_state() == initial_app_data, "The emulator wrote Unlocker state into HISE AppData")
    except (AssertionError, OSError, ValueError, KeyError, IndexError, TypeError,
            AttributeError, subprocess.SubprocessError) as error:
        # Keep raw JSON and process logs in the private run directory.
        detail = str(error) if isinstance(error, AssertionError) else type(error).__name__
        print(f"FAIL: {detail}", file=sys.stderr)
        print(f"Preserved smoke-test files: {root}", file=sys.stderr)
        return 1
    shutil.rmtree(root)
    print("PASS: HISE emulator process smoke tests")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
