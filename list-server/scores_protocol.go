package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/hmac"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"net/netip"
	"strconv"
	"strings"
	"time"
)

const (
	scoresVersion    = "1"
	maxScoreRows     = 100
	maxScorePlayers  = 50
	maxScoreName     = 32
	playerKeyLength  = 16
	ticketLifetime   = 12 * time.Hour
	ticketTimeLength = 11
	// Covers the time a ticket is on its way to the player
	ticketTolerance = 5 * time.Second
)

// playerKey stands for a player on the boards. Player IDs aren't published,
// because friends' features of other clients work with nothing but the ID.
func playerKey(id uint64) string {
	sum := sha256.Sum256(fmt.Appendf(nil, "Oh-Boiii leaderboard player\n%d", id))
	return hex.EncodeToString(sum[:playerKeyLength/2])
}

func validPlayerKey(text string) bool {
	if len(text) != playerKeyLength || strings.ToLower(text) != text {
		return false
	}
	_, err := hex.DecodeString(text)
	return err == nil
}

// playerID is made from a key the same way the game does it.
func playerID(publicKey []byte) uint64 {
	sum := sha1.Sum(publicKey)
	return binary.LittleEndian.Uint64(sum[:8])
}

func verifySignature(publicKey, signature []byte, message string) bool {
	key, err := ecdsa.ParseUncompressedPublicKey(elliptic.P521(), publicKey)
	if err != nil {
		return false
	}
	hash := sha512.Sum512([]byte(message))
	return ecdsa.VerifyASN1(key, hash[:], signature)
}

// scoreMessage is what the player signs. The name goes last because it can hold
// anything.
func scoreMessage(ticket string, r run) string {
	return fmt.Sprintf("Oh-Boiii: my Free Run time\n%d\n%s\n%d\n%d\n%d\n%d\n%s",
		r.Board, ticket, r.Time, r.Faults, r.Retries, r.Bullets, r.Name)
}

func (s *service) knowsAddress(from netip.AddrPort, nonce string, now time.Time) bool {
	window := now.Unix() / int64(challengeWindow.Seconds())
	return hmac.Equal([]byte(nonce), []byte(s.challenge(from, window))) ||
		hmac.Equal([]byte(nonce), []byte(s.challenge(from, window-1)))
}

// ticket notes when a run began, so nothing has to be remembered for runs that
// are never finished.
func (s *service) ticket(player string, board int, began string) string {
	mac := hmac.New(sha256.New, s.secret)
	fmt.Fprintf(mac, "ticket\n%s\n%d\n%s", player, board, began)
	return began + hex.EncodeToString(mac.Sum(nil)[:16])
}

func (s *service) ticketAge(ticket, player string, board int, now time.Time) (time.Duration, bool) {
	if len(ticket) <= ticketTimeLength {
		return 0, false
	}
	began, err := strconv.ParseInt(ticket[:ticketTimeLength], 16, 64)
	if err != nil || !hmac.Equal([]byte(ticket), []byte(s.ticket(player, board, ticket[:ticketTimeLength]))) {
		return 0, false
	}
	age := now.Sub(time.UnixMilli(began))
	return age, age >= 0 && age <= ticketLifetime
}

// handleScores answers the leaderboard messages. All of them but the first need
// the nonce it returns, so nobody can have answers sent to someone else.
func (s *service) handleScores(from netip.AddrPort, command, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) < 2 || fields[0] != scoresVersion || !validToken(fields[1]) || !s.scoring.allow(from.Addr(), now) {
		return
	}
	request := fields[1]
	if command == "scorehello" {
		s.reply(from, "scoreNonce", scoresVersion, request, s.challenge(from, now.Unix()/int64(challengeWindow.Seconds())))
		return
	}
	if len(fields) < 4 || !s.knowsAddress(from, fields[2], now) {
		return
	}
	board, err := strconv.Atoi(fields[3])
	if err != nil || board < 1 || board > boardCount {
		return
	}
	rest := fields[4:]
	switch {
	case command == "scoretop" && len(rest) == 2:
		s.topScores(from, request, board, rest[0], rest[1])
	case command == "scoreplayers" && len(rest) == 1:
		s.playerScores(from, request, board, strings.Split(rest[0], ","))
	case command == "scorestart" && len(rest) == 1 && validPlayerKey(rest[0]):
		began := fmt.Sprintf("%0*x", ticketTimeLength, now.UnixMilli())
		s.reply(from, "scoreTicket", scoresVersion, request, s.ticket(rest[0], board, began))
	case command == "scoresubmit":
		s.submitScore(from, request, board, payload, now)
	}
}

