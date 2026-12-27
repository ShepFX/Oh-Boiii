# List server

The public server list for Oh-Boiii. Dedicated servers register with it, the
in-game browser reads it, and it introduces friends who want to join each
other's games. It keeps everything in memory, so there is no database: after a
restart, servers are back at their next heartbeat, within 5 minutes.

## Run it

```bash
docker compose up -d --build
docker compose logs -f
```

It listens on UDP port 20810, which the machine's firewall has to allow in. On a
machine with several addresses, listen on the one the DNS record points at, so
replies leave from the address players asked. Put it in a `.env` file next to
`compose.yaml`:

```bash
LISTEN=192.0.2.10:20810
```

The DNS record must point straight at the machine. A web proxy, such as
Cloudflare's orange cloud, does not carry UDP.

To see what is listed, from any machine:

```bash
go run . -query list.example.com:20810
```

## Protocol

Every message is one UDP packet: four `0xFF` bytes, a command, one separator and
the text. Commands are not case sensitive.

| From   | Message                                   | Answer                                                           |
| ------ | ----------------------------------------- | ---------------------------------------------------------------- |
| Server | `heartbeat T7`                            | `getinfo <challenge>`                                            |
| Server | `infoResponse\n\key\value...`             | None. Listed if the challenge is right, dropped after 12 minutes |
| Player | `getservers T7 <protocol> [full] [empty]` | One or more `getserversResponse` packets                         |
| Host   | `privRegister <token> [local address]`    | `privRegisterAck <public address>`                               |
| Player | `privJoin <token> [local address]`        | `privPeer <token> <addresses>` to both, or `privReject <token>`  |
| Player | `friendPublish 1 <id> <token or ->`       | None. Forgotten after 20 seconds                                 |
| Player | `friendLookup 1 <request> <id>`           | `friendPresence`, `friendOnline` or `friendOffline`              |
| Player | `friendInvite 1 <to> <from> <name>`       | Passed on, or `friendInviteFailed <to>`                          |

A `getserversResponse` holds a backslash, four address bytes and two port bytes
(network order) for each server. The last packet ends with `\EOT\0\0\0`.

Player IDs are not proven, the same as on the other public list servers. An ID
that is in use can't be taken over from another address, but a list server can't
tell who an ID belongs to.
