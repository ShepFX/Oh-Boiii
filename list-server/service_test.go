package main

import (
	"context"
	"crypto/ecdsa"
	"crypto/rand"
	"crypto/sha512"
	"encoding/binary"
	"fmt"
	"log/slog"
	"net"
	"net/netip"
	"slices"
	"strings"
	"testing"
	"time"
)

type sent struct {
	to   netip.AddrPort
	text string
}

type harness struct {
	*service
	t   *testing.T
	now time.Time
	out []sent
}

func newHarness(t *testing.T) *harness {
	h := &harness{t: t, now: time.Unix(1_800_000_000, 0)}
	h.service = newService(func(to netip.AddrPort, packet []byte) {
		h.out = append(h.out, sent{to, string(packet)})
	}, slog.New(slog.DiscardHandler))
	return h
}

func addr(text string) netip.AddrPort { return netip.MustParseAddrPort(text) }

// packet delivers one packet and returns what the service sent because of it.
func (h *harness) packet(from, body string) []sent {
	h.out = nil
	h.handle(addr(from), []byte("\xff\xff\xff\xff"+body), h.now)
	return h.out
}

func (h *harness) expect(got []sent, want ...sent) {
	h.t.Helper()
	for i := range want {
		want[i].text = "\xff\xff\xff\xff" + want[i].text
	}
	if !slices.Equal(got, want) {
		h.t.Fatalf("sent %+v, want %+v", got, want)
	}
}

func infoReply(challenge string, protocol, clients, slots int) string {
	return fmt.Sprintf("infoResponse\n\\challenge\\%s\\gamename\\T7\\hostname\\A server\\clients\\%d\\sv_maxclients\\%d\\protocol\\%d",
		challenge, clients, slots, protocol)
}

func (h *harness) register(from string, protocol, clients, slots int) {
	h.t.Helper()
	out := h.packet(from, "heartbeat T7")
	if len(out) != 1 {
		h.t.Fatalf("heartbeat got %d replies", len(out))
	}
	challenge, ok := strings.CutPrefix(out[0].text, "\xff\xff\xff\xffgetinfo ")
	if !ok {
		h.t.Fatalf("heartbeat got %q", out[0].text)
	}
	h.packet(from, infoReply(challenge, protocol, clients, slots))
}

func (h *harness) list(from, request string) []string {
	h.t.Helper()
	var servers []string
	out := h.packet(from, request)
	for i, reply := range out {
		part, last := parseServerList([]byte(reply.text))
		if last != (i == len(out)-1) {
			h.t.Fatalf("packet %d of %d: last = %v", i+1, len(out), last)
		}
		if len(reply.text) > maxPacket {
			h.t.Fatalf("packet of %d bytes", len(reply.text))
		}
		for _, server := range part {
			servers = append(servers, server.String())
		}
	}
	slices.Sort(servers)
	return servers
}

const viewer = "203.0.113.200:3074"

func TestServerIsListedOnlyAfterAnsweringItsChallenge(t *testing.T) {
	h := newHarness(t)
	h.packet("203.0.113.1:27017", infoReply("0123456789abcdef", 8, 0, 18))
	if got := h.list(viewer, "getservers T7 8 full empty"); len(got) != 0 {
		t.Fatalf("forged server listed: %v", got)
	}
	h.register("203.0.113.1:27017", 8, 0, 18)
	if got := h.list(viewer, "getservers T7 8 full empty"); !slices.Equal(got, []string{"203.0.113.1:27017"}) {
		t.Fatalf("listed %v", got)
	}
}

func TestListedServerHearsItsAddress(t *testing.T) {
	h := newHarness(t)
	out := h.packet("198.51.100.1:27017", "heartbeat T7")
	challenge := strings.TrimPrefix(out[0].text, "\xff\xff\xff\xffgetinfo ")
	h.expect(h.packet("198.51.100.1:27017", infoReply(challenge, 8, 0, 18)),
		sent{addr("198.51.100.1:27017"), "listed " + challenge + " 198.51.100.1:27017"})
	h.expect(h.packet("198.51.100.1:27017", infoReply("wrong", 8, 0, 18)))
}

