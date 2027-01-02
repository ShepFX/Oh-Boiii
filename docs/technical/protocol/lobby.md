# Lobby protocol

This document describes the packets Oh-Boiii clients, hosts, dedicated servers
and the master server exchange to find each other, join party and game lobbies,
and authenticate players. It describes the protocol, not a particular
implementation. The code in `src/client/component` (`nat.cpp`, `friends.cpp`,
`auth.cpp`, `profile_infos.cpp`, `getinfo.cpp`) is the reference implementation
if you need more detail.

The engine's own lobby protocol (the packets the game sends once two lobbies can
reach each other) is not covered here. This protocol only gets the two sides
talking and hands the engine what it needs to start its own lobby join.

## Roles

- **Host**: a player whose party or game lobby others can join.
- **Joiner**: a player joining a host, either a friend's party or a match.
- **Master**: the master server. Besides the server list, it acts as a
  rendezvous point so a joiner can learn a host's address without the host's
  ports being open.
- **Server**: a running match, either a dedicated server or a player-hosted
  listen server.

## Packet format

Every packet is a single UDP datagram sent from the game's socket:

```
FF FF FF FF <command> <separator> <payload>
```

- `<command>` is ASCII and matched case-insensitively.
- `<separator>` is one byte, a space unless stated otherwise.
- `<payload>` is everything after the separator, up to the end of the datagram.

Payloads come in two styles:

- **Text**: fields separated by whitespace. A trailing name field may contain
  spaces and runs to the end of the payload.
- **Binary**: little-endian integers and length-prefixed strings. A
  length-prefixed string is a `uint32` byte count followed by that many bytes.

The boiii-free master servers accept at most 512 bytes of payload per packet.
Oh-Boiii's own accepts more, which `friendAsk` needs.

### Private and shared masters

Clients use several masters at once. The ones run for boiii-free are shared:
they give an open party's token and address to anyone who asks for the host's
friend code. Every other master, such as Oh-Boiii's own in `list-server`, is
private: it only gives them to a friend the host has let in.

A client never sends an open party's token to a shared master. Shared masters
see it as online with a closed party. It can still look up and join boiii-free
friends there.

### Common fields

| Field                 | Format                                                                                                                                                                     |
| --------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Token                 | 8 to 64 characters from `[A-Za-z0-9_-]`. Clients generate 16 lowercase hex digits. A party on private masters starts with `ob-`, and its token is only ever sent to those. |
| Friend code           | A player's XUID as an unsigned decimal integer.                                                                                                                            |
| Endpoint              | `a.b.c.d:port` (IPv4).                                                                                                                                                     |
| XUID (in `lobbyHost`) | Hexadecimal, no prefix.                                                                                                                                                    |
| Hex blob              | Bytes as lowercase hex, two digits per byte.                                                                                                                               |

### Fragmented packets

Binary payloads larger than one datagram (`connect`, `profileInfo`) are split
into fragments. Each fragment's payload is:

| Type     | Field                                                   |
| -------- | ------------------------------------------------------- |
| `uint64` | Fragment id, the same for every fragment of one message |
| `uint32` | Fragment count, 1 to 100                                |
| `uint32` | Index of this fragment, starting at 0                   |
| bytes    | Up to 1024 bytes of the message                         |

The receiver keeps fragments per sender address and fragment id, and passes the
message on once every index has arrived. Incomplete messages are dropped after
about 5 seconds.

## Overview

### Hosting

A host that has opened its party to friends picks a random token and nonce, and
keeps sending `privRegister` with the token and `friendPublish` with the nonce
to the private masters every 5 seconds. Removing a friend changes both. The
master forgets both 15 seconds after the last refresh, so a host that stops
sending disappears on its own. A host that is online but not accepting joins
still sends `friendPublish` with `-` instead of a token, so friends see it as
online.

### Joining a friend

1. The joiner asks the masters about its friends with `friendLookup`. For a
   boiii-free friend who is hosting, a shared master answers `friendPresence`
   with the host's token and public endpoint. For an Oh-Boiii friend, a private
   master answers `friendOpen` with the host's nonce. The joiner signs it and
   sends `friendAsk`, which the master passes to the host as `partyAsk`. If the
   joiner is on the host's friends list, the host replies `partyAnswer` with the
   token, and only then does the joiner get `friendPresence`.
2. The joiner sends `privJoin` with that token. The master answers both sides
   with `privPeer`, telling each the other's public endpoint plus any LAN
   endpoints they reported.
