package main

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/rand"
	"crypto/sha512"
	"encoding/base64"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"
)

func testGhost(size int) []byte {
	data := make([]byte, size)
	rand.Read(data)
	return append([]byte("OBG1"), data[4:]...)
}

func (h *harness) offer(from string, p player, board int, runTime int64, size int, hash string) string {
	h.t.Helper()
	sum := sha512.Sum512([]byte(ghostMessage(board, runTime, hash)))
	signature, err := ecdsa.SignASN1(rand.Reader, p.private, sum[:])
	if err != nil {
		h.t.Fatal(err)
	}
	body := fmt.Sprintf("ghostOffer 1 aaaaaaaa %s %d %d %d %s %s %s", h.nonce(from), board, runTime, size, hash,
		hex.EncodeToString(p.public), hex.EncodeToString(signature))
	if len(body) > maxPacket {
		h.t.Fatalf("an offer takes %d bytes", len(body))
	}
	return h.ask(from, body)
}

func (h *harness) sendPart(from string, board int, token string, data []byte, number int) string {
	h.t.Helper()
	part := ghost{data: data}.part(number)
	body := fmt.Sprintf("ghostPart 1 aaaaaaaa %s %d %s %d %s", h.nonce(from), board, token, number, base64.StdEncoding.EncodeToString(part))
	if len(body) > maxPacket {
		h.t.Fatalf("a part takes %d bytes", len(body))
	}
	return h.ask(from, body)
}

func (h *harness) upload(from string, p player, board int, runTime int64, data []byte) {
	h.t.Helper()
	token, ok := strings.CutPrefix(h.offer(from, p, board, runTime, len(data), hashGhost(data)), "ghostResult 1 aaaaaaaa wanted ")
	if !ok {
		h.t.Fatal("ghost not wanted")
	}
	for number := range (ghost{data: data}).parts() {
		h.wantResult(h.sendPart(from, board, token, data, number+1), fmt.Sprintf("ghostResult 1 aaaaaaaa got %d", number+1))
		h.now = h.now.Add(100 * time.Millisecond)
	}
}

func (h *harness) getGhost(from string, board int) []byte {
	h.t.Helper()
	var data []byte
	for number := 1; ; number++ {
		h.now = h.now.Add(100 * time.Millisecond)
		answer := h.packet(from, fmt.Sprintf("ghostGet 1 bbbbbbbb %s %d %d", h.nonce(from), board, number))
		if len(answer) != 1 {
			h.t.Fatalf("part %d got %d replies", number, len(answer))
		}
		if len(answer[0].text) > maxPacket {
			h.t.Fatalf("a part takes %d bytes", len(answer[0].text))
		}
		fields := strings.Fields(strings.TrimPrefix(answer[0].text, "\xff\xff\xff\xff"))
		if fields[3] == "none" {
			return nil
		}
		size, _ := strconv.Atoi(fields[5])
		part, err := base64.StdEncoding.DecodeString(fields[7])
		if err != nil || fields[6] != strconv.Itoa(number) {
			h.t.Fatalf("got %q", fields)
		}
		if data = append(data, part...); len(data) >= size {
			if hashGhost(data) != fields[4] {
				h.t.Fatal("hash differs")
			}
			return data
		}
	}
}

func TestGhostOfTheFastestRunIsShared(t *testing.T) {
	h := newHarness(t)
	h.ghosts.open(t.TempDir())
	one, two := newPlayer(t), newPlayer(t)
	h.play(host, one, run{Board: 2, Name: "One", Time: 70_000})
	h.play(guest, two, run{Board: 2, Name: "Two", Time: 90_000})
	if h.getGhost(guest, 2) != nil {
		t.Fatal("ghost from nowhere")
	}
	slow, fast := testGhost(ghostPartSize*3), testGhost(20_001)
	h.upload(guest, two, 2, 90_000, slow)
	if !bytes.Equal(h.getGhost(host, 2), slow) {
		t.Fatal("other ghost came back")
	}
	h.upload(host, one, 2, 70_000, fast)
	h.wantResult(h.offer(guest, two, 2, 90_000, len(slow), hashGhost(slow)), "ghostResult 1 aaaaaaaa refused slower")

	var again ghostShelf
	if err := again.open(h.ghosts.dir); err != nil {
		t.Fatal(err)
	}
	h.ghosts = again
	if !bytes.Equal(h.getGhost(guest, 2), fast) {
		t.Fatal("ghost lost at a restart")
	}
	if h.getGhost(guest, 1) != nil {
		t.Fatal("ghost on another board")
	}
	h.scores.remove(one.key)
	if h.getGhost(guest, 2) != nil {
		t.Fatal("removed player still has a ghost")
	}
	if err := removePlayer(filepath.Join(h.ghosts.dir, "scores.jsonl"), one.key); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(h.ghosts.path(2)); !os.IsNotExist(err) {
		t.Fatal("removed player's ghost is still on the disk")
	}
}

