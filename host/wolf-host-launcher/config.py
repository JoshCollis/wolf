"""Root-owned configuration for the Wolf host launcher."""

import json
import os
import re
import stat
from pathlib import Path

CONFIG = Path("/etc/wolf-host-launcher/profiles.json")
PROFILE_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]{0,62}")
DOCKER = "/usr/bin/docker"
SYSTEMCTL = "/usr/bin/systemctl"
LIBEXEC = Path("/usr/local/libexec/wolf-host-launcher")


def absolute(value):
    if (not isinstance(value, str) or not value.startswith("/") or value.startswith("//") or value == "/"
            or str(Path(value)) != value or ".." in Path(value).parts
            or any(ord(char) < 32 for char in value)):
        raise ValueError("expected an absolute, normalized path")
    return value


def load_profile(name, path=CONFIG):
    if not PROFILE_RE.fullmatch(name):
        raise ValueError("invalid profile name")
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd) as config:
        info = os.fstat(config.fileno())
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != 0
                or info.st_mode & 0o022 or info.st_size > 65536):
            raise ValueError("untrusted profile configuration")
        profiles = json.load(config)
    if not isinstance(profiles, dict) or not isinstance(profiles.get(name), dict):
        raise ValueError("unknown launcher profile")
    profile = profiles[name]
    required = ("source", "guest_home", "kwin_runtime", "plasma_runtime", "pulse_socket")
    for key in required:
        absolute(profile.get(key))
    marker = profile.get("marker", "")
    if not isinstance(marker, str) or absolute("/" + marker)[1:] != marker:
        raise ValueError("expected a marker path relative to the profile bind")
    for key in ("uid", "gid"):
        if type(profile.get(key)) is not int or not 0 < profile[key] < 2**32 - 1:
            raise ValueError("launcher requires a non-root UID and GID")
    argv = profile.get("argv")
    if not isinstance(argv, list) or not argv or not all(isinstance(arg, str) and "\0" not in arg for arg in argv):
        raise ValueError("expected a fixed application argv")
    absolute(argv[0])
    for key in ("private_directories", "required_directories"):
        paths = profile.get(key, [])
        if not isinstance(paths, list):
            raise ValueError("expected a list of application directories")
        for directory in paths:
            absolute(directory)
    env = profile.get("environment", {})
    if not isinstance(env, dict) or any(
        not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", key) or not isinstance(value, str) or "\0" in value
        for key, value in env.items()
    ):
        raise ValueError("invalid application environment")
    if "controller" in profile:
        controller = profile["controller"]
        wolf = controller.get("wolf_container") if isinstance(controller, dict) else None
        if not isinstance(wolf, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]*", wolf):
            raise ValueError("invalid Wolf container name")
        absolute(controller.get("socket"))
        absolute(controller.get("wolf_executable"))
        gpu = controller.get("drm_devices", [])
        if not isinstance(gpu, list) or not all(
            isinstance(device, str) and re.fullmatch(r"/dev/dri/(?:card|renderD)[0-9]+", device)
            for device in gpu
        ):
            raise ValueError("invalid controller service DRM devices")
    return profile