func TestChallengeBelongsToOneAddress(t *testing.T) {
	h := newHarness(t)
	out := h.packet("203.0.113.1:27017", "heartbeat T7")
	challenge := strings.TrimPrefix(out[0].text, "\xff\xff\xff\xffgetinfo ")
	h.packet("203.0.113.2:27017", infoReply(challenge, 8, 0, 18))
	h.now = h.now.Add(3 * challengeWindow)
	h.packet("203.0.113.1:27017", infoReply(challenge, 8, 0, 18))
	if len(h.servers) != 0 {
		t.Fatalf("listed %v", h.servers)
	}
}

func TestListFilters(t *testing.T) {
	h := newHarness(t)
	h.register("203.0.113.1:27017", 8, 0, 18)
	h.register("203.0.113.2:27017", 8, 5, 18)
	h.register("203.0.113.3:27017", 8, 18, 18)
	h.register("203.0.113.4:27017", 7, 5, 18)
	for request, want := range map[string][]string{
		"getservers T7 8 full empty": {"203.0.113.1:27017", "203.0.113.2:27017", "203.0.113.3:27017"},
		"getservers T7 8 full":       {"203.0.113.2:27017", "203.0.113.3:27017"},
		"getservers T7 8 empty":      {"203.0.113.1:27017", "203.0.113.2:27017"},
		"getservers T7 7":            {"203.0.113.4:27017"},
		"getservers IW4 8 empty":     nil,
	} {
		if got := h.list(viewer, request); !slices.Equal(got, want) {
			t.Errorf("%s: got %v, want %v", request, got, want)
		}
	}
}

func TestLongListIsSplitWithoutLoss(t *testing.T) {
	h := newHarness(t)
	for i := range 500 {
		h.register(fmt.Sprintf("198.51.%d.%d:27017", i/250, i%250+1), 8, 0, 18)
	}
	if got := h.list(viewer, "getservers T7 8 full empty"); len(slices.Compact(got)) != 500 {
		t.Fatalf("listed %d servers", len(got))
	}
}

func TestQuietServerIsDropped(t *testing.T) {
	h := newHarness(t)
	h.register("203.0.113.1:27017", 8, 0, 18)
	h.now = h.now.Add(serverLifetime)
	h.expire(h.now)
	if len(h.servers) != 1 {
		t.Fatal("dropped too early")
	}
	h.now = h.now.Add(time.Second)
	h.expire(h.now)
	if len(h.servers) != 0 {
		t.Fatal("still listed")
	}
}

func TestServersPerAddressAreCapped(t *testing.T) {
	h := newHarness(t)
	for i := range maxServersPerIP + 5 {
		h.register(fmt.Sprintf("203.0.113.1:%d", 27017+i), 8, 0, 18)
	}
	if len(h.servers) != maxServersPerIP {
		t.Fatalf("listed %d", len(h.servers))
	}
}

func TestListRequestsAreLimitedPerAddress(t *testing.T) {
	h := newHarness(t)
	answered := 0
	for range 50 {
		answered += len(h.packet(viewer, "getservers T7 8 full empty"))
	}
	if answered != 10 {
		t.Fatalf("answered %d", answered)
	}
	if len(h.packet("203.0.113.201:3074", "getservers T7 8 full empty")) != 1 {
		t.Fatal("another player was limited too")
	}
	h.now = h.now.Add(time.Second)
	if len(h.packet(viewer, "getservers T7 8 full empty")) != 1 {
		t.Fatal("allowance did not come back")
	}
}

const (
	host  = "203.0.113.10:3074"
	guest = "203.0.113.20:3074"
	token = "0123456789abcdef"
	nonce = "fedcba9876543210"
)

