import array
import base64
import json
import os
import socket
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import controllers
import desktop
import dispatch
import session


CID = "a" * 64
LOBBY = "12345678-9abc-4def-8123-456789abcdef"


class HostLauncherTest(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="wolf-test-")))
        self.runtime = self.root / "host-runtime"
        self.runtime.mkdir()
        self.proc = self.root / "proc"
        self.proc.mkdir()
        self.profile = {
            "source": str(self.root / "guest"), "marker": "requests/start", "guest_home": "/guest",
            "uid": 12345, "gid": 12346, "argv": ["/usr/bin/example-app", "--foreground"],
            "kwin_runtime": "/kwin", "plasma_runtime": "/plasma", "pulse_socket": "/kwin/pulse",
            "environment": {"WAYLAND_DISPLAY": "wayland-99", "HOME": str(self.root / "app")},
        }
        self.marker = Path(self.profile["source"]) / self.profile["marker"]
        self.marker.parent.mkdir(parents=True)
        self.marker.write_text("ignored")
        self.runner = {
            "Id": CID, "Name": f"/Example_{LOBBY}",
            "State": {"Running": True, "Pid": 200, "StartedAt": "2026-01-01T00:00:00Z"},
            "Config": {"Env": ["HOME=/guest"]},
            "Mounts": [{"Source": self.profile["source"], "Destination": "/guest", "Type": "bind", "RW": True}],
        }
        guest_root = self.root / "fs"
        for directory in ("kwin", "plasma", "usr/bin"):
            (guest_root / directory).mkdir(parents=True, exist_ok=True)
        mount_namespace = self.root / "namespace"
        mount_namespace.touch()
        for pid in (200, 201, 202):
            process = self.proc / str(pid)
            (process / "ns").mkdir(parents=True)
            (process / "ns/mnt").symlink_to(mount_namespace)
            (process / "root").symlink_to(guest_root)
            (process / "cgroup").write_text(f"0::/system.slice/docker-{CID}.scope\n")
            (process / "stat").write_text(f"{pid} (test (desktop)) S " + "0 " * 18 + f"{pid}\n")
            (process / "status").write_text("Uid:\t12345\t12345\t12345\t12345\n")
        for pid, role in ((201, "kwin_wayland"), (202, "plasmashell")):
            target = f"/usr/bin/{role}"
            (guest_root / target[1:]).touch()
            (self.proc / str(pid) / "exe").symlink_to(target)
        # /proc/PID/exe is a magic link on Linux. Synthetic symlinks need
        # stat redirected to the fixture root while readlink still reports the executable.
        original_stat = os.stat

        def fake_stat(path, *args, **kwargs):
            if Path(path) in (self.proc / "201/exe", self.proc / "202/exe"):
                return original_stat(guest_root / os.readlink(path)[1:], *args, **kwargs)
            return original_stat(path, *args, **kwargs)

        stack.enter_context(patch.object(os, "stat", side_effect=fake_stat))
        (self.proc / "201/environ").write_bytes(b"WAYLAND_DISPLAY=/kwin/wayland-4\0")
        self.plasma_env = self.proc / "202/environ"
        self.plasma_env.write_bytes(
            f"WAYLAND_DISPLAY=wayland-1\0XDG_RUNTIME_DIR=/plasma\0"
            f"PULSE_SINK=virtual_sink_{LOBBY}\0PULSE_SOURCE=virtual_sink_{LOBBY}.monitor\0".encode()
        )
        for path in ("kwin/wayland-4", "plasma/wayland-1", "kwin/pulse"):
            listener = stack.enter_context(socket.socket(socket.AF_UNIX, socket.SOCK_STREAM))
            listener.bind(str(guest_root / path))
            listener.listen(4)

    def snapshot(self):
        return desktop.discover(self.profile, CID, LOBBY, 200, self.proc)

    def test_dispatch_and_worker_keep_lobby_audio_and_fixed_arguments(self):
        def start(argv):
            self.assertIn("--unit=wolf-host-launcher-app@example.service", argv)
            self.assertIn("--uid=12345", argv)
            self.assertIn("--gid=12346", argv)
            self.assertEqual(argv[-2:], [str(dispatch.LIBEXEC / "session.py"), "example"])
            prefix = "--property=EnvironmentFile="
            path, = [Path(arg[len(prefix):]) for arg in argv if arg.startswith(prefix)]
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
            key, encoded = path.read_text().split("=", 1)
            self.assertEqual(key, "WOLF_HOST_LAUNCHER_HANDOFF")
            handoff = json.loads(base64.b64decode(encoded))
            with (patch.object(session, "revalidate", side_effect=lambda p, d: desktop.revalidate(p, d, self.proc)),
                  patch.object(os, "getuid", return_value=self.profile["uid"]),
                  patch.object(os, "getgid", return_value=self.profile["gid"]),
                  patch.object(os, "execve") as execute):
                session.launch("example", handoff)
            executable, argv, env = execute.call_args.args
            self.assertEqual(executable, self.profile["argv"][0])
            self.assertEqual(argv, self.profile["argv"])
            self.assertEqual(env["WAYLAND_DISPLAY"], "wayland-1")
            self.assertEqual(env["PULSE_SERVER"], f"unix:{self.proc}/202/root/kwin/pulse")
            self.assertEqual(env["PULSE_SINK"], f"virtual_sink_{LOBBY}")
            self.assertEqual(env["PULSE_SOURCE"], f"virtual_sink_{LOBBY}.monitor")

        with (patch.object(dispatch, "containers", return_value=[self.runner]),
              patch.object(desktop, "discover", return_value=self.snapshot()),
              patch.object(dispatch, "command", side_effect=start) as command):
            dispatch.dispatch("example", self.profile, self.runtime)
        command.assert_called_once()
        self.assertFalse(self.marker.exists())
        self.assertEqual(list(self.runtime.iterdir()), [])

    def test_container_must_be_unambiguous_and_have_lobby_id(self):
        with self.assertRaisesRegex(ValueError, "exactly one"):
            dispatch.select_container(self.profile, [self.runner, self.runner])
        self.runner["Name"] += "_extra"
        with self.assertRaisesRegex(ValueError, "lobby identity"):
            dispatch.select_container(self.profile, [self.runner])

    def test_marker_does_not_follow_guest_symlinks(self):
        saved = self.marker.parent.with_name("saved")
        self.marker.parent.rename(saved)
        self.marker.parent.symlink_to(saved, target_is_directory=True)
        with self.assertRaises(OSError):
            dispatch.consume_request(self.profile["source"], self.profile["marker"])
        self.assertTrue((saved / self.marker.name).is_file())

    def test_wrong_audio_lobby_rejected(self):
        self.plasma_env.write_bytes(self.plasma_env.read_bytes().replace(LOBBY.encode(), b"wrong"))
        with self.assertRaisesRegex(ValueError, "PulseAudio route"):
            self.snapshot()

    def test_replaced_socket_rejected(self):
        snapshot = self.snapshot()
        path = self.root / "fs/plasma/wayland-1"
        path.unlink()
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
            listener.bind(str(path))
            listener.listen(1)
            with self.assertRaisesRegex(ValueError, "identity or sockets changed"):
                desktop.revalidate(self.profile, snapshot, self.proc)

    def test_reused_process_id_rejected(self):
        snapshot = self.snapshot()
        identity = self.proc / "202/stat"
        identity.write_text(identity.read_text().replace(" 202\n", " 800\n"))
        with self.assertRaisesRegex(ValueError, "identity or sockets changed"):
            desktop.revalidate(self.profile, snapshot, self.proc)

    def test_controller_failure_does_not_launch_unscoped_worker(self):
        self.profile["controller"] = {}
        with (patch.object(dispatch, "containers", return_value=[self.runner]),
              patch.object(desktop, "discover", return_value=self.snapshot()),
              patch.object(controllers, "launch", side_effect=controllers.ControllerError),
              patch.object(dispatch, "command") as command):
            with self.assertRaises(controllers.ControllerError):
                dispatch.dispatch("example", self.profile, self.runtime)
        command.assert_not_called()
        self.assertEqual(list(self.runtime.iterdir()), [])


