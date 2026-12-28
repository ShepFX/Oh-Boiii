package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha512"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

type player struct {
	private *ecdsa.PrivateKey
	public  []byte
	key     string
}

func newPlayer(t testing.TB) player {
	private, err := ecdsa.GenerateKey(elliptic.P521(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	public, err := private.PublicKey.Bytes()
	if err != nil {
		t.Fatal(err)
	}
	return player{private, public, playerKey(playerID(public))}
}

func (h *harness) ask(from, body string) string {
	h.t.Helper()
	out := h.packet(from, body)
	if len(out) != 1 {
		h.t.Fatalf("%q got %d replies", body, len(out))
	}
	return strings.TrimPrefix(out[0].text, "\xff\xff\xff\xff")
}

func (h *harness) nonce(from string) string {
	h.t.Helper()
	return strings.TrimPrefix(h.ask(from, "scoreHello 1 aaaaaaaa"), "scoreNonce 1 aaaaaaaa ")
}

func (h *harness) begin(from string, p player, board int) string {
	h.t.Helper()
	answer := h.ask(from, fmt.Sprintf("scoreStart 1 aaaaaaaa %s %d %s", h.nonce(from), board, p.key))
	return strings.TrimPrefix(answer, "scoreTicket 1 aaaaaaaa ")
}

func (h *harness) submit(from string, p player, ticket string, r run) string {
	h.t.Helper()
	hash := sha512.Sum512([]byte(scoreMessage(ticket, r)))
	signature, err := ecdsa.SignASN1(rand.Reader, p.private, hash[:])
	if err != nil {
		h.t.Fatal(err)
	}
	return h.submitSigned(from, p, ticket, r, signature)
}

func (h *harness) submitSigned(from string, p player, ticket string, r run, signature []byte) string {
	h.t.Helper()
	body := fmt.Sprintf("scoreSubmit 1 aaaaaaaa %s %d %s %d %d %d %d %s %s %s", h.nonce(from), r.Board, ticket,
		r.Time, r.Faults, r.Retries, r.Bullets, hex.EncodeToString(p.public), hex.EncodeToString(signature), r.Name)
	if len(body) > maxPacket {
		h.t.Fatalf("a time takes %d bytes", len(body))
	}
	return strings.TrimPrefix(h.ask(from, body), "scoreResult 1 aaaaaaaa ")
}

// play runs a course for as long as the time says, then sends it.
func (h *harness) play(from string, p player, r run) string {
	h.t.Helper()
	ticket := h.begin(from, p, r.Board)
	h.now = h.now.Add(r.played())
	return h.submit(from, p, ticket, r)
}

func (h *harness) wantResult(got, want string) {
	h.t.Helper()
	if got != want {
		h.t.Fatalf("got %q, want %q", got, want)
	}
}

func TestTimesAreRanked(t *testing.T) {
	h := newHarness(t)
	one, two := newPlayer(t), newPlayer(t)
	h.wantResult(h.play(host, one, run{Board: 1, Name: "First One", Time: 70_000, Faults: 2}), "saved 1")
	h.wantResult(h.play(guest, two, run{Board: 1, Name: "Two", Time: 65_000, Retries: 1, Bullets: 3}), "saved 1")
	h.wantResult(h.play(host, one, run{Board: 1, Name: "First One", Time: 80_000}), "slower 2")
	date := h.now.Unix()
	h.wantResult(h.play(host, one, run{Board: 1, Name: "Renamed", Time: 60_000}), "saved 1")

	answer := h.ask(guest, "scoreTop 1 bbbbbbbb "+h.nonce(guest)+" 1 1 100")
	lines := strings.Split(answer, "\n")
	if len(lines) != 3 || lines[0] != "scoreRows 1 bbbbbbbb 1 2 1 1" ||
		lines[1] != fmt.Sprintf("1 %s 60000 0 0 0 %d Renamed", one.key, date+60) ||
		!strings.HasPrefix(lines[2], "2 "+two.key+" 65000 0 1 3 ") || !strings.HasSuffix(lines[2], " Two") {
		t.Fatalf("got %q", answer)
	}
	answer = h.ask(guest, "scorePlayers 1 bbbbbbbb "+h.nonce(guest)+" 1 "+two.key+",0000000000000000")
	if lines = strings.Split(answer, "\n"); len(lines) != 2 || !strings.HasPrefix(lines[1], "2 "+two.key) {
		t.Fatalf("got %q", answer)
	}
	if answer = h.ask(guest, "scoreTop 1 bbbbbbbb "+h.nonce(guest)+" 2 1 100"); answer != "scoreRows 1 bbbbbbbb 2 0 1 1" {
		t.Fatalf("got %q", answer)
	}
}

func TestFakeTimesAreRefused(t *testing.T) {
	h := newHarness(t)
	p, other := newPlayer(t), newPlayer(t)
	good := run{Board: 1, Name: "P", Time: 60_000}

	early := h.begin(host, p, 1)
	h.now = h.now.Add(20 * time.Second)
	h.wantResult(h.submit(host, p, early, good), "refused impossible") // Sped up, or never played
	h.now = h.now.Add(time.Minute)
	h.wantResult(h.submit(host, p, h.begin(host, p, 2), good), "refused ticket")
	h.wantResult(h.submit(host, other, early, good), "refused ticket")
	h.wantResult(h.submit(host, p, "00000000001"+strings.Repeat("0", 32), good), "refused ticket")

	for _, r := range []run{{Board: 1, Name: "P", Time: 29_000}, {Board: 1, Name: "P", Time: 60_000, Retries: 10},
		{Board: 1, Name: "P", Time: -1}, {Board: 1, Name: "P", Time: 60_000, Faults: -1},
		{Board: 1, Name: strings.Repeat("n", maxScoreName+1), Time: 60_000}} {
		h.now = h.now.Add(time.Minute)
		h.wantResult(h.submit(host, p, early, r), "refused impossible")
	}

	changed := good
	changed.Time = 61_000
	hash := sha512.Sum512([]byte(scoreMessage(early, good)))
	signature, _ := ecdsa.SignASN1(rand.Reader, p.private, hash[:])
	h.wantResult(h.submitSigned(host, p, early, changed, signature), "refused signature")
	h.wantResult(h.submit(host, p, early, good), "saved 1")

	h.scores.remove(p.key)
	h.wantResult(h.submit(host, p, early, good), "refused removed")
	h.now = h.now.Add(ticketLifetime)
	h.wantResult(h.submit(host, p, early, good), "refused ticket")
}

func TestScoresNeedTheNonce(t *testing.T) {
	h := newHarness(t)
	nonce := h.nonce(host)
	h.expect(h.packet(guest, "scoreTop 1 aaaaaaaa "+nonce+" 1 1 100"))
	h.expect(h.packet(host, "scoreTop 1 aaaaaaaa "+strings.Repeat("0", 16)+" 1 1 100"))
	h.now = h.now.Add(2 * challengeWindow)
	h.expect(h.packet(host, "scoreTop 1 aaaaaaaa "+nonce+" 1 1 100"))
}

func TestLongBoardsAreSplit(t *testing.T) {
	h := newHarness(t)
	for i := range 250 {
		h.scores.put(run{Board: 3, Player: playerKey(uint64(i + 1)), Name: strings.Repeat("n", maxScoreName), Time: int64(60_000 + i)})
	}
	out := h.packet(host, "scoreTop 1 aaaaaaaa "+h.nonce(host)+" 3 101 100")
	rows := 0
	for i, packet := range out {
		if len(packet.text) > maxPacket {
			t.Fatalf("packet of %d bytes", len(packet.text))
		}
		header, body, _ := strings.Cut(packet.text, "\n")
		if want := fmt.Sprintf("\xff\xff\xff\xffscoreRows 1 aaaaaaaa 3 250 %d %d", i+1, len(out)); header != want {
			t.Fatalf("got %q, want %q", header, want)
		}
		for line := range strings.SplitSeq(body, "\n") {
			rows++
			if !strings.HasPrefix(line, fmt.Sprintf("%d ", 100+rows)) {
				t.Fatalf("row %d is %q", rows, line)
			}
		}
	}
	if rows != maxScoreRows {
		t.Fatalf("got %d rows", rows)
	}
}

func TestFullBoardKeepsTheBest(t *testing.T) {
	book := newScoreBook()
	for i := range maxRunsPerBoard {
		book.put(run{Board: 1, Player: playerKey(uint64(i + 1)), Time: int64(60_000 + i)})
	}
	if book.put(run{Board: 1, Player: "slow", Time: 90_000}) || !book.put(run{Board: 1, Player: "fast", Time: 50_000}) {
		t.Fatal("wrong run kept")
	}
	if board := book.boards[0]; len(board) != maxRunsPerBoard || board[0].Player != "fast" {
		t.Fatalf("%d runs, best %+v", len(board), board[0])
	}
}

func TestTimesSurviveARestart(t *testing.T) {
	path := filepath.Join(t.TempDir(), "scores.jsonl")
	open := func() *scoreBook {
		t.Helper()
		book, err := openScoreBook(path)
		if err != nil {
			t.Fatal(err)
		}
		return book
	}
	keep, gone := playerKey(1), playerKey(2)
	book := open()
	for _, r := range []run{{Board: 1, Player: keep, Name: "A", Time: 60_000}, {Board: 1, Player: keep, Name: "A", Time: 50_000},
		{Board: 4, Player: gone, Name: "B", Time: 70_000}} {
		if improved, err := book.add(r); !improved || err != nil {
			t.Fatal(improved, err)
		}
	}
	book.close()
	// The power went while a line was written
	file, _ := os.OpenFile(path, os.O_APPEND|os.O_WRONLY, 0)
	file.WriteString(`{"board":1,"pla`)
	file.Close()

	if err := removePlayer(path, gone); err != nil {
		t.Fatal(err)
	}
	book = open()
	defer book.close()
	if len(book.boards[0]) != 1 || book.boards[0][0].Time != 50_000 || len(book.boards[3]) != 0 || !book.removed[gone] {
		t.Fatalf("got %+v, removed %v", book.boards, book.removed)
	}
	if data, _ := os.ReadFile(path); strings.Count(string(data), "\n") != 2 {
		t.Fatalf("file wasn't tidied: %s", data)
	}
}

func TestDamagedFileStopsTheServer(t *testing.T) {
	path := filepath.Join(t.TempDir(), "scores.jsonl")
	os.WriteFile(path, []byte("nonsense\n{}\n"), 0o600)
	if _, err := openScoreBook(path); err == nil {
		t.Fatal("a damaged file was replaced")
	}
}

func FuzzScores(f *testing.F) {
	for _, seed := range []string{"scoreTop 1 aaaaaaaa N 1 1 100", "scorePlayers 1 aaaaaaaa N 1 a,b", "scoreStart 1 aaaaaaaa N 1 0011223344556677",
		"scoreSubmit 1 aaaaaaaa N 1 ticket 60000 0 0 0 04ab 30 Name"} {
		f.Add(seed)
	}
	f.Fuzz(func(t *testing.T, body string) {
		h := newHarness(t)
		nonce := h.nonce(host)
		h.packet(host, strings.Replace(body, "N", nonce, 1))
	})
}
