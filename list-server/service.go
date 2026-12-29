package main

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"log/slog"
	"net/netip"
	"strconv"
	"strings"
	"time"
)

const (
	// Game servers send a heartbeat every 5 minutes, so one can go missing.
	serverLifetime = 12 * time.Minute
	// Players repeat their messages every 5 seconds.
	playerLifetime  = 20 * time.Second
	challengeWindow = 30 * time.Second
	askLifetime     = 10 * time.Second

	maxServers      = 8192
	maxServersPerIP = 64
	maxPlayers      = 50_000
	maxAsks         = 50_000
	maxProofLength  = 400
	maxNameLength   = 64
)

type gameServer struct {
	protocol int
	players  int
	slots    int
	seen     time.Time
}

// lobby is a match or party that friends can join through its token.
type lobby struct {
	public netip.AddrPort
	local  netip.AddrPort
	seen   time.Time
}

type presence struct {
	endpoint netip.AddrPort
	// nonce is what friends sign to ask for the token of an open party. It is
	// empty while the party is closed.
	nonce string
	seen  time.Time
}

// ask is a player waiting to hear whether a host lets them join.
type ask struct {
	from    netip.AddrPort
	host    netip.AddrPort
	hostID  uint64
	request string
	seen    time.Time
}

// service answers the game's list and friends packets. It is used from one
// goroutine only.
type service struct {
	send   func(to netip.AddrPort, packet []byte)
	log    *slog.Logger
	secret []byte

	servers map[netip.AddrPort]gameServer
	lobbies map[string]lobby
	players map[uint64]presence
	asks    map[string]ask
	scores  *scoreBook
	ghosts  ghostShelf

	packets  *limiter
	listings *limiter
	invites  *limiter
	asking   *limiter
	scoring  *limiter
	ghosting *limiter
	proving  *limiter
}

func newService(send func(netip.AddrPort, []byte), log *slog.Logger) *service {
	secret := make([]byte, 32)
	rand.Read(secret)
	return &service{
		send:    send,
		log:     log,
		secret:  secret,
		servers: map[netip.AddrPort]gameServer{},
		lobbies: map[string]lobby{},
		players: map[uint64]presence{},
		asks:    map[string]ask{},
		scores:  newScoreBook(),

		packets: newLimiter(100, 400),
		// A list reply is far larger than its request, so without a tight
		// limit it could be used to flood someone else.
		listings: newLimiter(2, 10),
		invites:  newLimiter(0.5, 10),
		// The host checks a signature for these.
		asking:  newLimiter(5, 60),
		scoring: newLimiter(5, 60),
		// A ghost takes one packet for each of its parts
		ghosting: newLimiter(20, 100),
		// Checking a signature is the only slow thing the server does itself
		proving: newLimiter(0.2, 10),
	}
}

func (s *service) handle(from netip.AddrPort, packet []byte, now time.Time) {
	if !from.Addr().Is4() || from.Port() == 0 || !s.packets.allow(from.Addr(), now) {
		return
	}
	command, payload, ok := parsePacket(packet)
	if !ok {
		return
	}
	switch command {
	case "heartbeat":
		s.heartbeat(from, payload, now)
	case "inforesponse":
		s.infoResponse(from, payload, now)
	case "getservers":
		s.getServers(from, payload, now)
	case "privregister":
		s.registerLobby(from, payload, now)
	case "privjoin":
		s.joinLobby(from, payload, now)
	case "friendpublish":
		s.publishPlayer(from, payload, now)
	case "friendlookup":
		s.lookUpPlayer(from, payload, now)
	case "friendask":
		s.askHost(from, payload, now)
	case "partyanswer":
		s.answerAsk(from, payload, now)
	case "friendinvite":
		s.invitePlayer(from, payload, now)
	case "scorehello", "scoretop", "scoreplayers", "scorestart", "scoresubmit":
		s.handleScores(from, command, payload, now)
	case "ghostget", "ghostoffer", "ghostpart":
		s.handleGhosts(from, command, payload, now)
	}
}

func (s *service) reply(to netip.AddrPort, command string, fields ...string) {
	s.send(to, []byte("\xff\xff\xff\xff"+command+" "+strings.Join(fields, " ")))
}

// challenge is derived from the address, so nothing has to be remembered for
// a heartbeat until its sender proves it can receive packets there.
func (s *service) challenge(to netip.AddrPort, window int64) string {
	mac := hmac.New(sha256.New, s.secret)
	mac.Write([]byte(to.String()))
	binary.Write(mac, binary.BigEndian, window)
	return hex.EncodeToString(mac.Sum(nil)[:8])
}