type rankedRun struct {
	run
	rank int
}

func (s *service) topScores(to netip.AddrPort, request string, board int, firstText, countText string) {
	first, firstErr := strconv.Atoi(firstText)
	count, countErr := strconv.Atoi(countText)
	if firstErr != nil || countErr != nil || first < 1 || count < 1 {
		return
	}
	all := s.scores.boards[board-1]
	from := min(first-1, len(all))
	var rows []rankedRun
	for i, r := range all[from:min(from+min(count, maxScoreRows), len(all))] {
		rows = append(rows, rankedRun{r, from + i + 1})
	}
	s.sendRows(to, request, board, rows)
}

func (s *service) playerScores(to netip.AddrPort, request string, board int, players []string) {
	if len(players) > maxScorePlayers {
		return
	}
	wanted := map[string]bool{}
	for _, player := range players {
		wanted[player] = true
	}
	var rows []rankedRun
	for i, r := range s.scores.boards[board-1] {
		if wanted[r.Player] {
			rows = append(rows, rankedRun{r, i + 1})
		}
	}
	s.sendRows(to, request, board, rows)
}

// sendRows sends one row per line, in as many packets as it takes. Each packet
// says which one it is and how many there are.
func (s *service) sendRows(to netip.AddrPort, request string, board int, rows []rankedRun) {
	const headerRoom = 128
	var parts []string
	var part strings.Builder
	for _, r := range rows {
		line := fmt.Sprintf("\n%d %s %d %d %d %d %d %s", r.rank, r.Player, r.Time, r.Faults, r.Retries, r.Bullets, r.Date, r.Name)
		if part.Len()+len(line) > maxPacket-headerRoom {
			parts = append(parts, part.String())
			part.Reset()
		}
		part.WriteString(line)
	}
	parts = append(parts, part.String())
	total := len(s.scores.boards[board-1])
	for i, text := range parts {
		s.reply(to, "scoreRows", scoresVersion, request, strconv.Itoa(board), strconv.Itoa(total),
			strconv.Itoa(i+1), strconv.Itoa(len(parts))+text)
	}
}

// submitScore reads "1 <request> <nonce> <board> <ticket> <time> <faults>
// <retries> <bullets> <key> <signature> <name>".
func (s *service) submitScore(from netip.AddrPort, request string, board int, payload string, now time.Time) {
	fields := strings.SplitN(payload, " ", 12)
	if len(fields) != 12 {
		return
	}
	refuse := func(reason string) { s.reply(from, "scoreResult", scoresVersion, request, "refused", reason) }
	r := run{Board: board, Name: fields[11], Date: now.Unix()}
	for i, number := range []*int{&r.Faults, &r.Retries, &r.Bullets} {
		value, err := strconv.Atoi(fields[6+i])
		if err != nil {
			return
		}
		*number = value
	}
	milliseconds, err := strconv.ParseInt(fields[5], 10, 64)
	if err != nil || !validProof(fields[9]) || !validProof(fields[10]) {
		return
	}
	r.Time = milliseconds
	if !r.possible() || r.Name == "" || len(r.Name) > maxScoreName || cleanName(r.Name) != r.Name {
		refuse("impossible")
		return
	}
	publicKey, _ := hex.DecodeString(fields[9])
	signature, _ := hex.DecodeString(fields[10])
	r.Player = playerKey(playerID(publicKey))
	ticket := fields[4]
	// Cheaper than the signature, so it goes first
	age, ok := s.ticketAge(ticket, r.Player, board, now)
	if !ok {
		refuse("ticket")
		return
	}
	if age+ticketTolerance < r.played() {
		s.log.Warn("time refused, it's longer than the match", "player", r.Player, "board", board, "time", r.Time)
		refuse("impossible")
		return
	}
	if !s.proving.allow(from.Addr(), now) {
		return
	}
	if !verifySignature(publicKey, signature, scoreMessage(ticket, r)) {
		refuse("signature")
		return
	}
	if s.scores.removed[r.Player] {
		refuse("removed")
		return
	}
	improved, err := s.scores.add(r)
	if err != nil {
		s.log.Error("time not saved", "error", err)
	}
	rank := s.scores.find(board, r.Player) + 1
	if improved {
		s.log.Info("new time", "player", r.Player, "name", r.Name, "board", board, "time", r.Time, "rank", rank)
		s.reply(from, "scoreResult", scoresVersion, request, "saved", strconv.Itoa(rank))
		return
	}
	s.reply(from, "scoreResult", scoresVersion, request, "slower", strconv.Itoa(rank))
}
