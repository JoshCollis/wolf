# Wolf host launcher

An optional Linux host package for launching an application process on the host
from a Wolf-managed Docker desktop running nested KDE Plasma. A fixed request
marker selects a configured profile; the dispatcher matches one running Wolf
lobby, and the unprivileged application uses that lobby's child Wayland socket
and PulseAudio sink and monitor. An opted-in profile can also use Wolf's
`WOLFFD1` controller descriptor exporter.

The host runs the systemd units, dispatcher, desktop checks, application and
controller relay. The Wolf image supplies the lobby and optional descriptor
exporter. The guest desktop only creates the request marker.

## Install

Requires Linux, systemd (including `systemd-run --collect` and `Type=exec`),
rootful local Docker, and Python 3.10 or newer. The optional native x86-64
controller relay additionally needs a C compiler and Linux 5.14 or newer
headers and kernel, seccomp user notification with descriptor injection, and
systemd device filtering (cgroup v2 with BPF support or a devices controller).
Use `CONTROLLER=0` when building/installing without the relay.

```sh
make -C host/wolf-host-launcher
sudo make -C host/wolf-host-launcher install
```

For packaging, set `DESTDIR` to a staging directory. Install copies the
programs, units and example into `/usr/local`; it creates no live profiles and
does not enable or start any units. Run `make -C host/wolf-host-launcher test`
for synthetic tests; these do not require Docker, a running systemd manager,
or physical controllers.

## Private configuration

Create `/etc/wolf-host-launcher/profiles.json` from `profiles.example.json`.
Keep the directory writable only by root and the JSON root-owned, mode `0600`.
Set these values per profile:

- `source`: exact host source of the guest's writable home bind. `guest_home`:
  corresponding container mount destination and guest `HOME`. `marker`: fixed
  path relative to `source`; its contents are ignored. Use real directories
  for the host source and marker parents (the dispatcher rejects symlinks).
- `uid`, `gid`: host account IDs for the application. The KWin and plasmashell
  processes must be visible from the host and use this same host UID. The
  account must be able to inspect these processes and access the guest sockets
  through `/proc`. The guest runner uses Wolf's `<runner>_<lobby UUID>` Docker
  name and Plasma advertises `PULSE_SINK=virtual_sink_<lobby UUID>` and the
  corresponding `PULSE_SOURCE` monitor.
- `kwin_runtime`, `plasma_runtime`, `pulse_socket`: absolute paths **inside**
  the desktop container. Configure the parent and child Wayland runtime
  directories and PulseAudio socket to match the guest image. The dispatcher
  records process generations and socket inodes; the worker rechecks them and
  probes the sockets as the application account before executing the app.
- `argv`: fixed host executable and arguments, executed without a shell.
  Keep the app in the foreground. `environment` sets application-specific
  values such as `HOME`, XDG directories, or its browser command. The worker
  supplies `WAYLAND_DISPLAY`, `XDG_RUNTIME_DIR` and `PULSE_*` from the lobby.
  `private_directories` are created or set to `0700`; `required_directories`
  must already exist, be owned by the application UID, and are left intact.
  Keep login state, browser profiles, and credentials in app-managed files
  outside the checkout. Use config values that point to those files.
- Omit `controller` for a desktop/audio-only launch. To opt in, set `socket`
  to the host view of the root-only `WOLF_CONTROLLER_EXPORT_SOCKET`,
  `wolf_container` to the Docker name of the exporting Wolf instance, and
  `wolf_executable` to its absolute executable path inside that container.
  `drm_devices` optionally lists the host DRM nodes the app needs. The relay
  supports native x86-64 syscalls only; it checks that direct evdev opens are
  denied, uses each pinned descriptor once, and exits when Wolf revokes the
  lease. systemd then stops the application cgroup. There is no fallback to
  reopening a device or launching without the requested lease.

Use distinct trusted accounts and profile directories where isolation is
required. Profiles sharing a UID also share its host access. The Docker and
exporter sockets are for the dispatcher and must stay outside the guest
desktop's mounts.

For each profile, add a private drop-in such as
`/etc/systemd/system/wolf-host-launcher@example.path.d/marker.conf`:

```ini
[Path]
PathExists=/srv/example/guest-home/.local/state/wolf-host-launcher/request
```

The path must be the same `source` plus `marker` from the JSON. Profile names
are case-sensitive ASCII letters, digits, underscores or hyphens, beginning
with a letter or digit. After configuring the drop-in, run `systemctl
daemon-reload` and enable/start the chosen `wolf-host-launcher@PROFILE.path`.
Have the guest create an empty regular file at the marker location to request
launch. The dispatcher consumes it, and systemd rejects starting a second
application unit for the same profile while the first is running. Stop it
with `systemctl stop wolf-host-launcher-app@PROFILE.service`. Check the
journal for the dispatcher and application units to diagnose rejected launches.

When moving from another dispatcher, stop its watcher before enabling this
one for the same marker. Point the profile at existing application state with
`required_directories`; neither installation nor disabling the path unit
touches that state.