3. Both sides send `punch` to every endpoint they were given, which opens a path
   through NAT. Whichever side receives a `punch` or `punchAck` first knows a
   working endpoint for the other.
4. The joiner sends `lobbyJoin` to that endpoint. The host answers with
   `lobbyHost`, carrying what the engine needs to join the host's lobby, or
   `lobbyGame` if the host is in a match without a joinable game lobby.
5. The joiner hands the `lobbyHost` details to the engine's lobby join. From
   then on the engine talks to the host with its own lobby packets.

If no endpoint answers within 12 seconds, the joiner asks the master again once.
If that also fails, it falls back to the friend's last known address, if there
is one.

### Joining a match from the server browser

The joiner queries the server with `getInfo`. If the reply has a non-empty
`lobby` key, the server is a player-hosted match, and the joiner sends
`lobbyJoin` with the token `match` straight to that address (no master, no
punching). Otherwise it connects to the server directly.

### Connecting to a server

When a player connects to a running match (directly or after a lobby join), the
joiner authenticates with `getchallenge`, `getChallengeResponse` and `connect`.
The server then tells every player the XUIDs of everyone else with `playerXuid`
and shares player profiles with `profileInfo`.

## Rendezvous packets (client and master)

The master only reacts to packets from the endpoint that sent them, so a host
can only refresh or publish its own entries. Clients ignore every packet in this
section unless it comes from a master server address they know.

### `privRegister` (host to master)

```
privRegister <token> [<lan endpoint>]
```

- **Sent**: every 5 seconds while the host's party is open to friends.
- **Effect**: creates or refreshes a session for `<token>` pointing at the
  sender's public endpoint. The optional LAN endpoint is stored as an extra
  address a joiner on the same network can try.
- **Master handling**: ignores the packet if another endpoint owns the token and
  refreshed it in the last 15 seconds. A LAN endpoint is kept only if it has a
  port from 1024 to 65535 and is either a private address (10/8, 172.16/12,
  192.168/16, 100.64/10, 25/8, 26/8) or on the sender's public IP. Replies with
  `privRegisterAck`.

### `privRegisterAck` (master to host)

```
privRegisterAck <endpoint>
```

- **Effect**: confirms the session exists. `<endpoint>` is the host's public
  endpoint as the master sees it. The host only advertises its token to friends
  after receiving this.

### `friendPublish` (client to master)

```
friendPublish 1 <friend code> -
friendPublish 2 <friend code> <nonce> proof
friendPublish 2 <friend code> - proof
```

- **Sent**: every 5 seconds. Version 1 goes to shared masters and version 2 to
  private ones, with a nonce while hosting and `-` otherwise. boiii-free clients
  send version 1 with their token while hosting. A private master drops that
  token.
- **Effect**: tells the master this friend code is online at the sender's
  endpoint, and whether its party is open.
- **Private master handling**: with `proof` at the end, and unless this endpoint
  has proven the friend code, replies `friendProve`. Older builds don't send
  `proof`. A friend code that is proven can't be taken over from another
  endpoint without a new proof, and not at all from another address. One that
  isn't can be taken over by a player who proves it.
- **Shared master handling**: with a token, the token must be a live session
  owned by the same endpoint. A friend code already published from a different
  endpoint in the last 15 seconds can't be taken over, unless the new packet has
  a token and the existing one doesn't.

### `friendProve` (private master to client) and `friendProof` (client to private master)

```
friendProve 1 <friend code> <challenge>
friendProof 1 <friend code> <challenge> <public key> <signature>
```

- **Effect**: shows the master that the friend code belongs to the sender.
- `<challenge>` is a token tied to the client's public endpoint, good for at
  least 30 seconds.
- `<signature>` is made with the private key over this text, hex. The lines are
  separated by a single line feed, with none at the end:

  ```
  Oh-Boiii: this player ID is mine
  <friend code>
  <challenge>
  ```

- **Client handling**: only answers a private master, and only for its own friend
  code.
- **Master handling**: the friend code must equal the hash of the public key. It
  stays proven until the player has been gone for 20 seconds.

### `friendLookup` (client to master)

```
friendLookup 1 <request id> <friend code>
friendLookup 1 <request id> <friend code> proof
```

- **Sent**: when the friends list refreshes, once per friend. All lookups of one
  refresh share a request id, which is a token.
- **Master handling**: a shared master replies with exactly one of
  `friendPresence`, `friendOnline` or `friendOffline`. A private one replies
  with `friendOpen`, `friendOnline` or `friendOffline`.
