"""Discover and revalidate the nested Plasma desktop and its lobby audio."""

import os
import re
import socket
import stat
from pathlib import Path

PROC_ROOT = Path("/proc")
CONTAINER_ID = re.compile(r"[0-9a-f]{64}")
LOBBY_PATTERN = r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}"
RUNNER_NAME = re.compile(rf"/[A-Za-z0-9][A-Za-z0-9_.-]*_(?P<lobby>{LOBBY_PATTERN})")
WAYLAND_NAME = re.compile(r"wayland-[0-9]+")


def in_container(process, container, cid):
    components = {
        part
        for line in (process / "cgroup").read_text().splitlines()
        for part in line.split(":", 2)[-1].split("/")
    }
    return bool({cid, f"docker-{cid}.scope"} & components) and os.path.samestat(
        (process / "ns/mnt").stat(), (container / "ns/mnt").stat()
    )


def start_time(process):
    # comm can contain spaces and parentheses; field 22 follows the last ')'.
    return (process / "stat").read_text().rsplit(")", 1)[1].split()[19]


def read_process(process, container, cid, uid, role):
    status = (process / "status").read_text()
    uids = next(line for line in status.splitlines() if line.startswith("Uid:"))
    if int(uids.split()[1]) != uid or int(uids.split()[2]) != uid:
        raise ValueError("desktop process UID mismatch")
    generation = start_time(process)
    executable = os.readlink(process / "exe")
    if executable not in (f"/usr/bin/{role}", f"/usr/libexec/{role}"):
        raise ValueError("desktop executable mismatch")
    if (not in_container(process, container, cid)
            or not os.path.samestat((process / "exe").stat(), (container / "root" / executable[1:]).stat())):
        raise ValueError("desktop process does not belong to the selected container")
    env = dict(item.split(b"=", 1) for item in (process / "environ").read_bytes().split(b"\0") if b"=" in item)
    if generation != start_time(process):
        raise ValueError("desktop process changed during inspection")
    return {"pid": int(process.name), "start": generation, "executable": executable}, env


def socket_identity(path):
    info = path.stat()
    if not stat.S_ISSOCK(info.st_mode):
        raise ValueError("expected a Unix socket")
    return [info.st_dev, info.st_ino]


def inspect_desktop(profile, cid, lobby, container, kwin, plasma):
    if not CONTAINER_ID.fullmatch(cid) or not re.fullmatch(LOBBY_PATTERN, lobby):
        raise ValueError("invalid lobby or runner ID")
    generation = start_time(container)
    kwin_info, kwin_env = read_process(kwin, container, cid, profile["uid"], "kwin_wayland")
    plasma_info, plasma_env = read_process(plasma, container, cid, profile["uid"], "plasmashell")
    parent_display = kwin_env.get(b"WAYLAND_DISPLAY", b"").decode("ascii")
    display = plasma_env.get(b"WAYLAND_DISPLAY", b"").decode("ascii")
    runtime = profile["plasma_runtime"]
    if (str(Path(parent_display).parent) != profile["kwin_runtime"]
            or not WAYLAND_NAME.fullmatch(Path(parent_display).name)
            or not WAYLAND_NAME.fullmatch(display)
            or plasma_env.get(b"XDG_RUNTIME_DIR") != os.fsencode(runtime)):
        raise ValueError("unexpected nested Wayland display")
    sink = f"virtual_sink_{lobby}"
    source = f"{sink}.monitor"
    if plasma_env.get(b"PULSE_SINK") != sink.encode() or plasma_env.get(b"PULSE_SOURCE") != source.encode():
        raise ValueError("Plasma PulseAudio route does not match the selected lobby")
    child_runtime = plasma / "root" / runtime[1:]
    pulse_socket = plasma / "root" / profile["pulse_socket"][1:]
    sockets = (kwin / "root" / parent_display[1:], child_runtime / display, pulse_socket)
    identities = [[str(path), socket_identity(path)] for path in sockets]
    if generation != start_time(container):
        raise ValueError("container init changed during inspection")
    return {
        "container": {"pid": int(container.name), "start": generation, "id": cid},
        "lobby": lobby,
        "kwin": kwin_info,
        "plasma": plasma_info,
        "sockets": identities,
        "environment": {
            "WAYLAND_DISPLAY": display,
            "XDG_RUNTIME_DIR": str(child_runtime),
            "PULSE_SERVER": f"unix:{pulse_socket}",
            "PULSE_SINK": sink,
            "PULSE_SOURCE": source,
        },
    }


def discover(profile, cid, lobby, pid, proc=PROC_ROOT):
    container = proc / str(pid)
    generation = start_time(container)
    matches = {"kwin_wayland": [], "plasmashell": []}
    for process in proc.iterdir():
        if not process.name.isdecimal():
            continue
        try:
            role = Path(os.readlink(process / "exe")).name
            if role in matches:
                info, _ = read_process(process, container, cid, profile["uid"], role)
                matches[role].append((process, info))
        except (OSError, ValueError, IndexError, StopIteration):
            continue
    if any(len(group) != 1 for group in matches.values()):
        raise ValueError("expected exactly one KWin and plasmashell in the selected runner")
    (kwin, kwin_info), = matches["kwin_wayland"]
    (plasma, plasma_info), = matches["plasmashell"]
    result = inspect_desktop(profile, cid, lobby, container, kwin, plasma)
    if result["kwin"] != kwin_info or result["plasma"] != plasma_info or result["container"]["start"] != generation:
        raise ValueError("desktop changed during discovery")
    return result


def revalidate(profile, expected, proc=PROC_ROOT):
    container = expected["container"]
    pids = (container["pid"], expected["kwin"]["pid"], expected["plasma"]["pid"])
    if not all(type(pid) is int and pid > 1 for pid in pids):
        raise ValueError("invalid desktop PID")
    actual = inspect_desktop(profile, container["id"], expected["lobby"],
                             *(proc / str(pid) for pid in pids))
    if actual != expected:
        raise ValueError("desktop identity or sockets changed after dispatch")
    for path, identity in actual["sockets"]:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            peer.settimeout(1)
            peer.connect(path)
        if socket_identity(Path(path)) != identity:
            raise ValueError("socket changed during validation")
    return actual["environment"]