func TestJoinIntroducesBothPlayers(t *testing.T) {
	h := newHarness(t)
	h.expect(h.packet(guest, "privJoin "+token), sent{addr(guest), "privReject " + token})
	h.expect(h.packet(host, "privRegister "+token+" 192.168.1.5:3074"), sent{addr(host), "privRegisterAck " + host})
	h.expect(h.packet(guest, "privJoin "+token+" 192.168.1.9:3074"),
		sent{addr(guest), "privPeer " + token + " " + host},
		sent{addr(host), "privPeer " + token + " " + guest})

	sameRouter := "203.0.113.10:4000"
	h.expect(h.packet(sameRouter, "privJoin "+token+" 192.168.1.9:3074"),
		sent{addr(sameRouter), "privPeer " + token + " " + host + " 192.168.1.5:3074"},
		sent{addr(host), "privPeer " + token + " " + sameRouter + " 192.168.1.9:3074"})
}

func TestLocalAddressMustBePrivate(t *testing.T) {
	h := newHarness(t)
	h.packet(host, "privRegister "+token+" 8.8.8.8:3074")
	h.expect(h.packet("203.0.113.10:4000", "privJoin "+token+" 1.1.1.1:3074"),
		sent{addr("203.0.113.10:4000"), "privPeer " + token + " " + host},
		sent{addr(host), "privPeer " + token + " 203.0.113.10:4000"})
}

func TestLiveEntriesCannotBeTakenOver(t *testing.T) {
	h := newHarness(t)
	h.packet(host, "privRegister "+token)
	h.packet(host, "friendPublish 2 42 "+nonce)
	h.expect(h.packet(guest, "privRegister "+token))
	h.packet(guest, "friendPublish 2 42 -")
	h.expect(h.packet(guest, "friendLookup 1 aaaaaaaa 42 proof"),
		sent{addr(guest), "friendOpen 1 aaaaaaaa 42 " + nonce})
}

func TestFriendLookup(t *testing.T) {
	h := newHarness(t)
	lookup := func() []sent { return h.packet(guest, "friendLookup 1 aaaaaaaa 42 proof") }
	h.expect(lookup(), sent{addr(guest), "friendOffline 1 aaaaaaaa 42"})
	h.packet(host, "friendPublish 2 42 -")
	h.expect(lookup(), sent{addr(guest), "friendOnline 1 aaaaaaaa 42"})
	h.packet(host, "friendPublish 2 42 "+nonce)
	h.expect(lookup(), sent{addr(guest), "friendOpen 1 aaaaaaaa 42 " + nonce})
	h.now = h.now.Add(playerLifetime + time.Second)
	h.expect(lookup(), sent{addr(guest), "friendOffline 1 aaaaaaaa 42"})
}

func TestOnlyTheHostGivesOutItsAddress(t *testing.T) {
	h := newHarness(t)
	const askFriend = "friendAsk 1 aaaaaaaa 42 7 c0de 5169"
	h.expect(h.packet(guest, askFriend))
	h.packet(host, "friendPublish 2 42 -")
	h.expect(h.packet(guest, askFriend))
	h.packet(host, "friendPublish 2 42 "+nonce)

	ask := func() string {
		t.Helper()
		packets := h.packet(guest, askFriend)
		if len(packets) != 1 || packets[0].to != addr(host) {
			t.Fatalf("got %v", packets)
		}
		fields := strings.Fields(strings.TrimPrefix(packets[0].text, "\xff\xff\xff\xff"))
		if len(fields) != 6 || fields[0] != "partyAsk" || strings.Join(fields[3:], " ") != "7 c0de 5169" {
			t.Fatalf("got %q", packets[0].text)
		}
		return fields[2]
	}

	id := ask()
	h.expect(h.packet("203.0.113.99:3074", "partyAnswer 1 "+id+" "+token))
	h.expect(h.packet(host, "partyAnswer 1 "+id+" -"), sent{addr(guest), "friendOnline 1 aaaaaaaa 42"})
	h.expect(h.packet(host, "partyAnswer 1 "+id+" "+token))

	id = ask()
	h.expect(h.packet(host, "partyAnswer 1 "+id+" "+token),
		sent{addr(guest), "friendPresence 1 aaaaaaaa 42 " + token + " " + host})

	id = ask()
	h.now = h.now.Add(askLifetime + time.Second)
	h.expect(h.packet(host, "partyAnswer 1 "+id+" "+token))
	ask()
	h.now = h.now.Add(askLifetime + time.Second)
	h.expire(h.now)
	if len(h.asks) != 0 {
		t.Fatal("kept an old ask")
	}
}

