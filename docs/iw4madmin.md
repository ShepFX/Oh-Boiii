# IW4MAdmin

[IW4MAdmin](https://github.com/RaidMax/IW4M-Admin) can manage an Oh-Boiii
dedicated server with the **BOIII Parser** it comes with. There's nothing to add
on either side.

## Server config

Set these in the server's config file:

```
set rcon_password "a long random password"
set g_log "games_mp.log"
```

- Without an `rcon_password`, rcon is off and IW4MAdmin can't connect.
- The log is written next to `oh-boiii.exe`. Give each server its own file name
  if several run from the same folder.
- Don't start the server with `-nologs`, or every rcon reply is empty.

## IW4MAdmin setup

When IW4MAdmin asks for the server's details:

| Question              | Answer                                                                                      |
| --------------------- | ------------------------------------------------------------------------------------------- |
| IP address and port   | The server's IP address, and its game port, such as `27017`                                 |
| RCon password         | The `rcon_password` from above                                                              |
| RCon and event parser | `BOIII Parser`                                                                              |
| Log path              | The full path to the log, such as `C:\BO3Server\games_mp.log`. It can't be found on its own |

## What to know

- **Kick reasons and muting:** the BOIII Parser doesn't send a kick or ban
  reason to the game, and can't mute. The EzzBOIII Parser does both, and
  Oh-Boiii accepts the commands it sends, but it isn't part of IW4MAdmin yet. If
  you have it, use it in place of `ParserBOIII.cs` in IW4MAdmin's `Plugins`
  folder, not next to it. Both report the same game version, and IW4MAdmin uses
  the first one it finds.
- **Zombies:** chat commands and player tracking don't depend on the game mode,
  but there are no kill stats. IW4MAdmin only counts kills between players, so
  killed zombies aren't logged.

## Log format

For other tools that read the log. IDs are the same ones `status` shows, in hex.
A bot's ID is `bot` and its player number.

```
InitGame: \mapname\<map>\g_gametype\<gametype>
J;<id>;<number>;<name>
Q;<id>;<number>;<name>
chat;<mode>;<id>;<number>;<name>;<message>
chatteam;<mode>;<id>;<number>;<name>;<message>
D;<victim id>;<number>;<team>;<name>;<attacker id>;<number>;<team>;<name>;<weapon>;<damage>;<means of death>;<hit location>
K;<the same fields as D>
ShutdownGame:
```

`D` and `K` are written in Multiplayer only. Zombies writes its own `J` and `Q`
lines, with the name as the game has it. Elsewhere, semicolons in names and
messages become commas.
