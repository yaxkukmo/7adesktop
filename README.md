# 7adesktop

A small collection of desktop apps for X11 — weather, calendar, todo, sensors, RSS reader, and more. Built to be fast and light, with minimal resource use.

![7adesktop screenshot](sc.png)

## Build

```sh
make            # build everything
make install    # copy the apps to ~/bin and create the config in ~/.7a
```

To install system-wide instead:

```sh
make
doas make install-bin BINDIR=/usr/local/bin
make install-config     # as your user, not root
```

`make clean` removes everything that `make` built — run it only when
you want to rebuild from scratch.

## Dependencies

Run `./7aconfigurator` to check what is missing on your system.

### Build (libraries + tools)

| Dependency | Needed by |
|---|---|
| C99 compiler (`cc`), `make` (GNU make or bmake), `pkg-config` | everything |
| `libX11` | all GUI apps |
| `sqlite3` (library) | 7acal, 7atodo, 7afilm, 7anotify, 7askm, 7askm-fetch, 7ashop, 7async, 7async-serve |
| `libXpm` | 7acenter, 7abubbles, 7agroff, 7atube, 7amount, 7awifi, 7adisplay, 7apicker |
| `libXrandr` (RandR >= 1.3) | 7adisplay |

On OpenBSD X11, `libXpm` and `libXrandr` come with xenocara; only
`sqlite3` needs `pkg_add`.

### Runtime (external programs)

| Program | Needed by |
|---|---|
| `curl` | 7arss, 7aweather, 7askm |
| `yt-dlp`, `mpv` | 7atube |
| `xwd`, ImageMagick (`convert`) | 7asnapshot |
| ImageMagick (`convert`, `display`) | 7ascan, 7aclock (`display`, optional) |
| `make`, `groff`, `man` | 7agroff (7acnc uses `make` too) |
| `showrgb` | 7aroot |
| `ssh` | 7async |
| `ping` | 7aping |
| `xrdb` | theme (X resources) |
| `sqlite3` (command line) | `make install` / `7aconfigurator -f` (creates `organizer.db`) |
| `xterm` (or `*.terminal` resource) | 7amount, 7arun, 7ascan (optional) |
| `firefox` | 7arss, 7acenter (optional) |
| `feh` | 7ascan image viewer (optional) |
| `usbdevs`, `scanimage` (sane-backends) | 7ascan (OpenBSD) |
| `~/bin/skanuj`, `~/bin/negatyw` | 7ascan (user scripts) |
| `~/bin/open.sh` (or `7aRun.opener`, e.g. `/usr/local/bin/open`) | 7arun, opening plain files (optional) |

### doas rules (OpenBSD)

7amount, 7awifi and 7adisplay run privileged commands with `doas -n`, so
they need passwordless rules in `/etc/doas.conf`:

```
permit nopass :wheel cmd mount
permit nopass :wheel cmd umount
permit nopass :wheel cmd ifconfig
permit nopass :wheel cmd wsconsctl
```

## Command-line arguments

Most apps take only the standard `-geometry`, `-name` and `-title`
options. These ones need an argument to do anything useful:

| App | Argument | Example |
|---|---|---|
| 7asensors | network interface (OpenBSD default `iwm0`; Linux autodetects) | `7asensors em0` |
| 7aweather | location (required) | `7aweather Gdansk` |
| 7aping | one or more hosts (required), `-interval SEC` | `7aping 1.1.1.1 openbsd.org` |
| 7askm | `-stop NAME` (required) | `7askm -stop Gdansk Wrzeszcz` |
| 7amessage | message text (required), `-confirm`, `-warning` | `7amessage Backup done` |
| 7anotify | message text (or stdin), `-t SEC`, `-p tl\|tr\|bl\|br`, `-warning`, `-db` | `7anotify -t 5 Hello` |
| 7async | `sync` or `status` (required) | `7async sync` |
| 7async-serve | database path (optional) | see below |
| 7awifi | `-i IF` (default: `7aWifi.interface` or first Wi-Fi interface) | `7awifi -i iwm0` |
| 7acnc | file to open (optional) | `7acnc part.nc` |
| 7atodo | `--date YYYY-MM-DD` (optional) | `7atodo --date 2026-12-24` |
| 7apicker | `-pick` starts picking right away | `7apicker -pick` |
| 7aclock | `-date`, `-noseconds`, ... (see `7aclock -help`) | `7aclock -date` |

