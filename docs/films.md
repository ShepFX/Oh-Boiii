# Films

A dedicated server can record its matches as Theater films. Only the server
keeps them: players' PCs save nothing.

**Films can't be watched yet.** The game has no way to open a film from a file,
so that part is still to come.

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
  own limit, `demo_filesizelimit`.
- Old films aren't deleted, so clear the folder now and then.

Only Multiplayer has been tested so far. The game doesn't record the Campaign.
