#!/usr/bin/python3 -E
"""Unprivileged foreground application worker."""

import base64
import json
import os
import stat
import sys
from pathlib import Path

from desktop import revalidate


def launch(name, handoff):
    profile = handoff["profile"]
    if (handoff["name"] != name or os.getuid() == 0
            or os.getuid() != profile["uid"] or os.getgid() != profile["gid"]):
        raise ValueError("invalid profile or worker identity")
    environment = revalidate(profile, handoff["desktop"])
    for path in profile.get("required_directories", []):
        info = Path(path).lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid():
            raise ValueError("required application directory is not owned by the worker")
    for path in profile.get("private_directories", []):
        directory = Path(path)
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
        try:
            if os.fstat(fd).st_uid != os.getuid():
                raise ValueError("application directory is not owned by the worker")
            os.fchmod(fd, 0o700)
        finally:
            os.close(fd)
    env = {**os.environ, **profile.get("environment", {}), **environment}
    env.pop("WOLF_HOST_LAUNCHER_HANDOFF", None)
    argv = profile["argv"]
    os.execve(argv[0], argv, env)


if __name__ == "__main__":
    try:
        if len(sys.argv) != 2:
            raise ValueError("expected one launcher profile")
        snapshot = base64.b64decode(os.environ.pop("WOLF_HOST_LAUNCHER_HANDOFF"), validate=True)
        launch(sys.argv[1], json.loads(snapshot))
    except (OSError, ValueError, TypeError, KeyError, IndexError, StopIteration) as error:
        sys.exit(f"wolf-host-launcher: session rejected: {type(error).__name__}"
                 + (f": {error}" if type(error) is ValueError else ""))