- **Proven friends**: the client sends `proof` to private masters. Their
  `friendOpen`, `friendOnline` and `friendPresence` then start with version 2
  instead of 1 if the friend code is proven. Without `proof`, a private master
  says that the party of a friend who isn't proven is closed.
- **Client handling**: asks the player before joining a friend who isn't proven,
  as joining shows them the player's address. Version 2 from a shared master is
  ignored. If a private master says a friend is proven, a party that isn't is
  ignored too.

### `friendOpen` (private master to client)

```
friendOpen 1 <request id> <friend code> <nonce>
```

- **Effect**: the friend's party is open. The client answers with `friendAsk`.

### `friendAsk` (client to private master) and `partyAsk` (private master to host)

```
friendAsk <version> <request id> <host friend code> <own friend code> <public key> <signature>
partyAsk 1 <ask id> <friend code> <public key> <signature>
```

- `<public key>` is the player's ECC public key in ANSI X9.63 form, hex.
- `<signature>` is made with the matching private key over this text, hex. The
  lines are separated by a single line feed, with none at the end:

  ```
  Oh-Boiii: let me join your open party
  <own friend code>
  <host friend code>
  <nonce>
  ```

- `<version>` is the one from `friendOpen`. The master only passes on version 2
  if the host is still proven, and answers with the same version.
- **Master handling**: passes the ask to the host if its party is open. The host
  isn't told the sender's address.
- **Host handling**: the friend code must be on the host's friends list and
  equal the hash of the public key, and the signature must fit the current
  nonce. Replies `partyAnswer`.

### `partyAnswer` (host to private master)

```
partyAnswer 1 <ask id> <token>
partyAnswer 1 <ask id> -
```

- **Effect**: with a token, the master sends the friend `friendPresence` with
  the token and the host's endpoint. With `-`, it sends `friendOnline`.
- **Master handling**: only accepted from the host's address, once, within 10
  seconds of the ask.

### `friendPresence` (master to client)

```
friendPresence 1 <request id> <friend code> <token> <endpoint>
```

- **Effect**: the friend is hosting a joinable party. `<token>` is used for
  `privJoin` and `<endpoint>` is the host's public endpoint, used as a fallback
  if punching fails.

### `friendOnline` and `friendOffline` (master to client)

```
friendOnline 1 <request id> <friend code>
friendOffline 1 <request id> <friend code>
```

- **Effect**: the friend is online without a party we can join, or not online at
  all. A client waits until every master has answered, for at most 2 seconds.
  Friends that no master called online by then count as offline.

### `privJoin` (joiner to master)

```
privJoin <token> [<lan endpoint>]
```

- **Sent**: when the joiner starts joining a friend, then every second until it
  has endpoints to try.
- **Master handling**: if the token is a live session not owned by the sender,
  sends `privPeer` to both the joiner and the host. Otherwise replies
  `privReject`.

### `privPeer` (master to host and joiner)

```
privPeer <token> <public endpoint> [<lan endpoint> ...]
```

- **Effect**: tells each side where to reach the other: the other side's public
  endpoint, then up to 2 LAN endpoints.
- **Handling**: the joiner adds the endpoints to the list it punches. The host,
  if the token is its own, punches the joiner's endpoints for 10 seconds. Each
  side punches at most 16 endpoints.

### `privReject` (master to joiner)

```
privReject <token> unavailable
```

- **Effect**: the host's session no longer exists. The joiner gives up punching
  straight away and moves to its fallback.

### `friendInvite` (client to master, master to client)

From the inviter to the master:

```
friendInvite 1 <invitee friend code> <inviter friend code> <inviter name>
```

From the master to the invitee:

```
friendInvite 1 <inviter friend code> <inviter name>
```

- **Sent**: when a player invites a friend. The inviter opens its party to
  friends first, so the invitee can join it.
- **Master handling**: both the inviter and the invitee must have published in
  the last 15 seconds, and the inviter's publication must come from the sender's
  endpoint. If so, it forwards the invite to the invitee's endpoint. Otherwise
  it replies `friendInviteFailed`.
- **Client handling**: shows the invite, lists the inviter for 5 minutes and
  refreshes presence. The invitee then joins through the normal friend join. The
  inviter only becomes a friend, who can join the invitee's party, if the
  invitee accepts by joining or adds them.

### `friendInviteFailed` (master to inviter)

```
friendInviteFailed <invitee friend code>
```

