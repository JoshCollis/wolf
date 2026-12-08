"""Pass a Wolf controller lease to one device-restricted host service."""

import array
import json
import os
import re
import secrets
import socket
import stat
import struct
import subprocess
from contextlib import contextmanager
from pathlib import Path

from config import DOCKER, LIBEXEC, SYSTEMCTL
from desktop import CONTAINER_ID, in_container, start_time

POOL_SIZE = 48


class ControllerError(ValueError):
    pass


def credentials(sock):
    size = struct.calcsize("3i")
    return struct.unpack("3i", sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, size))


def verify_wolf(sock, settings, run):
    pid, uid, _ = credentials(sock)
    container, = json.loads(run([DOCKER, "inspect", "--type=container", settings["wolf_container"]]))
    init = container["State"].get("Pid")
    cid = container["Id"]
    if (uid != 0 or pid <= 1 or not container["State"].get("Running")
            or type(init) is not int or init <= 1 or not CONTAINER_ID.fullmatch(cid)):
        raise ControllerError("controller socket peer is not the configured Wolf instance")
    process, root = Path(f"/proc/{pid}"), Path(f"/proc/{init}")
    generation = start_time(process)
    if (not in_container(process, root, cid)
            or (process / "cgroup").read_bytes() != (root / "cgroup").read_bytes()
            or not os.path.samestat((process / "exe").stat(),
                                    (root / "root" / settings["wolf_executable"][1:]).stat())
            or generation != start_time(process)):
        raise ControllerError("controller socket peer process identity mismatch")


@contextmanager
def request(lobby, desktop, settings, run):
    pid, stamp = desktop["State"]["Pid"], desktop["State"].get("StartedAt")
    if not isinstance(stamp, str) or not re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d+)?Z", stamp):
        raise ControllerError("invalid Docker runner generation")
    endpoint = Path(settings["socket"])
    info = endpoint.lstat()
    parent = endpoint.parent.lstat()
    if (not stat.S_ISDIR(parent.st_mode) or parent.st_uid != 0 or parent.st_mode & 0o077
            or not stat.S_ISSOCK(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o077):
        raise ControllerError("unsafe Wolf controller socket")
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as peer:
        peer.settimeout(4)
        peer.connect(str(endpoint))
        verify_wolf(peer, settings, run)
        peer.sendall(f"WOLFFD1 {lobby} {desktop['Id']} {pid} {stamp}".encode("ascii"))
        with receive(peer) as (node, descriptors):
            yield node, descriptors, peer


@contextmanager
def receive(peer):
    descriptors = array.array("i")
    try:
        data, control, flags, _ = peer.recvmsg(512, socket.CMSG_SPACE(POOL_SIZE * descriptors.itemsize),
                                               socket.MSG_CMSG_CLOEXEC)
        for level, kind, value in control:
            if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
                descriptors.frombytes(value[:len(value) - len(value) % descriptors.itemsize])
        if not data:
            raise ControllerError("no offered slot-zero gamepad; connect a controller and request again")
        if flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC) or len(descriptors) != POOL_SIZE or len(control) != 1:
            raise ControllerError("incomplete controller descriptor offer")
        match = re.fullmatch(
            rb"WOLFFD1 (?:xbox|dualsense|switch) (/dev/input/(event[0-9]+))"
            rb" (/devices/[A-Za-z0-9_./:-]+/\2)", data
        )
        if not match:
            raise ControllerError("invalid controller descriptor metadata")
        node, _, syspath = (value.decode("ascii") for value in match.groups())
        if ".." in Path(syspath).parts:
            raise ControllerError("invalid controller sysfs path")
        common = os.fstat(descriptors[0])
        if (not stat.S_ISCHR(common.st_mode) or os.major(common.st_rdev) != 13
                or (Path("/sys/dev/char") / f"13:{os.minor(common.st_rdev)}").resolve(strict=True)
                != Path("/sys" + syspath)):
            raise ControllerError("controller descriptors do not match an active evdev attachment")
        for fd in descriptors:
            info = os.fstat(fd)
            if not os.path.samestat(info, common) or info.st_rdev != common.st_rdev:
                raise ControllerError("controller offer includes more than one device")
        yield node, descriptors
    finally:
        for fd in descriptors:
            os.close(fd)


def launch(desktop, lobby, profile, unit, argv, properties, worker, run):
    settings = profile["controller"]
    with request(lobby, desktop, settings, run) as (node, descriptors, watcher):
        start(profile, unit, argv, properties, worker, node, descriptors, watcher, run)


def start(profile, unit, argv, properties, worker, node, descriptors, watcher, run):
    # The seccomp filter only substitutes pinned FDs. The device policy independently
    # denies real opens, including pathname aliases and uninspected syscalls.
    properties = [
        *properties, "DevicePolicy=closed", "TemporaryFileSystem=/dev/input:ro,nosuid,noexec",
        f"BindReadOnlyPaths={node}:{node}",
        *(f"DeviceAllow={device} rw" for device in profile["controller"].get("drm_devices", [])),
    ]
    name = "wolf-host-fd-" + secrets.token_hex(16)
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener:
        listener.bind("\0" + name)
        listener.listen(1)
        listener.settimeout(5)
        run([*argv, *(f"--property={item}" for item in properties), "--", str(LIBEXEC / "relay"),
             name, str(os.getpid()), str(os.geteuid()), node, *worker])
        try:
            expected = int(run([SYSTEMCTL, "show", "-p", "MainPID", "--value", unit]).strip())
            connection, _ = listener.accept()
            with connection:
                connection.settimeout(4)
                if expected <= 1 or credentials(connection) != (expected, profile["uid"], profile["gid"]):
                    raise ControllerError("controller receiver is not the exact scoped launcher")
                for tag, fds in ((b"G", descriptors), (b"W", array.array("i", [watcher.fileno()]))):
                    if connection.sendmsg([tag], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, fds)]) != 1:
                        raise ControllerError("failed to hand off controller lease")
                if connection.recv(2) != b"A":
                    raise ControllerError("scoped launcher did not arm its descriptor filter")
        except (OSError, ValueError, subprocess.SubprocessError):
            run([SYSTEMCTL, "stop", unit])
            raise
