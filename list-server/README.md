# List server

The public server list for Oh-Boiii. Dedicated servers register with it, the
in-game browser reads it, and it introduces friends who want to join each
other's games. It also keeps the Free Run leaderboards.

There is no database. Servers and parties are only in memory: after a restart,
servers are back at their next heartbeat, within 5 minutes. Free Run times are in
one small file.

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

## Free Run times

`-scores <file>`, or `SCORES`, names the file with the times. The compose file
keeps it in a volume. Without it, times are forgotten at a restart.

There is one board per course, with each player's best run, up to 5000 players.
A line of the file holds the course, the time, faults, retries, bullet penalties,
the date, the player's name and their board key. The board key is made from the
player ID, so the boards don't show the ID itself. Addresses are not kept.

Next to that file are up to four ghosts, `ghost_1` to `ghost_4`: for each course,
the whole run of the fastest player who sent one, at most 256 KB each. A new one
replaces the old one.

To take a player, their times and their ghosts off for good, stop the server, use the key from
the file and start it again:

```bash
docker compose stop
docker compose run --rm list-server -remove 0123456789abcdef
docker compose up -d
```

A time only counts if it is signed with the key its player ID is made from, and
if the run's ticket is at least as old as the time. That stops someone posting
as another player, and runs on a sped-up game. It can't prove how a run was
played: someone who changes the client can still wait and send a made-up time.

## Protocol

Every message is one UDP packet: four `0xFF` bytes, a command, one separator and
the text. Commands are not case sensitive.

| From   | Message                                                      | Answer                                                                              |
| ------ | ------------------------------------------------------------ | ----------------------------------------------------------------------------------- |
| Server | `heartbeat T7`                                               | `getinfo <challenge>`                                                               |
| Server | `infoResponse\n\key\value...`                                | None. Listed if the challenge is right, dropped after 12 minutes                    |
| Player | `getservers T7 <protocol> [full] [empty]`                    | One or more `getserversResponse` packets                                            |
| Host   | `privRegister <token> [local address]`                       | `privRegisterAck <public address>`                                                  |
| Player | `privJoin <token> [local address]`                           | `privPeer <token> <addresses>` to both, or `privReject <token>`                     |
| Player | `friendPublish 2 <id> <nonce or -> [proof]`                  | `friendProve 1 <id> <challenge>` until the ID is proven. Forgotten after 20 seconds |
| Player | `friendProof 1 <id> <challenge> <key> <signature>`           | None                                                                                |
| Player | `friendLookup 1 <request> <id> [proof]`                      | `friendOnline`, `friendOffline` or `friendOpen 1 <request> <id> <nonce>`            |
| Player | `friendAsk 1 <request> <host id> <own id> <key> <signature>` | `partyAsk 1 <ask> <id> <key> <signature>` to the host                               |
| Host   | `partyAnswer 1 <ask> <token or ->`                           | `friendPresence 1 <request> <id> <token> <address>` or `friendOnline` to the player |
| Player | `friendInvite 1 <to> <from> <name>`                          | Passed on, or `friendInviteFailed <to>`                                             |

A `getserversResponse` holds a backslash, four address bytes and two port bytes
(network order) for each server. The last packet ends with `\EOT\0\0\0`.

### Free Run messages

`<board>` is 1 to 4: Alpha, Sidewinder, Infected and Blackout. Times are in
milliseconds and already include the penalties.

| Player sends                                                                                              | Answer                                                                           |
| --------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------- |
| `scoreHello 1 <request>`                                                                                  | `scoreNonce 1 <request> <nonce>`, for this address, good for at least 30 seconds |
| `scoreTop 1 <request> <nonce> <board> <first rank> <count>`                                               | `scoreRows`, below                                                               |
| `scorePlayers 1 <request> <nonce> <board> <key,key,...>`                                                  | `scoreRows`, below                                                               |
| `scoreStart 1 <request> <nonce> <board> <key>`                                                            | `scoreTicket 1 <request> <ticket>`                                               |
| `scoreSubmit 1 <request> <nonce> <board> <ticket> <time> <faults> <retries> <bullets> <public key> <signature> <name>` | `scoreResult 1 <request> saved <rank>`, `slower <rank>` or `refused <reason>`    |

`scoreRows 1 <request> <board> <total> <part> <parts>` is followed by one line
for each player: `<rank> <key> <time> <faults> <retries> <bullets> <date> <name>`.

### Ghosts

A ghost is a recorded run for others to race. It is sent in parts of 720 bytes,
the last one shorter, as base64. Every answer is a `ghostResult 1 <request>`
followed by:

| Player sends                                                                             | Answer                                                  |
| ---------------------------------------------------------------------------------------- | ------------------------------------------------------- |
| `ghostGet 1 <request> <nonce> <board> <part>`                                            | `data <hash> <size> <part> <base64>`, or `none`         |
| `ghostOffer 1 <request> <nonce> <board> <time> <size> <hash> <public key> <signature>`   | `wanted <token>`, or `refused <reason>`                 |
| `ghostPart 1 <request> <nonce> <board> <token> <part> <base64>`                          | `got <part>`, or `refused damaged` after the last part  |

The hash is the SHA-256 of the whole file. A ghost is only wanted if its time is
the player's own on that board, and faster than the ghost that is there. The
server doesn't look inside the file. The game checks it, and only takes positions,
directions and a kind of movement from it.

### Who can see a party's address

A lookup never returns an address. An open party publishes a nonce, and a friend
who wants to join signs it with the key their player ID is made from. The server
passes that to the host without the friend's address. The host only answers with
the party's token if the friend is on its friends list and the signature is
right, and only then does the friend get the host's address.

`friendPublish 1 <id> <token or ->` from older builds still works, but the token
is dropped, so their parties show as closed.

### Who a player is

A player ID is made from the player's key. A client that ends `friendPublish`
with `proof` gets a challenge, tied to its address, and signs it with that key.
From then on the ID is proven, until the player is gone for 20 seconds or shows
up from another address or port. A proven ID can't be taken over by anyone else,
and its owner gets it back from someone who claimed it without a proof.

A client that ends `friendLookup` with `proof` knows the difference: replies
about a proven player start with version 2 instead of 1, and it asks its player
before joining anyone else. It sends `friendAsk 2` for a proven host, which is
only passed on while that host is proven, and answered with version 2 too. Older
clients would join without asking, so to them a party is closed unless its host
is proven.

The challenge doesn't say which list server it is from. Someone who runs another
one that a player added can pass on a challenge and use the answer here.