- **Effect**: the invitee isn't online, so the invite wasn't delivered.

## Peer packets (host and joiner)

### `punch` and `punchAck`

```
punch <token>
punchAck <token>
```

- **Sent**: the joiner sends `punch` to all its candidate endpoints every 250 ms
  while joining. The host does the same for the joiner's endpoints it got from
  `privPeer`.
- **Handling**: a side that receives `punch` with a token it is joining or
  hosting replies `punchAck` to the sender. When the joiner receives either
  packet with its token, the sender's address is a working endpoint for the
  host. The joiner stops punching and sends `lobbyJoin` there.

### `lobbyJoin` (joiner to host)

```
lobbyJoin <token> <xnaddr>
```

- `<token>` is the host's session token, or `match` when joining a match found
  in the server browser.
- `<xnaddr>` is the joiner's 37-byte engine address (`XNADDR`), hex encoded.
- **Sent**: once a working endpoint is known, or straight away for `match`. The
  joiner must already have its own party lobby, so it sends this from the
  multiplayer or zombies menu.
- **Host handling**:
  - Ignored unless the token is the host's current token (or `match` and the
    host has a joinable lobby), and the sender's address is usable: IPv4, port
    1024 or higher, and not 0.x.x.x or multicast. Loopback is allowed.
  - With `match`, a party in the menus only lets in a sender on the host's own
    network or VPN. Friends elsewhere have the token. A match lets in anyone.
  - Limited per address. A sender can't take the place of a member at another
    address, and only a few senders per address are remembered.
  - If the host is in a match with no game lobby to join, replies `lobbyGame`.
  - Otherwise it remembers that the joiner's `XNADDR` maps to the sender's
    endpoint, so the engine's later lobby packets reach the joiner, and replies
    `lobbyHost` describing its game lobby if it has one, or its party lobby
    otherwise.
- If the joiner gets no reply within 4 seconds, the join fails. For a `match`
  join to a server that advertised `lobby` as `game`, the joiner connects to the
  server directly instead.

### `lobbyHost` (host to joiner)

```
lobbyHost <token> <xuid> <xnaddr> <security id> <security key> <lobby> c:<mod>:<map>:<usermap id> <name>
```

| Field            | Meaning                                                                                                                      |
| ---------------- | ---------------------------------------------------------------------------------------------------------------------------- |
| `<token>`        | Echo of the `lobbyJoin` token.                                                                                               |
| `<xuid>`         | Host's XUID, hex.                                                                                                            |
| `<xnaddr>`       | Host's 37-byte `XNADDR`, hex.                                                                                                |
| `<security id>`  | 8-byte lobby security id, hex.                                                                                               |
| `<security key>` | 16-byte lobby security key, hex.                                                                                             |
| `<lobby>`        | `party` or `game`.                                                                                                           |
| `c:...`          | Content the joiner needs: mod publisher id, map name, usermap publisher id. Empty fields are left empty, for example `c:::`. |
| `<name>`         | Host's name, to the end of the packet.                                                                                       |

- **Joiner handling**:
  - Ignored unless it answers the joiner's pending `lobbyJoin` (same token, from
    the address it was sent to).
  - When joining a game lobby, if the host runs a different mod, the joiner
    skips the lobby and connects to the match directly.
  - The joiner checks it has the mod and usermap. If not, it offers to download
    them and rejoins once they are installed. If the loaded mod is different, it
    switches mods and rejoins.
  - Otherwise it maps the host's `XNADDR` to the host's endpoint and starts the
    engine's lobby join with the host's XUID, name, security id, key and
    address, into the host's party or game lobby.

### `lobbyGame` (host to joiner)

```
lobbyGame <token>
lobbyGame <token> <server endpoint>
lobbyGame <token> <session token>
lobbyGame <token> id-<friend code>
```

- **Effect**: the host is in a match but has no game lobby the joiner can enter.
  The joiner connects to the match directly instead. If the match is on another
  server, the host sends that server's endpoint. If it is in another player's
  match, it sends that player's session token, or their friend code if the token
  starts with `ob-`. The joiner then has to be let in by that player.

## Server packets

### `getInfo` and `infoResponse`

The standard server query. A player who isn't running a match leaves out `xuid`,
so nobody can find out which friend code belongs to an address by asking. Two
keys matter for lobbies:

- `lobby`: `party` or `game` when a player-hosted match can be joined through
  its lobby (send `lobbyJoin` with token `match`), empty otherwise. Dedicated
  servers always send it empty.
