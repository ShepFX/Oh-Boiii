package main

import (
	"bytes"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"net/netip"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

const (
	maxGhostSize   = 256 * 1024
	ghostPartSize  = 720 // Leaves room for the rest of the packet once it is base64
	uploadLifetime = time.Minute
	ghostFileStart = "OBG"
)

// ghost is a whole recorded run, for others to race against. The server doesn't
// look inside: each player's game checks it.
type ghost struct {
	Player string `json:"player"`
	Time   int64  `json:"time"`
	Hash   string `json:"hash"`
	data   []byte
}

func (g ghost) parts() int { return (len(g.data) + ghostPartSize - 1) / ghostPartSize }

func (g ghost) part(number int) []byte {
	from := (number - 1) * ghostPartSize
	return g.data[from:min(from+ghostPartSize, len(g.data))]
}

// upload is a ghost that is on its way in. Its data has its full length, and
// got says which parts are there.
type upload struct {
	ghost
	token string
	got   []bool
	seen  time.Time
}

// ghostShelf holds the ghost of each board's fastest run that has one, and at
// most one upload per board.
type ghostShelf struct {
	dir     string // Empty if ghosts are forgotten at a restart
	ghosts  [boardCount]*ghost
	uploads [boardCount]*upload
}

func hashGhost(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

func (g *ghostShelf) path(board int) string {
	return filepath.Join(g.dir, fmt.Sprintf("ghost_%d", board))
}

// open reads the saved ghosts. A damaged one is left out, because the next fast
// run replaces it.
func (g *ghostShelf) open(dir string) error {
	g.dir = dir
	for board := 1; board <= boardCount; board++ {
		file, err := os.ReadFile(g.path(board))
		if errors.Is(err, fs.ErrNotExist) {
			continue
		}
		if err != nil {
			return err
		}
		header, data, _ := bytes.Cut(file, []byte("\n"))
		loaded := ghost{data: data}
		if json.Unmarshal(header, &loaded) == nil && len(data) > 0 && hashGhost(data) == loaded.Hash {
			g.ghosts[board-1] = &loaded
		}
	}
	return nil
}

func (g *ghostShelf) keep(board int, added *ghost) error {
	g.ghosts[board-1] = added
	if g.dir == "" {
		return nil
	}
	header, err := json.Marshal(added)
	if err != nil {
		return err
	}
	next := g.path(board) + ".new"
	if err := os.WriteFile(next, append(append(header, '\n'), added.data...), 0o600); err != nil {
		return err
	}
	return os.Rename(next, g.path(board))
}

func (g *ghostShelf) remove(player string) error {
	var failed []error
	for i, kept := range g.ghosts {
		if kept != nil && kept.Player == player {
			g.ghosts[i] = nil
			failed = append(failed, os.Remove(g.path(i+1)))
		}
	}
	return errors.Join(failed...)
}

// ghost returns a board's ghost, as long as its player still has a time there.
// A player who was taken off the boards is gone here too.
func (s *service) ghost(board int) *ghost {
	kept := s.ghosts.ghosts[board-1]
	if kept == nil || s.scores.find(board, kept.Player) < 0 {
		return nil
	}
	return kept
}

// ghostMessage is what the player signs.
func ghostMessage(board int, time int64, hash string) string {
	return fmt.Sprintf("Oh-Boiii: my Free Run ghost\n%d\n%d\n%s", board, time, hash)
}

func (s *service) handleGhosts(from netip.AddrPort, command, payload string, now time.Time) {
	fields := strings.Fields(payload)
	if len(fields) < 4 || fields[0] != scoresVersion || !validToken(fields[1]) ||
		!s.ghosting.allow(from.Addr(), now) || !s.knowsAddress(from, fields[2], now) {
		return
	}
	board, err := strconv.Atoi(fields[3])
	if err != nil || board < 1 || board > boardCount {
		return
	}
	rest := fields[4:]
	switch {
	case command == "ghostget" && len(rest) == 1:
		s.sendGhost(from, fields[1], board, rest[0])
	case command == "ghostoffer" && len(rest) == 5:
		s.offerGhost(from, fields[1], board, rest, now)
	case command == "ghostpart" && len(rest) == 3:
		s.receiveGhost(from, fields[1], board, rest, now)
	}
}

// sendGhost sends one part. Each says which ghost it belongs to, because a
// faster one can arrive in between.
func (s *service) sendGhost(to netip.AddrPort, request string, board int, numberText string) {
	kept := s.ghost(board)
	if kept == nil {
		s.reply(to, "ghostResult", scoresVersion, request, "none")
		return
	}
	number, err := strconv.Atoi(numberText)
	if err != nil || number < 1 || number > kept.parts() {
		return
	}
	s.reply(to, "ghostResult", scoresVersion, request, "data", kept.Hash, strconv.Itoa(len(kept.data)), strconv.Itoa(number),
		base64.StdEncoding.EncodeToString(kept.part(number)))
}

// offerGhost reads "<time> <size> <hash> <key> <signature>". The answer is a
// token to send the parts with, if the ghost is wanted.
func (s *service) offerGhost(from netip.AddrPort, request string, board int, fields []string, now time.Time) {
	refuse := func(reason string) { s.reply(from, "ghostResult", scoresVersion, request, "refused", reason) }
	runTime, timeErr := strconv.ParseInt(fields[0], 10, 64)
	size, sizeErr := strconv.Atoi(fields[1])
	hash := fields[2]
	if timeErr != nil || sizeErr != nil || len(hash) != sha256.Size*2 || !validProof(hash) ||
		!validProof(fields[3]) || !validProof(fields[4]) {
		return
	}
	if size < len(ghostFileStart) || size > maxGhostSize {
		refuse("size")
		return
	}
	publicKey, _ := hex.DecodeString(fields[3])
	signature, _ := hex.DecodeString(fields[4])
	player := playerKey(playerID(publicKey))
	at := s.scores.find(board, player)
	if at < 0 || s.scores.boards[board-1][at].Time != runTime {
		refuse("run")
		return
	}
	if kept := s.ghost(board); kept != nil && kept.Time <= runTime {
		refuse("slower")
		return
	}
	if old := s.ghosts.uploads[board-1]; old != nil && old.Player != player && now.Sub(old.seen) < uploadLifetime {
		refuse("busy")
		return
	}
	if !s.proving.allow(from.Addr(), now) {
		return
	}
	if !verifySignature(publicKey, signature, ghostMessage(board, runTime, hash)) {
		refuse("signature")
		return
	}
	next := &upload{
		ghost: ghost{Player: player, Time: runTime, Hash: hash, data: make([]byte, size)},
		token: s.uploadToken(player, board, hash),
		seen:  now,
	}
	next.got = make([]bool, next.parts())
	// A repeated offer, because the first answer got lost, mustn't start over
	if old := s.ghosts.uploads[board-1]; old == nil || old.token != next.token || len(old.data) != size {
		s.ghosts.uploads[board-1] = next
	}
	s.reply(from, "ghostResult", scoresVersion, request, "wanted", next.token)
}

func (s *service) uploadToken(player string, board int, hash string) string {
	mac := hmac.New(sha256.New, s.secret)
	fmt.Fprintf(mac, "ghost\n%s\n%d\n%s", player, board, hash)
	return hex.EncodeToString(mac.Sum(nil)[:16])
}

// receiveGhost reads "<token> <number> <data>".
func (s *service) receiveGhost(from netip.AddrPort, request string, board int, fields []string, now time.Time) {
	got := func() { s.reply(from, "ghostResult", scoresVersion, request, "got", fields[1]) }
	up := s.ghosts.uploads[board-1]
	if up == nil || !hmac.Equal([]byte(up.token), []byte(fields[0])) {
		// The last answer may have got lost
		if kept := s.ghost(board); kept != nil &&
			hmac.Equal([]byte(s.uploadToken(kept.Player, board, kept.Hash)), []byte(fields[0])) {
			got()
		}
		return
	}
	number, err := strconv.Atoi(fields[1])
	if err != nil || number < 1 || number > len(up.got) {
		return
	}
	data, err := base64.StdEncoding.DecodeString(fields[2])
	if err != nil || copy(up.part(number), data) != len(data) || len(data) != len(up.part(number)) {
		return
	}
	up.got[number-1] = true
	up.seen = now
	for _, there := range up.got {
		if !there {
			got()
			return
		}
	}
	s.ghosts.uploads[board-1] = nil
	if hashGhost(up.data) != up.Hash || !bytes.HasPrefix(up.data, []byte(ghostFileStart)) {
		s.reply(from, "ghostResult", scoresVersion, request, "refused", "damaged")
		return
	}
	if err := s.ghosts.keep(board, &up.ghost); err != nil {
		s.log.Error("ghost not saved", "error", err)
	}
	s.log.Info("new ghost", "player", up.Player, "board", board, "time", up.Time, "bytes", len(up.data))
	got()
}

func (g *ghostShelf) expire(now time.Time) {
	for i, up := range g.uploads {
		if up != nil && now.Sub(up.seen) >= uploadLifetime {
			g.uploads[i] = nil
		}
	}
}