func (s *service) heartbeat(from netip.AddrPort, payload string, now time.Time) {
	if strings.TrimSpace(payload) == gameName {
		s.reply(from, "getinfo", s.challenge(from, now.Unix()/int64(challengeWindow.Seconds())))
	}
}

func (s *service) infoResponse(from netip.AddrPort, payload string, now time.Time) {
	info := parseInfo(payload)
	window := now.Unix() / int64(challengeWindow.Seconds())
	answer := []byte(info["challenge"])
	if !hmac.Equal(answer, []byte(s.challenge(from, window))) &&
		!hmac.Equal(answer, []byte(s.challenge(from, window-1))) {
		return
	}
	protocol, err := strconv.Atoi(info["protocol"])
	if err != nil || info["gamename"] != gameName {
		return
	}

	_, known := s.servers[from]
	if !known && !s.hasRoomFor(from.Addr()) {
		s.log.Warn("server refused, too many listed", "server", from)
		return
	}
	players, _ := strconv.Atoi(info["clients"])
	slots, _ := strconv.Atoi(info["sv_maxclients"])
	s.servers[from] = gameServer{protocol: protocol, players: players, slots: slots, seen: now}
	if !known {
		s.log.Info("server listed", "server", from, "total", len(s.servers))
	}
}

func (s *service) hasRoomFor(ip netip.Addr) bool {
	if len(s.servers) >= maxServers {
		return false
	}
	sameIP := 0
	for address := range s.servers {
		if address.Addr() == ip {
			sameIP++
		}
	}
	return sameIP < maxServersPerIP
}

func (s *service) getServers(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) < 2 || fields[0] != gameName || !s.listings.allow(from.Addr(), now) {
		return
	}
	protocol, err := strconv.Atoi(fields[1])
	if err != nil {
		return
	}
	var full, empty bool
	for _, option := range fields[2:] {
		full = full || option == "full"
		empty = empty || option == "empty"
	}

	var listed []netip.AddrPort
	for address, server := range s.servers {
		if server.protocol != protocol ||
			(!empty && server.players == 0) ||
			(!full && server.slots > 0 && server.players >= server.slots) {
			continue
		}
		listed = append(listed, address)
	}
	for _, packet := range buildServerList(listed) {
		s.send(from, packet)
	}
}

// ownedByOther stops someone taking over a live entry from another address.
// The port may change, because routers do that.
func ownedByOther(owner, from netip.AddrPort) bool {
	return owner.IsValid() && owner.Addr() != from.Addr()
}

func localField(fields []string, index int) netip.AddrPort {
	if len(fields) <= index {
		return netip.AddrPort{}
	}
	return parseLocalEndpoint(fields[index])
}

func (s *service) registerLobby(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) == 0 || !validToken(fields[0]) {
		return
	}
	existing, known := s.lobbies[fields[0]]
	if ownedByOther(existing.public, from) || (!known && len(s.lobbies) >= maxPlayers) {
		return
	}
	s.lobbies[fields[0]] = lobby{public: from, local: localField(fields, 1), seen: now}
	s.reply(from, "privRegisterAck", from.String())
}

// joinLobby introduces the two players, so both can open their router to the
// other at the same time.
func (s *service) joinLobby(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) == 0 || !validToken(fields[0]) {
		return
	}
	host, open := s.lobbies[fields[0]]
	if !open || now.Sub(host.seen) > playerLifetime {
		s.reply(from, "privReject", fields[0])
		return
	}
	forJoiner := []string{fields[0], host.public.String()}
	forHost := []string{fields[0], from.String()}
	// Home network addresses are only of use, and only shown, to a player
	// behind the same router.
	if host.public.Addr() == from.Addr() {
		if host.local.IsValid() {
			forJoiner = append(forJoiner, host.local.String())
		}
		if local := localField(fields, 1); local.IsValid() {
			forHost = append(forHost, local.String())
		}
	}
	s.reply(from, "privPeer", forJoiner...)
	s.reply(host.public, "privPeer", forHost...)
}

func parseID(text string) (uint64, bool) {
	id, err := strconv.ParseUint(text, 10, 64)
	return id, err == nil && id != 0
}

// publishPlayer keeps a player online. Version 1, from older builds, carries the
// party's token instead of a nonce. That token isn't kept, so those players
// show as online with a closed party.
func (s *service) publishPlayer(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) < 3 || (fields[0] != "1" && fields[0] != "2") {
		return
	}
	id, ok := parseID(fields[1])
	nonce := fields[2]
	if nonce == "-" || fields[0] == "1" {
		nonce = ""
	} else if !validToken(nonce) {
		return
	}
	existing, known := s.players[id]
	if !ok || ownedByOther(existing.endpoint, from) || (!known && len(s.players) >= maxPlayers) {
		return
	}
	s.players[id] = presence{endpoint: from, nonce: nonce, seen: now}
}

