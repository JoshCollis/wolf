#!/usr/bin/env python3
"""Disposable-container HTTP/TLS startup check. No GPU or Docker socket."""
import hashlib
import json
import os
from pathlib import Path
import signal
import ssl
import subprocess
import sys
import tempfile
import time
import urllib.request
import xml.etree.ElementTree as ET


def main():
    wolf, fixture = sys.argv[1:]
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        root.chmod(0o700)
        config = root / "config.toml"
        original = Path(fixture).read_bytes()
        # HTTPS requires a paired client certificate even for serverinfo.
        # Generate a disposable one, never use production pairing material.
        if os.environ.get("WOLF_TEST_CLIENT_CERT"):
            (root / "client.pem").write_bytes(Path(os.environ["WOLF_TEST_CLIENT_CERT"]).read_bytes())
            (root / "client.key").write_bytes(Path(os.environ["WOLF_TEST_CLIENT_KEY"]).read_bytes())
        else:
            subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-noenc",
                            "-subj", "/CN=Wolf-CPU-fixture", "-days", "1",
                            "-keyout", str(root / "client.key"), "-out", str(root / "client.pem")],
                           check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5)
        original = original.replace(b'"A VERY VALID CERTIFICATE"',
                                    json.dumps((root / "client.pem").read_text()).encode())
        config.write_bytes(original)
        (root / "invalid.json").write_text("not a receipt")
        env = dict(os.environ, XDG_RUNTIME_DIR=str(root), HOST_APPS_STATE_FOLDER=str(root),
                   PULSE_SERVER=f"unix:{root}/pulse.sock", WOLF_CFG_FILE=str(config),
                   WOLF_PRIVATE_KEY_FILE=str(root / "key.pem"), WOLF_PRIVATE_CERT_FILE=str(root / "cert.pem"),
                   WOLF_RENDER_NODE="/no/gpu", WOLF_ENCODER_NODE="/no/gpu",
                   WOLF_DOCKER_SOCKET=str(root / "no-docker.sock"),
                   WOLF_INTERNAL_IP="127.0.0.1", WOLF_INTERNAL_MAC="00:00:00:00:00:00",
                   WOLF_LOG_LEVEL="INFO")
        with (root / "pulse.log").open("wb") as log:
            pulse = subprocess.Popen(
                ["pulseaudio", "-n", "--daemonize=no", "--exit-idle-time=-1", "--log-target=stderr",
                 "--load", f"module-native-protocol-unix socket={root}/pulse.sock auth-anonymous=1"],
                stdout=log, stderr=log, env=env)
            try:
                for enabled, receipt in [("FALSE", "missing.json"), ("TRUE", "missing.json"), ("TRUE", "invalid.json")]:
                    env.update(WOLF_SDR_10BIT=enabled, WOLF_SDR10_RECEIPT=str(root / receipt))
                    with (root / "wolf.log").open("wb") as output:
                        child = subprocess.Popen([wolf], stdout=output, stderr=output, env=env)
                        started = time.monotonic()
                        try:
                            while True:
                                if child.poll() is not None:
                                    raise RuntimeError(f"Wolf exited during discovery ({child.returncode})")
                                try:
                                    with urllib.request.urlopen("http://127.0.0.1:47989/serverinfo", timeout=.2) as reply:
                                        xml = ET.fromstring(reply.read())
                                    break
                                except (OSError, ET.ParseError):
                                    if time.monotonic() - started > 5:
                                        raise TimeoutError("Discovery startup exceeded 5s")
                                    time.sleep(.05)
                            assert not int(xml.findtext("ServerCodecModeSupport")) & 0x200
                            context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
                            context.check_hostname = False
                            context.verify_mode = ssl.CERT_NONE
                            context.minimum_version = ssl.TLSVersion.TLSv1_3
                            context.load_cert_chain(root / "client.pem", root / "client.key")
                            with urllib.request.urlopen("https://127.0.0.1:47984/serverinfo",
                                                        context=context, timeout=1) as reply:
                                tls = ET.fromstring(reply.read())
                            assert not int(tls.findtext("ServerCodecModeSupport")) & 0x200
                            assert config.read_bytes() == original
                            assert child.poll() is None
                            print(f"PASS discovery/TLS1.3 SDR10={enabled} receipt={receipt} "
                                  f"startup={time.monotonic()-started:.3f}s config={hashlib.sha256(original).hexdigest()}")
                        finally:
                            child.send_signal(signal.SIGINT)
                            try:
                                child.wait(timeout=5)
                            except subprocess.TimeoutExpired:
                                child.kill()
                                child.wait(timeout=1)
                        assert child.returncode == 0
                        assert "wolf_sdr10_probe_video" not in (root / "wolf.log").read_text()
            except BaseException:
                print((root / "wolf.log").read_text() if (root / "wolf.log").exists() else "", file=sys.stderr)
                print((root / "pulse.log").read_text(), file=sys.stderr)
                raise
            finally:
                pulse.terminate()
                try:
                    pulse.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    pulse.kill()
                    pulse.wait(timeout=1)


if __name__ == "__main__":
    main()