- `modId`: the server's mod, so a joiner can get the same mod before joining.

A server list that lists the server answers its `infoResponse` with
`listed <challenge> <address>`: the challenge from the list's `getinfo` and the
address the list saw the server at. A server behind a router learns its internet
address this way. It only believes a list that echoes the challenge it just sent.

### `getchallenge` (client to server)

```
getchallenge
```

- **Sent**: while the client is connecting to a server, every 3 seconds until it
  gets a challenge. A client with two local players sends it once and uses the
  challenge for both, because the server keeps one challenge per address.
- **Server handling**: replies `getChallengeResponse` with the challenge for
  that address. It is worked out from the address, a secret and the time, so the
  server keeps nothing until the player signs it. A challenge changes every 5
  minutes and the one before it stays valid, so each is good for 5 to 10
  minutes. Requests are limited per address.

### `getChallengeResponse` (server to client)

```
getChallengeResponse <32 bytes>
```

The payload is 32 raw bytes, not text. A server that uses hardware IDs adds
its offer after them.

- **Client handling**: ignored unless it comes from the server the client is
  connecting to. Stores the challenge and moves every connecting local client
  from the challenging state to the connecting state, which sends `connect`.

### `connect` (client to server, fragmented)

The reassembled message:

| Type    | Field                                                                  |
| ------- | ---------------------------------------------------------------------- |
| string  | The player's ECC public key                                            |
| string  | Signature of the 32-byte challenge, made with the matching private key |
| `int32` | Profile version                                                        |
| string  | Profile data                                                           |
| string  | The engine's connect info string                                       |
| string  | The player's hardware ID, sealed for this server. Empty if not asked   |
| string  | The server's IPv4 address as the player joined it, such as `192.0.2.1` |
| string  | Signature of the join message below                                    |
| string  | Proof of the network password. Empty if the server doesn't check one   |

The last four fields are optional, and each needs the ones before it. Older
clients stop after the info string or the hardware ID.

The join message is `Oh-Boiii: I am joining the server at`, a line feed, the
address, a line feed and the 32 challenge bytes. It ties the player's answer to
the server they meant to join. Without it, a server could ask for another
server's challenge, have a joining player sign it, and join that server as them.

The password proof is the SHA-256 of `Oh-Boiii: I know the network password`, a
line feed, the 32 challenge bytes, and 32 bytes of PBKDF2-SHA256 over the
password (salt `Oh-Boiii net_password`, 20000 rounds). A client sends it to a
server whose `net_password_hash` is `1`, and to one it joins without asking.

- **Server handling**:
  - Verifies the signature against the challenge for the sender's address. On
    failure it replies `error Bad signature`.
  - Verifies the join message's signature, then checks the address in it. The
    address is the server's if it is a home or company network address, one of
    the PC's own, one in `sv_publicAddress`, or the one a server list saw the
    server at (`listed`). If the server knows an internet address of its own and
    this isn't one, it refuses. `sv_joinProof` sets who needs a join message:
    nobody (0), players who sent one before (1, the default, kept in
    `boiii_players/user/join_proofs.txt`) or everyone (2).
  - If `net_password` is set, verifies the password proof.
  - Reads `xuid` from the info string. It must equal the hash of the public key,
    so a player can't claim someone else's XUID. Otherwise `error Bad XUID`.
  - Reads `name`. It must not be empty or contain `%`, `~` or characters outside
    printable ASCII. Otherwise `error Bad name`.
  - Stores the profile and lets the engine connect the player. Only if the
    engine took them, it sends the profile to the other players and theirs to
    the new one (`profileInfo`), then sends out XUIDs (`playerXuid`).

### `playerXuid` (server to clients)

| Type     | Field         |
| -------- | ------------- |
| `int32`  | Client number |
| `uint64` | XUID          |

- **Sent**: when a player connects. The server sends the new player's entry to
  every connected client, and sends the new player one packet per client already
  connected. Bots and the server's own local players are skipped.
- **Client handling**: only accepted from the server the client is connected to,
  and only when the client isn't running a server itself. Stores the XUID for
  that client number, which is how clients know the XUIDs of other players.

### `profileInfo` (server to clients, fragmented)

| Type     | Field           |
| -------- | --------------- |
| `uint64` | XUID            |
| `int32`  | Profile version |
| string   | Profile data    |

- **Sent**: when a player connects, to everyone, and to the new player for every
  profile the server already has.
- **Client handling**: only accepted from the connected server. Stores the
  profile for that XUID.