func TestOlderBuildsShowAsOnlineOnly(t *testing.T) {
	h := newHarness(t)
	h.packet(host, "friendPublish 1 42 "+token+" 192.168.1.5:3074")
	h.expect(h.packet(guest, "friendLookup 1 aaaaaaaa 42"), sent{addr(guest), "friendOnline 1 aaaaaaaa 42"})
	h.expect(h.packet(guest, "friendAsk 1 aaaaaaaa 42 7 c0de 5169"))
}

func TestMalformedAsksAreIgnored(t *testing.T) {
	h := newHarness(t)
	h.packet(host, "friendPublish 2 42 "+nonce)
	for _, ask := range []string{"1 aaaaaaaa 42 7 c0de", "1 aaaaaaaa 42 7 nothex 5169", "1 aaaaaaaa 42 0 c0de 5169",
		"1 aaaaaaaa 42 7 c0de " + strings.Repeat("ab", maxProofLength), "1 short 42 7 c0de 5169"} {
		h.expect(h.packet(guest, "friendAsk "+ask))
	}
}

// challengeOf publishes a player as a current build does and returns what the
// server asks them to sign, if anything.
func (h *harness) challengeOf(from string, p player, nonce string) string {
	h.t.Helper()
	id := playerID(p.public)
	out := h.packet(from, fmt.Sprintf("friendPublish 2 %d %s proof", id, nonce))
	if len(out) == 0 {
		return ""
	}
	challenge, ok := strings.CutPrefix(out[0].text, fmt.Sprintf("\xff\xff\xff\xfffriendProve 1 %d ", id))
	if !ok || len(out) != 1 || out[0].to != addr(from) {
		h.t.Fatalf("got %+v", out)
	}
	return challenge
}

func (h *harness) prove(from string, id uint64, p player, challenge string) {
	h.t.Helper()
	hash := sha512.Sum512([]byte(identityMessage(id, challenge)))
	signature, err := ecdsa.SignASN1(rand.Reader, p.private, hash[:])
	if err != nil {
		h.t.Fatal(err)
	}
	h.expect(h.packet(from, fmt.Sprintf("friendProof 1 %d %s %x %x", id, challenge, p.public, signature)))
}

func (h *harness) expectLookup(id uint64, extra, want string) {
	h.t.Helper()
	h.expect(h.packet(guest, fmt.Sprintf("friendLookup 1 aaaaaaaa %d%s", id, extra)), sent{addr(guest), want})
}

const impostor = "203.0.113.66:3074"