class ControllerProtocolTest(unittest.TestCase):
    def test_scoped_launcher_receives_descriptor_pool_and_revocation_watch(self):
        supervisor, watcher = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        with supervisor, watcher, tempfile.TemporaryFile() as backing, ThreadPoolExecutor(1) as pool:
            profile = {"controller": {"drm_devices": ["/dev/dri/renderD129"]},
                       "uid": os.getuid(), "gid": os.getgid()}
            unit = "wolf-host-launcher-app@example.service"
            descriptors = array.array("i", [backing.fileno()] * controllers.POOL_SIZE)
            receiver = None

            def receive_lease(name):
                with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as peer:
                    peer.settimeout(4)
                    peer.connect("\0" + name)
                    for expected, count in ((b"G", controllers.POOL_SIZE), (b"W", 1)):
                        data, control, _, _ = peer.recvmsg(1, socket.CMSG_SPACE(count * descriptors.itemsize))
                        fds = array.array("i")
                        try:
                            fds.frombytes(control[0][2])
                            self.assertEqual(data, expected)
                            self.assertEqual(len(fds), count)
                            if expected == b"W":
                                with socket.socket(fileno=os.dup(fds[0])) as watch:
                                    peer.sendall(b"A")
                                    watch.settimeout(4)
                                    self.assertEqual(watch.recv(1), b"")
                        finally:
                            for fd in fds:
                                os.close(fd)

            def run(argv):
                nonlocal receiver
                if argv[0] == "systemd-run":
                    self.assertIn("--property=DevicePolicy=closed", argv)
                    self.assertIn("--property=BindReadOnlyPaths=/dev/input/event99:/dev/input/event99", argv)
                    allowed = [value for value in argv if value.startswith("--property=DeviceAllow=")]
                    self.assertEqual(allowed, ["--property=DeviceAllow=/dev/dri/renderD129 rw"])
                    receiver = pool.submit(receive_lease, argv[argv.index("--") + 2])
                    return ""
                self.assertEqual(argv, [controllers.SYSTEMCTL, "show", "-p", "MainPID", "--value", unit])
                return str(os.getpid())

            controllers.start(profile, unit, ["systemd-run"], [], ["/example"], "/dev/input/event99",
                              descriptors, watcher, run)
            supervisor.shutdown(socket.SHUT_RDWR)
            receiver.result(timeout=5)

    def test_rejected_offer_closes_received_file_descriptors(self):
        left, right = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        with left, right, tempfile.TemporaryFile() as backing:
            before = len(os.listdir("/proc/self/fd"))
            left.sendmsg([b"WOLFFD1 xbox /dev/input/event99 /devices/example/event99"],
                         [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [backing.fileno()]))])
            with self.assertRaisesRegex(controllers.ControllerError, "incomplete"):
                with controllers.receive(right):
                    self.fail("accepted incomplete offer")
            self.assertEqual(len(os.listdir("/proc/self/fd")), before)

    def test_full_offer_rejects_non_evdev_descriptors(self):
        left, right = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        with left, right, tempfile.TemporaryFile() as backing:
            left.sendmsg([b"WOLFFD1 xbox /dev/input/event99 /devices/example/event99"],
                         [(socket.SOL_SOCKET, socket.SCM_RIGHTS,
                           array.array("i", [backing.fileno()] * controllers.POOL_SIZE))])
            with self.assertRaisesRegex(controllers.ControllerError, "active evdev"):
                with controllers.receive(right):
                    self.fail("accepted descriptors for a regular file")

    def test_relay_rejects_device_path_alias(self):
        relay = Path(controllers.__file__).with_name("relay")
        if not relay.is_file():
            self.skipTest("controller relay was not built")
        result = subprocess.run([relay, "unused", "1", "0", "/dev/input/event99/../event98", "/bin/true"],
                                check=False, capture_output=True, timeout=3)
        self.assertEqual(result.returncode, 2)
