# FastDL

Players who join a dedicated server get its custom map and mod straight from
that server. There's no website to set up, and nothing to click: they join, the
missing or outdated files download, and they're in.

## Server owners

It's on by default. Open the server's port for **TCP** as well as UDP, for
example TCP and UDP 27017 for a server on port 27017.

The server shares the mod and the custom map it's running, whether they come
from its `mods` and `usermaps` folders or from the Steam Workshop. The first
time, it needs a moment to go through the files. Players who join during that
time wait for it.

If a file can't be read, the console says which one. After three tries players
no longer wait, and get it from the Steam Workshop instead, if it's there.

| Setting          | Default | What it does                                                          |
| ---------------- | ------- | --------------------------------------------------------------------- |
| `sv_wwwDownload` | `1`     | Turns downloads on or off.                                            |
| `sv_wwwPort`     | `0`     | TCP port for downloads. `0` uses the number of the game's port.       |
| `sv_wwwMaxRate`  | `0`     | Limit for all downloads together, in KB per second. `0` is no limit.  |
| `sv_wwwBaseURL`  |         | Your own web server, tried before the game server. See further below. |

If you change files while the server is running, it notices within a minute. Use
`fastdl_refresh` to have it look right away.

### What gets shared

Only what players need: zone files, sounds, images, videos, fonts, Lua files,
DLLs, `workshop.json` and the asset limit lists. Configs, logs, loose GSC
scripts and anything else stay on the server, and the console lists what was
left out. Players can't ask for any other file.

### Using your own web server

A web server or CDN takes the load off a busy game server.

1. Start the server with the mod or map loaded and type `fastdl_manifest` in its
   console. This writes a `manifest.json` into the content's folder. Do this
   again every time you update the files.
2. Upload the folders like this:

   ```
   <sv_wwwBaseURL>/mods/<mod folder>/...
   <sv_wwwBaseURL>/usermaps/<map name>/...
   ```

3. Set the address, which players have to be able to reach:

   ```cfg
   set sv_wwwBaseURL "https://example.com/bo3"
   ```

The address has to work over IPv4. Players' games refuse an address inside a
private network, such as `192.168.x.x`, also when a name or a redirect leads
there. It only works for players who join the game server by an address in that
same network, or on the same PC.

Players get the files from the game server if the web server doesn't have them.

## Players

- Only files that are missing or different are downloaded. A Workshop
  subscription, or a mod or map in your `mods` and `usermaps` folders, that
  matches the server's version is used as it is.
- What you installed yourself is never changed. Downloads go into `fastdl/mods`
  and `fastdl/usermaps` in the game's folder. If you have another version of the
  same mod or map, the server's is only used for that server. A mod that's still
  loaded after you leave stays the server's version until you unload it.
- A folder in `fastdl` holds the files of the server you last joined with it,
  and nothing else. Files that server doesn't have are removed, so what one
  server sent is never loaded on another.
- A download that stops, for whatever reason, continues where it was the next
  time you join.
- If a mod has DLLs, you're asked first, as those can do anything on your PC.
- Set `cl_wwwDownload 0` to turn this off. `fastdl_cancel` in the console stops
  a download, as does the button in the panel.
- If a server can't send what you're missing, such as one that runs another
  client, it's downloaded from the Steam Workshop. That works when the server
  says which Workshop item it is. It goes into the same `fastdl` folder.