func TestProvenPlayer(t *testing.T) {
	h := newHarness(t)
	p := newPlayer(t)
	id := playerID(p.public)
	challenge := h.challengeOf(host, p, nonce)
	// Until then, only a build that warns hears about the party
	h.expectLookup(id, " proof", fmt.Sprintf("friendOpen 1 aaaaaaaa %d %s", id, nonce))
	h.expectLookup(id, "", fmt.Sprintf("friendOnline 1 aaaaaaaa %d", id))
	h.expect(h.packet(guest, fmt.Sprintf("friendAsk 2 aaaaaaaa %d 7 c0de 5169", id)))

	h.prove(host, id, p, challenge)
	h.expectLookup(id, " proof", fmt.Sprintf("friendOpen 2 aaaaaaaa %d %s", id, nonce))
	h.expectLookup(id, "", fmt.Sprintf("friendOpen 1 aaaaaaaa %d %s", id, nonce))
	if again := h.challengeOf(host, p, "-"); again != "" {
		t.Fatal("asked for a second proof")
	}
	h.expectLookup(id, " proof", fmt.Sprintf("friendOnline 2 aaaaaaaa %d", id))
	h.challengeOf(host, p, nonce)

	for _, version := range []string{"1", "2"} {
		for answer, want := range map[string]string{"-": "friendOnline %s aaaaaaaa %d", token: "friendPresence %s aaaaaaaa %d " + token + " " + host} {
			packets := h.packet(guest, fmt.Sprintf("friendAsk %s aaaaaaaa %d 7 c0de 5169", version, id))
			if len(packets) != 1 {
				t.Fatalf("got %v", packets)
			}
			ask := strings.Fields(packets[0].text)[2]
			h.expect(h.packet(host, "partyAnswer 1 "+ask+" "+answer), sent{addr(guest), fmt.Sprintf(want, version, id)})
		}
	}
}

func TestImpostorCannotProveAnID(t *testing.T) {
	h := newHarness(t)
	owner, other := newPlayer(t), newPlayer(t)
	id := playerID(owner.public)
	challenge := h.challengeOf(impostor, owner, nonce)
	unproven := func() {
		t.Helper()
		h.expectLookup(id, " proof", fmt.Sprintf("friendOpen 1 aaaaaaaa %d %s", id, nonce))
	}

	h.prove(impostor, id, other, challenge)
	unproven()
	// The right key next to a signature made with another one
	hash := sha512.Sum512([]byte(identityMessage(id, challenge)))
	signature, _ := ecdsa.SignASN1(rand.Reader, other.private, hash[:])
	h.packet(impostor, fmt.Sprintf("friendProof 1 %d %s %x %x", id, challenge, owner.public, signature))
	unproven()
	// What the owner signed for their own address, sent from another one
	hash = sha512.Sum512([]byte(identityMessage(id, h.challengeOf(host, owner, nonce))))
	signature, _ = ecdsa.SignASN1(rand.Reader, owner.private, hash[:])
	h.packet(impostor, fmt.Sprintf("friendProof 1 %d %s %x %x", id, h.challengeOf(host, owner, nonce), owner.public, signature))
	unproven()
	h.now = h.now.Add(3 * challengeWindow)
	h.challengeOf(impostor, owner, nonce)
	h.prove(impostor, id, owner, challenge)
	unproven()
}

func TestOwnerTakesTheirIDBack(t *testing.T) {
	h := newHarness(t)
	p := newPlayer(t)
	id := playerID(p.public)
	h.challengeOf(impostor, p, nonce)
	h.prove(host, id, p, h.challengeOf(host, p, "-"))
	h.expectLookup(id, " proof", fmt.Sprintf("friendOnline 2 aaaaaaaa %d", id))

	// And then nobody gets it from them, with or without a proof
	if h.challengeOf(impostor, p, nonce) != "" {
		t.Fatal("offered a live ID to someone else")
	}
	h.packet(impostor, fmt.Sprintf("friendPublish 2 %d %s", id, nonce))
	h.expectLookup(id, " proof", fmt.Sprintf("friendOnline 2 aaaaaaaa %d", id))
}

