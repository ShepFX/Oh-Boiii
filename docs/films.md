# Films

A dedicated server can record its matches as Theater films. Only the server
keeps them: players' PCs save nothing.

To watch one, get the file from the server's owner and put it in your own films
folder.

## Server owners

Recording is off by default. Add this to the server's config, and restart it or
change the map:

```cfg
set demo_enabled 1
```

Films are saved in the server's `boiii_players/user/demos` folder, one file for
each match, named after the date, time, map and mode:

```
2026-12-27_20-57-06_mp_nuketown_x_tdm.demo
```

- Recording starts when the first player or bot joins, and ends when the map
  changes or the server shuts down with `quit`. A match nobody joins leaves no
  file.
- While a match runs, its film ends in `.demo.part`. If the server crashes, that
  film is lost, and the leftover is removed at the next start.
- A film stops growing at 20 MB, even if the match goes on. That's the game's
  own limit, `demo_filesizelimit`. A 25-minute Zombies match with one player
  took 3 MB.
- Old films aren't deleted, so clear the folder now and then.

Only Multiplayer and Zombies matches are recorded. The game doesn't record
Campaign or Dead Ops Arcade servers, even with the setting on.

A film holds the name and player ID of everyone in the match, along with the
server's public settings. Keep that in mind before you share one.

## Players

1. Put the `.demo` file in `boiii_players/user/demos` in your game folder. Make
   the folder if it isn't there. Any file name works, as long as it ends in
   `.demo`.
2. Open Theater in Multiplayer or Zombies and pick the film.

You need the same map as the server had, and the same mod if it used one. Only
open films from people you trust, like any other file you download.

If a film isn't listed, the console says so when it's cut off or damaged.
