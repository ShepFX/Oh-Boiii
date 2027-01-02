# Oh-Boiii

![Oh-Boiii: a masked operator in a combat helmet](docs/images/oh-boiii.jpg)

A client and dedicated server for Call of Duty: Black Ops III. Join a server and
its custom map and mod download by themselves.

- **Seamless downloads:** nothing to look up or install before you join, see
  [FastDL](docs/fastdl.md)
- **Server browser** with search, sorting, filters, favorites, map pictures and
  a LAN tab
- **FSR upscaling** for more FPS, see [Graphics](#graphics)
- **Low Input Lag** for quicker aiming, see [Graphics](#graphics)
- **Original progression:** you earn levels, unlocks and GobbleGums by playing,
  as in the original game
- **Multiplayer and zombies**, with custom maps and mods
- **Free Run leaderboards** for everyone who plays Oh-Boiii. They show your
  player name and times, and you can turn that off, see [Free Run](#free-run)
- **Free Run ghosts:** race a see-through runner that replays your best run or
  the fastest player's, see [Free Run](#free-run)
- **Workshop downloads** from inside the client
- **Co-op campaign on dedicated servers** for up to 4 players, one mission after
  the other, see [Campaign servers](#campaign-server-setup)
- **Dead Ops Arcade on dedicated servers** for up to 4 players, see
  [Dead Ops Arcade servers](#dead-ops-arcade-server-setup)
- **Theater films:** a dedicated server can record its Multiplayer and Zombies
  matches, and you can watch them in Theater, see [Films](docs/films.md)
- **Dedicated servers** with bans, rcon and [IW4MAdmin](docs/iw4madmin.md)
  support
- **GSC scripting** with extra functions, see
  [GSC scripting](docs/gsc-scripting.md)

**[Download](https://github.com/ShepFX/Oh-Boiii/releases/latest)** ·
**[Get help or report a bug](https://github.com/ShepFX/Oh-Boiii/issues)**

This page describes version 3.6.1. If the download page doesn't have 3.6.1 yet,
older versions there don't have everything listed here, such as Free Run ghosts
and Low Input Lag.

## Contents

- [Install](#install)
- [Joining a server](#joining-a-server)
- [Graphics](#graphics)
- [Free Run](#free-run)
- [Mods and custom maps](#mods-and-custom-maps)
- [Hosting a server](#hosting-a-server)
- [Zombies servers](#zombies-server-setup)
- [Campaign servers](#campaign-server-setup)
- [Dead Ops Arcade servers](#dead-ops-arcade-server-setup)
- [Command line arguments](#command-line-arguments)
- [Help](#help)
- [Building from source](#building-from-source)
- [Credits and license](#credits-and-license)

## Install

You need 64-bit Windows 10 or 11 and
[Black Ops III](https://store.steampowered.com/app/311210/Call_of_Duty_Black_Ops_III/).

1. Download `oh-boiii.exe` from the
   [latest release](https://github.com/ShepFX/Oh-Boiii/releases/latest).
2. Put it in your Black Ops III folder, next to `BlackOps3.exe`. With Steam,
   that's usually
   `C:/Program Files (x86)/Steam/steamapps/common/Call of Duty Black Ops III`.
3. Run `oh-boiii.exe`.
4. Type a player name in the launcher, then press **Play**.

If a **Patch Installer** window stays on "Preparing download...", close it and
run `oh-boiii.exe` as administrator once.

If your `BlackOps3.exe` is a version the client doesn't work with, it tells you
when it starts.

To update, replace `oh-boiii.exe` with the one from the newest release. The
client doesn't update itself.

### Discord status on Linux

Proton doesn't pass the Discord status on unless you tell it to. You need
Proton-CachyOS 11.0-20260519 or newer, or GE-Proton 11-1 or newer.

- **Steam:** put `PROTON_DISCORD_BRIDGE=1 %command%` in the game's launch
  options.
- **Lutris or Heroic:** add an environment variable named
  `PROTON_DISCORD_BRIDGE` with the value `1`.

Open Discord before you start the game.

## Joining a server

Open the server browser and pick a server, or open the console with `~` and
connect by address:

```
connect 203.0.113.10:27017
```

If the server uses a map or mod you don't have, it downloads and you join when
it's done. A small panel shows the progress, and you can cancel there. If you
join again later, the download continues where it stopped.

Servers that run Oh-Boiii send the files themselves. For other servers, they
come from the Steam Workshop, as long as the server says which item it uses.
You're only asked first if a mod has DLLs, as those can do anything on your PC.
[FastDL](docs/fastdl.md) says where the files go and how to turn this off.

You can join a Multiplayer server from the Zombies menu, and the other way
around. The game goes through the main menu to switch, and a small panel shows
that it's switching. While the map loads, you see its video and then its picture
until the match starts. You can cancel on the panel and on the loading screen.

## Graphics

**FSR Upscaling** is in the graphics settings, under **Video**. It draws the 3D
picture smaller for more FPS, then sharpens it back up to your screen with AMD
FSR 1. It's off by default and works on any graphics card.

| Level         | Drawn at |
| :------------ | :------- |
| Ultra Quality | 77%      |
| Quality       | 67%      |
| Balanced      | 59%      |
| Performance   | 50%      |

A lower percentage gives more FPS and a softer picture. The level sets **Render
Resolution** for you, and menus and the HUD stay at full resolution. If edges
shimmer or look harsh, lower **FSR Sharpness**.

**Low Input Lag** is in the Oh-Boiii settings, under **Video**. It reads your
mouse and controller as late as possible before each frame, so aiming feels
quicker. It helps most when your graphics card is at its limit or VSync is on.
It's off by default and can cost a little FPS.

You can raise the FPS limit in the graphics settings, but movement can feel off
above 250 FPS.

## Free Run

Each Free Run course has a worldwide leaderboard, in the game's own leaderboard
menu: Alpha, Sidewinder, Infected and Blackout. Your time is sent by itself when
you finish a run, and only your best one is kept.

**What is sent and shown:** everyone can see your player name, the time, the
penalties and the date. The server also stores a code made from your player ID,
which tells players with the same name apart, but not the ID or your IP address.
It stores nothing else about you or your PC, apart from the ghost below.

**To turn it off:** in the Multiplayer menu, open **OH-BOIII SETTINGS**, go to
the **Game** tab and set **Free Run Leaderboard** to Disabled. Nothing about your
runs is sent from then on, and you can still look at the leaderboards. Times you
already sent stay on them.

**Ghosts:** you can race a see-through runner that replays an earlier run. Set
**Free Run Ghost**, in the same **Game** tab, to **Your Best**, **Fastest
Player** or **Disabled**. Only you see the ghost, and it can't touch you. Your
own best runs are kept in `boiii_players/user/free_run`. When a time goes to the
leaderboard, its run can go along, so others can race it: where you were, which
way you looked and how you moved. The server only keeps the fastest run of each
course. With **Free Run Leaderboard** off, your runs stay on your PC.

A run counts if the game is unchanged: no cheats, mods or custom scripts, and
settings such as `timescale`, `g_speed` and `bg_gravity` at their defaults from
start to finish. If a run doesn't count, the game says why. It also needs to
reach the leaderboard when the run starts.

## Mods and custom maps

The launcher's **Workshop** tab finds and downloads Steam Workshop items. You
can also paste a Workshop link or ID there.

To install one by hand, put it in the game's folder like this, and pick it from
the game's menu:

```
Call of Duty Black Ops III/
  ├─ mods/<mod name>/zone/
  └─ usermaps/<map name>/zone/
```

Items that Steam downloaded are in
`Steam/steamapps/workshop/content/311210/<number>/`. Copy that folder and give
it the name of the mod or map.

If a mod shows an "unsafe Lua" warning, choose **Yes** only if you trust that
mod. The answer counts for that mod until you close the game. The `-unsafe-lua`
argument allows it for everything, including mods from servers you join.

## Hosting a server

1. In Steam, open your Library, show **Tools** and install the Black Ops III
   Unranked Dedicated Server. It also needs the
   [Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe).
2. Put `oh-boiii.exe` in the server's folder.
3. Set the server's name, maps and rules in `zone/dedicated.cfg`. Names can have
   colors, for example `set live_steam_server_name "^6My ^7Server"`. `^1` is
   red, `^2` green, `^3` yellow, `^4` blue, `^5` cyan, `^6` pink and `^7` white.
4. Allow the server's port, 27017 unless you change it, in the firewall and
   router. The game uses **UDP**, and downloads for players use **TCP**.
5. Start it, and watch the console for errors:

   ```bash
   oh-boiii.exe -dedicated
   ```

If you also play on a PC in the same home network, add `+set net_port 27018` to
the **game's** launch options, not the server's. Otherwise the public lists can
get the wrong port for your server, and players can't join it.

Players on your own network connect to the PC's local address, which `ipconfig`
shows. If you can't forward a port, you and your friends can use a VPN such as
ZeroTier or Radmin VPN and connect to the address it gives you.

### Maps and mods for players

Nothing to set up: the server sends players the custom map and mod it's running.
To use a web server or limit the speed, see [FastDL](docs/fastdl.md).

When `fs_game` is a Workshop ID, such as `+set fs_game 2631943123`, the server
gets the newest version of that mod each time it starts. `-no-mod-update` turns
that off.

### Admin

- **IW4MAdmin** works with the BOIII Parser it comes with, see
  [IW4MAdmin](docs/iw4madmin.md).
- **Rcon** is off until you set an `rcon_password`. Make it long and random:
  rcon needs no answer from the server, so guesses can't be traced to anyone.
- **A private server:** with `net_password` set, only players who set the same
  `net_password` can join. Both need a version newer than 3.6.1.
- **Player IDs** can't be borrowed by another server that a player joins, as
  long as their client is newer than 3.6.1. `sv_joinProof 2` keeps older clients
  out, `0` turns the check off. If players join through an address the server
  lists don't show, such as a proxy, put it in `sv_publicAddress`.
- **Bans:** `hwban <player number> [reason]` bans a player by their player ID
  and a scrambled ID for their PC. Servers ask players for that ID by default,
  so read [Bans](docs/hardware-bans.md) for what it means for you and them.

### Films of your matches

With `set demo_enabled 1` in its config, the server saves a Theater film of each
Multiplayer or Zombies match. See [Films](docs/films.md).

### Server lists

Servers show up in the browser through public lists: Oh-Boiii's own, and the
ones it shares with boiii-free. To use others, put one `host:port` per line in
`boiii_players/user/master_servers.txt`, which replaces the defaults. Set
`sv_lanOnly 1` to stay off the lists. To run a list yourself, see
[list-server](list-server/README.md).

## Zombies Server Setup

Hosting Zombies requires additional files that don't come with the dedicated
server package.

### Required Files

Copy these from your full game installation to your dedicated server:

**Common Zombies Files:**

```
zone/en_zm_patch.ff
zone/en_zm_common.ff
zone/zm_patch.ff
zone/zm_common.fd
zone/zm_common.ff
zone/zm_levelcommon.ff
```

**Map-Specific Files (Example: Shadows of Evil):**

```
zone/en_zm_zod.ff
zone/en_zm_zod_patch.ff
zone/zm_zod.ff
zone/zm_zod_patch.ff
```

### Installation

1. **Copy files** from `Call of Duty Black Ops III/zone/` to your server's
   `zone/` folder
2. **Repeat** for each map you want to host
3. **Skip** `.xpak` files if you are launching with the `-nosnd` flag enabled.

> [!NOTE]
>
> If the server crashes on startup, check `console_mp.log` for missing zone
> files

**Common Maps:**

- `zm_zod` - Shadows of Evil
- `zm_factory` - The Giant
- `zm_castle` - Der Eisendrache
- `zm_island` - Zetsubou No Shima
- `zm_stalingrad` - Gorod Krovi
- `zm_genesis` - Revelations

## Campaign Server Setup

A dedicated server can host the campaign for up to 4 players from version 3.5.0.
When a mission ends, the server goes on to the next one, and after the last it
starts over.

### Required Files

The dedicated server package has no campaign files. Copy these from the `zone/`
folder of your full game to your server's `zone/` folder:

**Common Campaign Files:**

```
zone/cp_common.fd
zone/cp_common.ff
zone/cp_common_all.ff
zone/cp_patch.ff
zone/en_cp_common.fd
zone/en_cp_common.ff
zone/en_cp_common_all.ff
zone/en_cp_patch.ff
```

**Mission Files (Example: the first mission):**

```
zone/cp_mi_eth_prologue.ff
zone/cp_mi_eth_prologue_patch.ff
zone/en_cp_mi_eth_prologue.ff
zone/en_cp_mi_eth_prologue_patch.ff
```

Copy the same four files for every mission. If the next mission's files are
missing, the server goes back to `sv_maprotation`. In the order they're played:

1. `cp_mi_eth_prologue`
2. `cp_mi_zurich_newworld`
3. `cp_mi_sing_blackstation`
4. `cp_mi_sing_biodomes`, `cp_mi_sing_biodomes2`
5. `cp_mi_sing_sgen`
6. `cp_mi_sing_vengeance`
7. `cp_mi_cairo_ramses`, `cp_mi_cairo_ramses2`
8. `cp_mi_cairo_infection`, `cp_mi_cairo_infection2`, `cp_mi_cairo_infection3`
9. `cp_mi_cairo_aquifer`
10. `cp_mi_cairo_lotus`, `cp_mi_cairo_lotus2`, `cp_mi_cairo_lotus3`
11. `cp_mi_zurich_coalescence`

Three missions share files between their parts, so copy these too:

```
zone/cp_mrg_sing_biodomes.ff
zone/cp_mrg_cairo_ramses.ff
zone/cp_mrg_cairo_lotus.ff
zone/en_cp_mrg_sing_biodomes.ff
zone/en_cp_mrg_cairo_ramses.ff
zone/en_cp_mrg_cairo_lotus.ff
```

You don't need the sound files. Start the server with `-nosnd`, and players
still hear the voices, because their own game has them.

### Settings

In your server's cfg, set the mode and the mission, then the number of players:

```
set sv_lobby_mode "cp"
set sv_skip_lobby "1"
set sv_maprotation "gametype coop map cp_mi_eth_prologue"
set com_maxclients "4"
```

`sv_maprotation` only needs the mission to start with. The game picks the next
one itself.

The server skips the safehouses between missions. To visit them, copy the files
of `cp_sh_singapore`, `cp_sh_cairo` and `cp_sh_mobile` too, and set
`sv_skip_safehouses` to `0`.

At the end of a mission, the server waits up to 1 minute for players to close the
report, and up to 2 minutes for players who are still loading.

Only the player in the first slot can skip cutscenes, as the host does in the
original game. Press a button to see the prompt, then hold left mouse, or the
jump button on a gamepad. Some cutscenes can't be skipped.

## Dead Ops Arcade Server Setup

A dedicated server can host Dead Ops Arcade for up to 4 players from version
3.5.0. After each round, the game waits until a player walks through an exit.
After game over, a new game starts by itself.

It's made with campaign's files, so copy the common campaign files from
[Campaign servers](#campaign-server-setup), and these from the `zone/` folder of
your full game:

```
zone/cp_doa_bo3.fd
zone/cp_doa_bo3.ff
zone/cp_doa_bo3.xpak
zone/cp_doa_bo3_d.xpak
zone/cp_doa_bo3_patch.ff
zone/cp_doa_bo3_patch.xpak
zone/en_cp_doa_bo3.fd
zone/en_cp_doa_bo3.ff
zone/en_cp_doa_bo3.xpak
zone/en_cp_doa_bo3_d.xpak
zone/en_cp_doa_bo3_patch.ff
```

Start the server with `-nosnd`, and use these settings in its cfg:

```
set sv_lobby_mode "doa"
set sv_skip_lobby "1"
set sv_maprotation "gametype doa map cp_doa_bo3"
set com_maxclients "4"
```

The server browser lists it under Zombies. Players on versions before 3.5.0 find
it under Campaign.

## Command line arguments

For example `oh-boiii.exe -nointro -console`.

| Argument              | Description                                                                                                                                                                                                                                  |
| :-------------------- | :------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `-unsafe-lua`         | Allow mods to use unsafe Lua functions (required for some mods like All-Around Enhancement).                                                                                                                                                 |
| `-dedicated`          | Launch as a dedicated server.                                                                                                                                                                                                                |
| `-nosteam`            | Bypass Steam entirely.                                                                                                                                                                                                                       |
| `-nointro`            | Skip intro videos.                                                                                                                                                                                                                           |
| `-windowed`           | Launch in windowed mode.                                                                                                                                                                                                                     |
| `-borderless`         | Launch in borderless fullscreen mode.                                                                                                                                                                                                        |
| `-noflipmodel`        | Keep the game's original presentation in windowed and borderless mode.                                                                                                                                                                       |
| `-safe`               | Launch in safe mode (disable mods).                                                                                                                                                                                                          |
| `-console`            | Enable developer console.                                                                                                                                                                                                                    |
| `-nologs`             | Disable all patches to developer console.                                                                                                                                                                                                    |
| `-fulllogs`           | Disable console buffer size limit.                                                                                                                                                                                                           |
| `-port XXXX`          | Set server port (default: 27017).                                                                                                                                                                                                            |
| `-launch`             | Start the game immediately, skipping some launcher UI and pre-checks.                                                                                                                                                                        |
| `-noupdate`           | Does nothing, as there is no updater. Accepted so that existing server scripts keep working.                                                                                                                                                 |
| `-no-mod-update`      | Dedicated server: don't update the `fs_game` Workshop mod on startup.                                                                                                                                                                        |
| `-headless`           | Run in headless mode (no GUI).                                                                                                                                                                                                               |
| `-noplugins`          | Disable plugin load.                                                                                                                                                                                                                         |
| `-nouiscripts`        | Disable the client's own UI scripts, so the game uses its own menus (or a mod's).                                                                                                                                                            |
| `-plugins`            | Load additional plugins from the `plugins/` directory.                                                                                                                                                                                       |
| `-trimlogs`           | Trim or rotate old log files on startup.                                                                                                                                                                                                     |
| `-keep-launcher`      | Keep the launcher process running after starting the game.                                                                                                                                                                                   |
| `-ultrawide`          | Enable ultrawide UI scaling. Note: this is unstable and commonly breaks UI alignment where implemented assuming <= 1920x1080 aspect ratio.                                                                                                   |
| `-cheats`             | Enable cheat dvar modification and cheat command execution. Note: usage when hosting a private match in client or when running dedicated server allows non-host players to execute cheat commands (e.g. `god`, `noclip`) - use with caution. |
| `-noconsole`          | Hide the external console window without disabling logs.                                                                                                                                                                                     |
| `-nobranding`         | Disable the watermark and console prefix.                                                                                                                                                                                                    |
| `-nocinematics`       | Disable playing all cinematics.                                                                                                                                                                                                              |
| `-log-script-errors`  | Log all script errors, regardless of severity or `developer` dvar value.                                                                                                                                                                     |
| `-noratelimit`        | Disable rate limiting in dedicated server.                                                                                                                                                                                                   |
| `-quiet-crash`        | On crash, disable message box and minidump directory popups.                                                                                                                                                                                 |
| `-mitigatepacketspam` | In dedicated server, attempt to reduce unnecessary reliable command packets sent by some custom maps' scripts. Fixes Kowloon and Daybreak client load-in failures.                                                                           |
| `-nosnd`              | Disable attempt to load and use sound assets in dedicated server.                                                                                                                                                                            |
| `-dump`               | Dump game or server executable to file in containing directory after Arxan unpack.                                                                                                                                                           |
| `-disable-loadlib`    | Disable loading DLLs via `package.loadlib` in Lua. Can fix compatibility with mods that load DLLs that apply conflicting engine modifications.                                                                                               |

## Help

[Open an issue](https://github.com/ShepFX/Oh-Boiii/issues) and say what you did,
what happened and what the console showed. If the game crashed, add the crash
dump.

## Building from source

You need Windows, [Git](https://git-scm.com/downloads),
[premake 5](https://premake.github.io/download),
[Ninja](https://github.com/ninja-build/ninja/releases),
[LLVM](https://github.com/llvm/llvm-project/releases) in the version that
[build.yml](.github/workflows/build.yml) names, and
[Visual Studio](https://visualstudio.microsoft.com/downloads/) with the
**Desktop development with C++** workload.

```bash
git clone https://github.com/ShepFX/Oh-Boiii.git
cd Oh-Boiii
git submodule update --init
build.bat
```

The result is `build/bin/x64/Release/oh-boiii.exe`.

The newest work is on the `own-client` branch. Each release has a tag, such as
`v3.6.1`, so use `git checkout v3.6.1` before you build to get that version.

## Credits and license

Oh-Boiii is a fork of [boiii-free](https://github.com/Ezz-lol/boiii-free), and
most of the code is the work of its developers and contributors, whose commits
are in this repository's history. The Workshop downloader is by
[Likeicareaboutit](https://github.com/Likeicareaboutit). Watching films in
Theater builds on the work of [Viktor_SMI](https://github.com/ViktorSMI). It's
under the [GPL-3.0 license](LICENSE), like the original.

It also uses [AMD FSR 1](src/client/component/fsr/shaders/fsr1.hlsl) under the
MIT license, and the Barlow Condensed and Noto fonts under the
[SIL Open Font License](data/launcher/fonts/OFL.txt). The libraries in `deps`
have their own licenses.

## Disclaimer

Oh-Boiii is not affiliated with or endorsed by Activision or Treyarch. Call of
Duty and Black Ops are trademarks of Activision.

This software has been created purely for the purposes of academic research and
to preserve access to Call of Duty: Black Ops III multiplayer and zombies modes.
It is not intended to be used to harm others or violate any terms of service.

**Project maintainers are not responsible or liable for misuse of the software.
Use responsibly.**

This is a non-profit, community-driven project. We do not condone piracy. If you
enjoy the game, please consider supporting the developers by purchasing it
legally.