## Sync (`7async`)

`7async sync` synchronizes `~/.7a/organizer.db` (todos + calendar) between
devices over ssh. The server side, `7async-serve`, is not a daemon: sshd
starts it for one session, it talks over stdin/stdout and stores records
in a single SQLite file. Needs only `sqlite3`, no X11.

Server setup (once):

```sh
useradd -m sync
install -m 755 7async-serve /usr/local/bin/
su sync -c 'mkdir -p ~/.7a ~/.ssh && chmod 700 ~/.ssh'
```

One line per device in `~sync/.ssh/authorized_keys`:

```
command="/usr/local/bin/7async-serve",restrict ssh-ed25519 AAAA... laptop
```

The database is `~sync/.7a/sync-server.db` (created on first sync; pass a
path as an argument in `command=` to change it).

Client: copy `sync.conf.sample` to `~/.7a/sync.conf`, set `server=`, then
run `7async sync` by hand or from cron. `7async status` shows the last
sync and the server cursor.

Migrating from the old Go `7asyncd`: sync every device with `7asyncd`
one last time, then point them at `7async-serve` with an empty database.
The first `7async sync` on each device pushes all local rows (last write
wins by `updated_at`), so no server-side data export is needed. An
existing Go-era `~/.7a/sync.conf` can stay: just add `server=`; the old
keys (`server_url`, `records_cursor`, ...) are ignored.

## Launcher (`7arun`)

Type a command and press Enter. Names come from `$PATH` and
`~/.7a/center.conf`. Typing `/` or `~/` switches to path mode: the list
shows the directory contents, Tab or a click copies the selected entry
into the field (a directory opens right away). Enter first copies the
entry chosen with the arrows (or the one matching a typed name) and
then runs the field; on a bare `dir/` it opens the directory itself.
Ctrl/Shift+Enter runs the field as typed.

Opening files: when the whole field is a path (`/...` or `~/...`) to an
existing entry that is not an executable regular file (a document or a
directory), it is passed as the only argument to the opener, without a
shell, so names with spaces need no quoting. The opener is set by the X
resource `7aRun.opener` (default `~/bin/open.sh`, e.g.
`/usr/local/bin/open` for the system one) and must be executable. Anything else (programs, commands with arguments, paths that
do not exist) runs through `sh -c`.

Icons: the box to the right of the list shows an `.svg` icon matching
the field, configured in `~/.7a/run.icons` (see `run.icons.sample`):

```
keys|icon.svg
```

- keys: file extensions without the dot (case-insensitive), or
  `@empty` (empty field; without it: the X resource `7aRun.boxIcon`),
  `@exec` (program or executable file),
  `@dir` (without it: `_dir.svg` in `7aRun.iconPath`), `@link`
  (symlink, checked before the others), `@file`
  (file with no matching extension; without it: `_file.svg` in
  `7aRun.iconPath`);
- relative icon paths are resolved against the X resource
  `7aRun.iconPath` (default `~/.7a/icons`); `/...` and `~/...` are used
  as given;
- the first matching line wins; no match or an unreadable file falls
  back to the built-in `terminal_48.xbm`.

The icon follows the last word of the field: a single word without `/`
is a program (`@exec`), anything else is a path (relative to the current
directory, `~/` expanded), e.g. `xterm ~/Documents` shows the directory
icon. In path mode it follows the selected list entry. Only `.svg` is
supported (no `.xpm`/`.xbm`).

Example setup with the IRIX-style scalable set:

```sh
cp run.icons.sample ~/.7a/run.icons
echo '7aRun.iconPath: ~/.fvwm/icons/scalable' | xrdb -merge
```

## Example session (`dotfiles/`)

`dotfiles/` holds a sample fvwm3 session built around the 7a apps:
`.xsession`, `.fvwm2rc` with `.fvwm/theme` and `.fvwm/menu`,
`.Xresources`, `.7a/center.conf` and the helper scripts from `bin/`.
Copy what you need into `$HOME`; paths use `~/` and `$HOME`.

The scalable icons in `.fvwm/icons/scalable` come from the Iris icon
theme for GNOME (IRIX Indigo Magic style).