func (s *service) online(id uint64, now time.Time) (presence, bool) {
	player, known := s.players[id]
	return player, known && now.Sub(player.seen) <= playerLifetime
}

func (s *service) lookUpPlayer(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) < 3 || fields[0] != "1" || !validToken(fields[1]) {
		return
	}
	id, ok := parseID(fields[2])
	if !ok {
		return
	}
	request, idText := fields[1], strconv.FormatUint(id, 10)
	player, online := s.online(id, now)
	switch {
	case !online:
		s.reply(from, "friendOffline", "1", request, idText)
	case player.nonce == "":
		s.reply(from, "friendOnline", "1", request, idText)
	default:
		s.reply(from, "friendOpen", "1", request, idText, player.nonce)
	}
}

// askHost passes on a player's wish to join an open party. The host gets their
// ID and a signature that proves it, but not their address.
func (s *service) askHost(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) != 6 || fields[0] != "1" || !validToken(fields[1]) || !s.asking.allow(from.Addr(), now) {
		return
	}
	hostID, hostOK := parseID(fields[2])
	asker, askerOK := parseID(fields[3])
	key, signature := fields[4], fields[5]
	if !hostOK || !askerOK || !validProof(key) || !validProof(signature) || len(s.asks) >= maxAsks {
		return
	}
	host, online := s.online(hostID, now)
	if !online || host.nonce == "" {
		return
	}
	id := rand.Text()
	s.asks[id] = ask{from: from, host: host.endpoint, hostID: hostID, request: fields[1], seen: now}
	s.reply(host.endpoint, "partyAsk", "1", id, strconv.FormatUint(asker, 10), key, signature)
}

func validProof(text string) bool {
	if len(text) == 0 || len(text) > maxProofLength {
		return false
	}
	_, err := hex.DecodeString(text)
	return err == nil
}

// answerAsk gives a friend the host's token and address, once the host agrees.
func (s *service) answerAsk(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) != 3 || fields[0] != "1" {
		return
	}
	id, token := fields[1], fields[2]
	waiting, known := s.asks[id]
	if !known || waiting.host.Addr() != from.Addr() || (token != "-" && !validToken(token)) {
		return
	}
	delete(s.asks, id)
	if now.Sub(waiting.seen) > askLifetime {
		return
	}
	hostID := strconv.FormatUint(waiting.hostID, 10)
	if token == "-" {
		s.reply(waiting.from, "friendOnline", "1", waiting.request, hostID)
		return
	}
	s.reply(waiting.from, "friendPresence", "1", waiting.request, hostID, token, from.String())
}

func cleanName(name string) string {
	name = strings.Map(func(r rune) rune {
		if r < ' ' || r == 0x7f {
			return -1
		}
		return r
	}, strings.ToValidUTF8(name, ""))
	if len(name) > maxNameLength {
		name = strings.ToValidUTF8(name[:maxNameLength], "")
	}
	return strings.TrimSpace(name)
}

func (s *service) invitePlayer(from netip.AddrPort, payload string, now time.Time) {
	fields := strings.SplitN(payload, " ", 4)
	if len(fields) != 4 || fields[0] != "1" || !s.invites.allow(from.Addr(), now) {
		return
	}
	target, targetOK := parseID(fields[1])
	sender, senderOK := parseID(fields[2])
	name := cleanName(fields[3])
	if !targetOK || !senderOK || name == "" {
		return
	}
	self, selfOnline := s.online(sender, now)
	if !selfOnline || ownedByOther(self.endpoint, from) {
		return
	}
	player, online := s.online(target, now)
	if !online {
		s.reply(from, "friendInviteFailed", strconv.FormatUint(target, 10))
		return
	}
	s.reply(player.endpoint, "friendInvite", "1", strconv.FormatUint(sender, 10), name)
}

func (s *service) expire(now time.Time) {
	for address, server := range s.servers {
		if now.Sub(server.seen) > serverLifetime {
			delete(s.servers, address)
			s.log.Info("server gone", "server", address, "total", len(s.servers))
		}
	}
	for token, l := range s.lobbies {
		if now.Sub(l.seen) > playerLifetime {
			delete(s.lobbies, token)
		}
	}
	for id, player := range s.players {
		if now.Sub(player.seen) > playerLifetime {
			delete(s.players, id)
		}
	}
	for id, waiting := range s.asks {
		if now.Sub(waiting.seen) > askLifetime {
			delete(s.asks, id)
		}
	}
	s.ghosts.expire(now)
	s.ghosting.expire(now)
	s.packets.expire(now)
	s.listings.expire(now)
	s.invites.expire(now)
	s.asking.expire(now)
	s.scoring.expire(now)
	s.proving.expire(now)
}
