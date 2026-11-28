# xenosaga-trilogy-port
**Xenosaga Trilogy Port** is a native Linux port of the Xenosaga games for the
PlayStation 2, with one launcher and one AppImage for the whole trilogy.

> **Built with AI.** The port, the launcher and the tools in this project were
> written with AI assistance (Claude, by Anthropic, through Claude Code), on top
> of the [OpokXeno](https://github.com/OpokXeno) decompilations, which are
> themselves developed with AI assistance.
>
> **Bring your own discs.** No game data is included. You need your own legally
> obtained NTSC-U (USA) discs, as `.iso` images.

| Game | Status | Discs |
|---|---|---|
| Xenosaga Episode I: Der Wille zur Macht | playable | 1 (SLUS-20469) |
| Xenosaga Episode II: Jenseits von Gut und Böse | playable, in testing | 2 (SLUS-20892, SLUS-21133) |
| Xenosaga Episode III: Also sprach Zarathustra | coming soon | 2 (SLUS-21389, SLUS-21417) |

Even the few pieces of the original programs the ports need (VU microcode) are
read from your disc when a game starts, and checked against hashes; every
release is checked for game bytes before it is published (see
[No game data](#no-game-data)).

### Credits

- The games' code comes from the matching decompilations by OpokXeno:
  [xsg-i-decomp](https://github.com/OpokXeno/xsg-i-decomp) (Episode I),
  [xsg-ii-decomp](https://github.com/OpokXeno/xsg-ii-decomp) (Episode II),
  [xsg-iii-decomp](https://github.com/OpokXeno/xsg-iii-decomp) (Episode III, in progress).
- Third-party software in the AppImage: [THIRD-PARTY.md](THIRD-PARTY.md).
- Xenosaga is a trademark of Bandai Namco Entertainment. This project is not
  affiliated with or endorsed by Bandai Namco or Monolith Soft.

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

| What | Needed? |
|---|---|
| Your disc images (`.iso`, NTSC-U), chosen in the launcher | yes |
| HD texture packs, upscaled movies, HD fonts, Event Theatre previews | optional add-ons |

### Add-ons (HD textures, movies, music, screens)

Optional packs made from the game are never part of this repository or its
releases. If you have them as `.zip` or `.7z`: launcher → **Add-ons** →
*Install an add-on pack*, or drop the file on the launcher window, or pass it
to the AppImage. The launcher reads the archive, shows what it found (HD
textures, movies, music and sound, title/UI screens, Event Theatre data) and
which game it is for, and asks *"Install these into Episode I's mods folder?"*
before writing anything.

- Recognised layouts: `mods/<ep>/Replacements/<kind>/…`,
  `mods/Replacements/<kind>/…`, `<kind>/…` (kind = textures, movies, music,
  screens, theatre), PCSX2 texture packs (`SLUS-xxxxx/replacements/…`, e.g. the
  community Xenosaga II/III packs, installable straight from their `.7z`), and
  `theatre.pak`. An optional `xenosaga-addon.ini` (`game=ep1|ep2|ep3`,
  `name=`, `id=`) names the pack and its game.
- Only media files are unpacked (images, video, audio, `.txt`, `.pak`);
  programs, scripts, links and paths that point outside the mods folder are
  left out. It checks the free space first and shows progress.
- Files you already have are kept unless you choose *Replace*; replaced files
  are kept in `mods/<ep>/addons/<pack>.backup/`.
- To remove a pack: Add-ons → select it → Remove. The list of what each pack
  installed is `mods/<ep>/addons/<pack>.files`.
- The reader is `bsdtar` from libarchive (BSD-2-Clause), bundled in the AppImage.

`mods/` sits next to the AppImage; each game has its own folder
(`mods/ep1`, `mods/ep2`).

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

## Legal / what you need

- **Your own discs.** The port runs only from images of discs you own
  (NTSC-U: SLUS-20469; SLUS-20892 + SLUS-21133). Nothing here helps you get
  game files, and no BIOS is needed or included.
- **No game data in this repository or its releases:** no game executables,
  disc images, game assets, screenshots or files derived from them (HD packs,
  upscaled movies, preview pictures). `scripts/check_no_game_data.sh` enforces
  this for every release build. Keep add-on packs off GitHub.
- **GitHub limits:** repository files stay far below 100 MB (no Git LFS used);
  the AppImage (about 100 MB) is well under the 2 GB release-asset limit.
- **Code licences.** The game code comes from the OpokXeno decompilations,
  which have no licence file as of this writing: their code remains their
  authors', and this project credits them above. Bundled third-party software
  keeps its own licence ([THIRD-PARTY.md](THIRD-PARTY.md)); FFmpeg is GPL-3.0,
  so its source is offered with each release.
- **Trademarks.** Xenosaga is a trademark of Bandai Namco Entertainment; this
  is an unofficial fan project, not affiliated with or endorsed by Bandai
  Namco or Monolith Soft.
