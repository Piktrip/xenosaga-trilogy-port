# Xenosaga Trilogy — PC ports (Linux)

One launcher and one AppImage for native Linux ports of the Xenosaga games,
built from the OpokXeno matching decompilations:

| Game | Status | Discs |
|---|---|---|
| Xenosaga Episode I: Der Wille zur Macht | playable | 1 (SLUS-20469) |
| Xenosaga Episode II: Jenseits von Gut und Böse | playable, in testing | 2 (SLUS-20892, SLUS-21133) |
| Xenosaga Episode III: Also sprach Zarathustra | coming soon | 2 (SLUS-21389, SLUS-21417) |

**No game data is included.** You need your own NTSC-U (USA) discs, as `.iso`
images. Even the few pieces of the original programs the ports need (VU
microcode) are read from your disc when a game starts, and checked against
hashes; the release is checked for game bytes before it is published (see
[No game data](#no-game-data)).

## Playing

1. Download `Xenosaga-Trilogy-<version>-x86_64.AppImage` from the Releases page.
2. Make it executable (`chmod +x`, or Properties → Permissions) and run it.
   To play from Steam with a controller: Steam → Add a Game → Add a Non-Steam
   Game → Browse → the AppImage.
3. In the launcher, pick the episode, then its disc image(s). The launcher
   looks for them in the AppImage's folder, your home, Games, Downloads,
   Desktop and Documents folders; Browse finds them anywhere. Episode II's disc
   2 is only needed when the story reaches it.
4. Launch. Gamepad, keyboard and mouse all work in the launcher.

The first time Episode I is launched, the launcher converts its movies and
streamed music into `mods/ep1/Original` (about 2 minutes and 6 GB), once.

Needs a 64-bit Linux with OpenGL graphics. On NVIDIA laptops, also the 32-bit
NVIDIA GL library (Pop!_OS/Ubuntu: `sudo apt install libnvidia-gl-<version>:i386`;
the launcher tells you when it is missing).

### What you supply

| What | Where | Needed? |
|---|---|---|
| Your disc images (`.iso`, NTSC-U) | anywhere; chosen in the launcher | yes |
| HD texture packs (PCSX2 format) | `mods/ep1/Replacements/textures/`, `mods/ep2/Replacements/textures/` | optional |
| Upscaled 16:9 movies | `mods/ep1/Replacements/movies/`, `mods/ep2/Replacements/movies/` | optional |
| HD font sheets | `mods/<ep>/Replacements/textures/pc-port/` | optional |
| Event Theatre preview pictures (`theatre.pak`) | `mods/ep1/theatre.pak` | optional |

The optional parts are separate "For the HD experience" downloads, made from
the game and therefore never part of the AppImage. `mods/` sits next to the
AppImage; each game has its own folder.

### Saves and settings

| | Location |
|---|---|
| Memory card 1, **shared by all episodes** (like a real PS2 card; Episode II finds your Episode I clear data on it) | `~/.local/share/xenosaga-pc/memcard0/` |
| Autosaves, **per game** | `~/.local/share/xenosaga-pc/autosaves/ep1/`, `.../autosaves/ep2/` |
| Mod Options defaults, per game | `~/.local/share/xenosaga-pc/ep1/`, `.../ep2/` |
| Launcher settings (game, discs, options per game) | `~/.config/xenosaga-pc/trilogy.ini` |
| Log of the last run | `~/.local/share/xenosaga-pc/last-run.log` |

Coming from the Episode I-only AppImage: your saves stay where they are. On
first start the launcher takes over `launcher.ini`, moves `autosave/` to
`autosaves/ep1/`, `mod-options.dat` to `ep1/` and `mods/Original` +
`mods/Replacements` to `mods/ep1/`, and leaves links at the old places, so
the older AppImage still works. Nothing is deleted. Memory card slot 2 is
empty in both ports (the 8 MB card 1 holds every episode's saves).

## Building

The ports live in the decompilation repositories (one per game); this
repository holds the launcher, the packaging and the update script, and
takes each game from a branch of its repository (`games.conf`).

Requirements (Arch names): `gcc-multilib lib32-sdl2 ninja python python-pillow
noto-fonts ffmpeg`, plus appimagetool and its `runtime-x86_64`
(`APPIMAGETOOL=`, `RUNTIME=`). Each game's decomp must have its matching PS2
build (`build/`), made from your own disc's SLUS/OVL files as its README
explains; the PC build reads symbols from it.

```bash
scripts/update.sh             # merge each game's branch, build both, pack the AppImage
scripts/update.sh --no-merge  # rebuild and pack what games/ holds now
scripts/update.sh ep2         # only refresh Episode II (Episode I is packed as built)
DEST=~/Games scripts/update.sh   # also copy the AppImage there
```

`games/ep1` and `games/ep2` are git worktrees of the game repositories on
branches `trilogy-ep1` / `trilogy-ep2`. Those branches follow the port branches
named in `games.conf` and add what the trilogy needs (the data-free link glue,
`XENO_MOD_OPTIONS`). `update.sh` merges the port branch into them, so working
on a port as usual and running `scripts/update.sh` is all it takes. If a merge
conflicts, resolve it in `games/<ep>` and run the script again.

`scripts/make_appimage.sh --personal` also packs the Event Theatre previews,
for your own machines only. Never publish a `-personal` AppImage.

### Adding Episode III

1. Make its port branch build `build-pc/xenosaga` like the others, with the
   same link glue changes (the `trilogy-ep2` commit "data-free link glue" shows
   them: `pc/tools/link_glue.py`, `pc/configure.py`, `pc/src/pc_vu1.c`).
2. Add its line to `games.conf` (`ep3 ...`).
3. In `launcher/launcher.c`, set `available` to 1 in Episode III's `games[]`
   entry (its disc names and boot files are already there).
4. In `scripts/make_appimage.sh`, copy `games/ep3/build-pc/xenosaga` as
   `usr/bin/xenosaga3`.

## Releasing on GitHub

1. Create an empty repository on GitHub (for example `xenosaga-pc`), then:
   `git remote add origin git@github.com:<you>/xenosaga-pc.git` and
   `git push -u origin main`.
2. Bump `VERSION`, commit, run `scripts/update.sh`, and tag the commit:
   `git tag v0.1.0 && git push --tags`.
3. On GitHub: Releases → Draft a new release → choose the tag → attach the
   AppImage from `dist/` → Publish. Or with the GitHub CLI:
   `gh release create v0.1.0 dist/Xenosaga-Trilogy-*-x86_64.AppImage --notes "..."`.
4. Upload only release AppImages (not `-personal`), and keep the HD downloads
   (textures, movies, previews) out of the repository and its releases.

There is no GitHub Actions build: the ports need the games' matching PS2 builds,
which come from your discs, so a release is built on your machine.

## No game data

- The PC link glue used to compile a few retail byte arrays straight into each
  game (VU1 microcode and small tables the decomp names but does not spell
  out). Now it emits zero-filled arrays plus a table of
  (array, file on the disc, offset, size, FNV-1a hash), and the game fills them
  from `SLUS_xxx.xx` / `OVxx.OVL` in your disc image before `main()`. A wrong
  or missing disc stops with a message instead of running broken.
- The VU1 ahead-of-time translator kept a copy of each microcode image to
  recognise uploads; it now keeps only the layout and a hash, and rebuilds the
  image from the filled arrays at start-up.
- Event Theatre previews (game screenshots) are an optional download.
- `scripts/check_no_game_data.sh <AppDir or files>` runs in every release
  build. It looks for byte runs of 32+ bytes shared with the games' original
  programs, and fails unless a run is a string, a table that the public
  decompilation's own C source spells out (the same bytes are in the objects
  compiled from it), or a standard table in a distribution library (glibc's
  libm, codec libraries) that the PS2 program also linked in. The full list
  is written to `build/game-data-check.txt`.

What remains in the binaries is code and data compiled from the public
decompilation sources and the port's own code, the same material the
decompilation repositories publish.

## Layout

```
launcher/        the launcher (C + SDL2, 32-bit like the games)
appimage/AppRun  the AppImage entry point
scripts/         update.sh, make_appimage.sh, check_no_game_data.{sh,py}, find_runs.c
games.conf       which repository/branch each game comes from
games/           the game worktrees (not tracked here)
VERSION          release version
```

Xenosaga is a trademark of Bandai Namco Entertainment. This project is not
affiliated with or endorsed by Bandai Namco or Monolith Soft. The launcher's
font is Noto Sans (SIL Open Font License).
