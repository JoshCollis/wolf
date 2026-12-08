#!/usr/bin/python3 -E
"""Consume a fixed marker and start the host application for its Wolf lobby."""

import base64
import json
import os
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

import controllers
import desktop
from config import DOCKER, LIBEXEC, load_profile


def consume_request(source, marker):
    """Unlink the marker relative to pinned directories, never follow symlinks."""
    fd = os.open("/", os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    directories = (*Path(source).parts[1:], *Path(marker).parts[:-1])
    try:
        for component in directories:
            next_fd = os.open(component, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
                              | os.O_CLOEXEC, dir_fd=fd)
            os.close(fd)
            fd = next_fd
        leaf = Path(marker).name
        info = os.stat(leaf, dir_fd=fd, follow_symlinks=False)
        if not stat.S_ISREG(info.st_mode) or info.st_size > 64:
            raise ValueError("invalid request marker")
        # A marker that is swapped after stat still cannot redirect unlink.
        os.unlink(leaf, dir_fd=fd)
    finally:
        os.close(fd)


def command(argv, timeout=15):
    return subprocess.run(argv, check=True, text=True, capture_output=True, timeout=timeout).stdout


def containers():
    ids = command([DOCKER, "ps", "--no-trunc", "-q"]).splitlines()
    if any(not desktop.CONTAINER_ID.fullmatch(cid) for cid in ids):
        raise ValueError("invalid Docker container ID")
    if ids:
        return json.loads(command([DOCKER, "inspect", "--type=container", *ids]))
    return []


def select_container(profile, inspected):
    matches = []
    for container in inspected:
        if not container["State"].get("Running"):
            continue
        env = dict(item.split("=", 1) for item in container["Config"].get("Env") or [] if "=" in item)
        if env.get("HOME") != profile["guest_home"]:
            continue
        if any(mount.get("Type") == "bind" and mount.get("Source") == profile["source"]
               and mount.get("Destination") == profile["guest_home"] and mount.get("RW") is True
               for mount in container.get("Mounts", [])):
            matches.append(container)
    if len(matches) != 1:
        raise ValueError("expected exactly one running container with the exact profile bind")
    selected, = matches
    pid = selected["State"].get("Pid")
    if type(pid) is not int or pid <= 1 or not desktop.CONTAINER_ID.fullmatch(selected["Id"]):
        raise ValueError("invalid Docker runner identity")
    runner = desktop.RUNNER_NAME.fullmatch(selected.get("Name") or "")
    if runner is None:
        raise ValueError("selected Docker runner has no valid lobby identity")
    return selected, runner["lobby"]


def dispatch(name, profile, runtime):
    consume_request(profile["source"], profile["marker"])
    container, lobby = select_container(profile, containers())
    snapshot = desktop.discover(profile, container["Id"], lobby, container["State"]["Pid"])
    handoff = {
        "name": name,
        "profile": {key: profile[key] for key in (
            "uid", "gid", "argv", "kwin_runtime", "plasma_runtime", "pulse_socket",
            "private_directories", "required_directories", "environment"
        ) if key in profile},
        "desktop": snapshot,
    }
    unit = f"wolf-host-launcher-app@{name}.service"
    worker = [str(LIBEXEC / "session.py"), name]
    with tempfile.NamedTemporaryFile(mode="w", dir=runtime, prefix="session-") as env_file:
        encoded = base64.b64encode(json.dumps(handoff).encode()).decode("ascii")
        if len(encoded) > 96 * 1024:
            raise ValueError("launcher handoff is too large")
        env_file.write(f"WOLF_HOST_LAUNCHER_HANDOFF={encoded}\n")
        env_file.flush()
        properties = [
            "Type=exec", "KillMode=control-group", "TimeoutStartSec=8s", "TimeoutStopSec=5s", "Restart=no",
            "NoNewPrivileges=yes", "UMask=0077", f"EnvironmentFile={env_file.name}",
        ]
        argv = ["/usr/bin/systemd-run", "--quiet", "--collect", f"--unit={unit}",
                f"--uid={profile['uid']}", f"--gid={profile['gid']}"]
        if "controller" in profile:
            controllers.launch(container, lobby, profile, unit, argv, properties, worker, command)
        else:
            command([*argv, *(f"--property={item}" for item in properties), "--", *worker])


def main():
    if os.geteuid() != 0 or len(sys.argv) != 2:
        raise ValueError("expected one profile and a root system service")
    name = sys.argv[1]
    profile = load_profile(name)
    runtime = Path(f"/run/wolf-host-launcher/{name}")
    info = runtime.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o077:
        raise ValueError("unsafe dispatcher runtime directory")
    dispatch(name, profile, runtime)


if __name__ == "__main__":
    try:
        main()
    except FileNotFoundError:
        sys.exit("wolf-host-launcher: request marker or host prerequisite is missing")
    except (OSError, ValueError, TypeError, KeyError, IndexError, StopIteration, subprocess.SubprocessError) as error:
        sys.exit(f"wolf-host-launcher: dispatch rejected: {type(error).__name__}"
                 + (f": {error}" if type(error) is ValueError or isinstance(error, controllers.ControllerError) else ""))