func TestBadGhostsAreRefused(t *testing.T) {
	h := newHarness(t)
	p, other := newPlayer(t), newPlayer(t)
	h.play(host, p, run{Board: 1, Name: "P", Time: 70_000})
	data := testGhost(2000)
	hash := hashGhost(data)
	h.wantResult(h.offer(host, p, 1, 69_000, len(data), hash), "ghostResult 1 aaaaaaaa refused run")
	h.wantResult(h.offer(host, other, 1, 70_000, len(data), hash), "ghostResult 1 aaaaaaaa refused run")
	h.wantResult(h.offer(host, p, 1, 70_000, maxGhostSize+1, hash), "ghostResult 1 aaaaaaaa refused size")
	stolen := player{other.private, p.public, p.key}
	h.wantResult(h.offer(host, stolen, 1, 70_000, len(data), hash), "ghostResult 1 aaaaaaaa refused signature")

	token := strings.TrimPrefix(h.offer(host, p, 1, 70_000, len(data), hash), "ghostResult 1 aaaaaaaa wanted ")
	if out := h.packet(host, fmt.Sprintf("ghostPart 1 aaaaaaaa %s 1 %s 1 AAAA", h.nonce(host), token)); len(out) != 0 {
		t.Fatal("short part taken")
	}
	if out := h.packet(host, fmt.Sprintf("ghostPart 1 aaaaaaaa %s 1 %s 1 AAAA", h.nonce(host), strings.Repeat("0", 32))); len(out) != 0 {
		t.Fatal("part taken without the token")
	}
	h.sendPart(host, 1, token, data, 1)
	h.sendPart(host, 1, token, data, 2)
	wrong := bytes.Clone(data)
	wrong[len(wrong)-1]++
	h.wantResult(h.sendPart(host, 1, token, wrong, 3), "ghostResult 1 aaaaaaaa refused damaged")
	if h.getGhost(guest, 1) != nil {
		t.Fatal("damaged ghost kept")
	}
}

func TestLostGhostAnswers(t *testing.T) {
	h := newHarness(t)
	p, other := newPlayer(t), newPlayer(t)
	h.play(host, p, run{Board: 1, Name: "P", Time: 70_000})
	h.play(guest, other, run{Board: 1, Name: "O", Time: 60_000})
	data := testGhost(1000)
	first := h.offer(host, p, 1, 70_000, len(data), hashGhost(data))
	token := strings.TrimPrefix(first, "ghostResult 1 aaaaaaaa wanted ")
	h.sendPart(host, 1, token, data, 1)
	h.wantResult(h.offer(host, p, 1, 70_000, len(data), hashGhost(data)), first)
	h.wantResult(h.offer(guest, other, 1, 60_000, len(data), hashGhost(data)), "ghostResult 1 aaaaaaaa refused busy")
	h.sendPart(host, 1, token, data, 2)
	h.wantResult(h.sendPart(host, 1, token, data, 2), "ghostResult 1 aaaaaaaa got 2")

	next := testGhost(1000)
	h.offer(guest, other, 1, 60_000, len(next), hashGhost(next))
	h.now = h.now.Add(uploadLifetime)
	h.expire(h.now)
	if h.ghosts.uploads[0] != nil {
		t.Fatal("unfinished upload kept")
	}
}

func TestDamagedGhostFileIsLeftOut(t *testing.T) {
	dir := t.TempDir()
	os.WriteFile(filepath.Join(dir, "ghost_1"), []byte("{\"hash\":\"00\"}\nOBG1"), 0o600)
	os.WriteFile(filepath.Join(dir, "ghost_2"), []byte("junk"), 0o600)
	var shelf ghostShelf
	if err := shelf.open(dir); err != nil {
		t.Fatal(err)
	}
	if shelf.ghosts != [boardCount]*ghost{} {
		t.Fatal("damaged ghost loaded")
	}
}