func TestNewPortNeedsANewProof(t *testing.T) {
	h := newHarness(t)
	p := newPlayer(t)
	id := playerID(p.public)
	h.prove(host, id, p, h.challengeOf(host, p, "-"))
	const moved = "203.0.113.10:4000"
	challenge := h.challengeOf(moved, p, nonce)
	h.expectLookup(id, " proof", fmt.Sprintf("friendOnline 2 aaaaaaaa %d", id))
	h.prove(moved, id, p, challenge)
	h.challengeOf(moved, p, nonce)
	h.expectLookup(id, " proof", fmt.Sprintf("friendOpen 2 aaaaaaaa %d %s", id, nonce))

	h.now = h.now.Add(playerLifetime + time.Second)
	h.expire(h.now)
	if h.challengeOf(moved, p, nonce) == "" {
		t.Fatal("remembered a proof after the player left")
	}
}

func TestProofsAreLimitedPerAddress(t *testing.T) {
	h := newHarness(t)
	proven := 0
	for range 30 {
		p := newPlayer(t)
		h.prove(host, playerID(p.public), p, h.challengeOf(host, p, "-"))
		if h.players[playerID(p.public)].proven {
			proven++
		}
	}
	if proven != 10 {
		t.Fatalf("checked %d", proven)
	}
}

func TestInvite(t *testing.T) {
	h := newHarness(t)
	h.expect(h.packet(guest, "friendInvite 1 42 7 Someone"))
	h.packet(guest, "friendPublish 2 7 -")
	h.expect(h.packet(guest, "friendInvite 1 42 7 Someone"), sent{addr(guest), "friendInviteFailed 42"})
	h.packet(host, "friendPublish 2 42 -")
	h.expect(h.packet(guest, "friendInvite 1 42 7 Some\none Else"), sent{addr(host), "friendInvite 1 7 Someone Else"})
	h.expect(h.packet("203.0.113.99:3074", "friendInvite 1 42 7 Impostor"))
}

func FuzzHandle(f *testing.F) {
	for _, seed := range []string{"heartbeat T7", "getservers T7 8 full empty", "infoResponse\n\\challenge\\x",
		"privRegister " + token + " 192.168.1.5:3074", "friendInvite 1 42 7 name",
		"friendPublish 2 42 " + nonce + " proof", "friendProof 1 42 0123456789abcdef 04 30", "friendAsk 1 aaaaaaaa 42 7 c0de 5169", "partyAnswer 1 x -", "\\", " ", ""} {
		f.Add([]byte("\xff\xff\xff\xff" + seed))
	}
	f.Fuzz(func(t *testing.T, packet []byte) {
		h := newHarness(t)
		h.handle(addr(host), packet, h.now)
	})
}

// Plays a game server and a player over real sockets.
func TestOverTheNetwork(t *testing.T) {
	conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	target := conn.LocalAddr().String()
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- serveOn(ctx, conn, slog.New(slog.DiscardHandler), newScoreBook(), ghostShelf{}) }()

	game, err := net.Dial("udp4", target)
	if err != nil {
		t.Fatal(err)
	}
	defer game.Close()
	game.SetDeadline(time.Now().Add(5 * time.Second))
	fmt.Fprint(game, "\xff\xff\xff\xffheartbeat T7")
	buffer := make([]byte, 2048)
	size, err := game.Read(buffer)
	if err != nil {
		t.Fatal(err)
	}
	challenge := strings.TrimPrefix(string(buffer[:size]), "\xff\xff\xff\xffgetinfo ")
	fmt.Fprint(game, "\xff\xff\xff\xff"+infoReply(challenge, 8, 0, 18))

	servers, err := queryServers(target)
	if err != nil || len(servers) != 1 || servers[0].String() != game.LocalAddr().String() {
		t.Fatalf("got %v, %v", servers, err)
	}
	cancel()
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

func TestListWireFormat(t *testing.T) {
	packets := buildServerList([]netip.AddrPort{addr("1.2.3.4:27017")})
	want := "\xff\xff\xff\xffgetserversResponse\n\\\x01\x02\x03\x04" +
		string(binary.BigEndian.AppendUint16(nil, 27017)) + "\\EOT\x00\x00\x00"
	if len(packets) != 1 || string(packets[0]) != want {
		t.Fatalf("got %q", packets)
	}
}
