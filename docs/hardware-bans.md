# Bans and hardware IDs

Dedicated servers can ban a player by their player ID and by a scrambled ID for
their PC, so that a new player ID isn't enough to get back in.

## Banning players

Type these in the server's console or send them over rcon:

| Command                                 | What it does                              |
| :-------------------------------------- | :---------------------------------------- |
| `hwban <player number> [reason]`        | Bans and drops a player on the server     |
| `hwbanlist`                             | Lists the bans and their numbers          |
| `hwunban <ban number>`                  | Removes a ban                             |

`status` shows the player numbers. A banned player who tries to join is told
they are banned, and the reason if you gave one.

`sv_hardwareId` sets how hardware IDs are used:

| Value | Meaning                                                                |
| :---- | :--------------------------------------------------------------------- |
| `0`   | Off. Players aren't asked, and bans only go by player ID               |
| `1`   | Ask players for one, but let them in without it (the default)          |
| `2`   | Refuse players who don't send one, such as those on boiii-free         |

The server keeps two files in `boiii_players/user/`:

- `bans.json` is the ban list. It is read each time a player joins, so you can
  edit it while the server runs.
- `hardware_ban.key` is the server's secret key. **Back it up with the ban list
  and never share it.** Hardware IDs are made for this key, so without it the
  hardware bans stop working.

Servers run from the same folder share both. To share bans between folders or
machines that you run, copy both files.

## What is sent

- The ID is made from the motherboard's UUID, or from Windows' machine ID if the
  board has none of its own. Neither ever leaves the PC. They are put through a
  slow one-way function first, and only the result is sent.
- The server's key goes into the ID, so each server gets a different one and two
  servers can't compare them.
- It is encrypted to that server and only sent if the server asks for it.
- The server holds it in memory while the player is on, and only saves it if
  they are banned.
- The game shows a notice the first time it makes an ID for a server.

The normal player ID, which every server has always seen, is the same
everywhere. Hardware IDs don't change that.

## What it can't do

The ID comes from the player's own PC, so someone who changes the client can
send a false one. It makes a ban harder to dodge, not impossible, and it is never
used to prove who a player is. That is what the player's key is for.

A new motherboard gives a new ID. So does reinstalling Windows, if the board has
no UUID of its own. Someone who buys a banned player's motherboard gets their
ban with it.

## If you run a server

A hardware ID counts as personal data in places such as the UK and the EU, even
scrambled. Tell your players that you use one, what for and how long you keep
bans, and remove a ban's entry when you no longer need it. Set `sv_hardwareId` to
`0` if you don't want to handle this data.
