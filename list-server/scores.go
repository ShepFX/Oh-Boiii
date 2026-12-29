package main

import (
	"bufio"
	"cmp"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"time"
)

const (
	boardCount       = 4 // Alpha, Sidewinder, Infected and Blackout
	maxRunsPerBoard  = 5000
	retryPenalty     = 5 * time.Second
	bulletPenalty    = time.Second
	maxRunTime       = 6 * time.Hour
	minRunTime       = 30 * time.Second // Without penalties. No course can be run this fast
	maxCountedEvents = 10_000
)

// run is a player's best time on one course.
type run struct {
	Board   int    `json:"board"`
	Player  string `json:"player"`
	Name    string `json:"name"`
	Time    int64  `json:"time"` // Milliseconds, with penalties
	Faults  int    `json:"faults"`
	Retries int    `json:"retries"`
	Bullets int    `json:"bullets"`
	Date    int64  `json:"date"`
	// Removed marks a player whose times are gone and stay refused.
	Removed bool `json:"removed,omitempty"`
}

// played is how long the run took on the clock, without the added penalties.
func (r run) played() time.Duration {
	return time.Duration(r.Time)*time.Millisecond -
		time.Duration(r.Retries)*retryPenalty - time.Duration(r.Bullets)*bulletPenalty
}

func (r run) possible() bool {
	return r.Board >= 1 && r.Board <= boardCount &&
		r.Time > 0 && r.Time <= maxRunTime.Milliseconds() &&
		r.Faults >= 0 && r.Faults <= maxCountedEvents &&
		r.Retries >= 0 && r.Retries <= maxCountedEvents &&
		r.Bullets >= 0 && r.Bullets <= maxCountedEvents &&
		r.played() >= minRunTime
}

func compareRuns(a, b run) int {
	return cmp.Or(cmp.Compare(a.Time, b.Time), cmp.Compare(a.Date, b.Date), cmp.Compare(a.Player, b.Player))
}

// scoreBook holds every board in memory, best first. Each new time is added to
// the end of a file, which is rewritten without the beaten ones at the start.
type scoreBook struct {
	boards  [boardCount][]run
	removed map[string]bool
	file    *os.File
}

func newScoreBook() *scoreBook { return &scoreBook{removed: map[string]bool{}} }

// openScoreBook reads the file, if there is one yet, and keeps it open.
func openScoreBook(path string) (*scoreBook, error) {
	book := newScoreBook()
	old, err := os.Open(path)
	if err == nil {
		err = book.load(old)
		old.Close()
	}
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		return nil, fmt.Errorf("reading %s: %w", path, err)
	}
	if err := book.rewrite(path); err != nil {
		return nil, fmt.Errorf("writing %s: %w", path, err)
	}
	book.file, err = os.OpenFile(path, os.O_APPEND|os.O_WRONLY, 0o600)
	return book, err
}

func (b *scoreBook) load(from io.Reader) error {
	lines := bufio.NewScanner(from)
	for number := 1; lines.Scan(); number++ {
		var r run
		if err := json.Unmarshal(lines.Bytes(), &r); err != nil {
			// Only the last line can be cut short, by a power cut
			if !lines.Scan() {
				return lines.Err()
			}
			return fmt.Errorf("line %d: %w", number, err)
		}
		if r.Removed {
			b.remove(r.Player)
		} else if r.possible() {
			b.put(r)
		}
	}
	return lines.Err()
}

func (b *scoreBook) rewrite(path string) error {
	next, err := os.CreateTemp(filepath.Dir(path), ".scores-*")
	if err != nil {
		return err
	}
	defer os.Remove(next.Name())
	defer next.Close()
	out := bufio.NewWriter(next)
	lines := json.NewEncoder(out)
	for player := range b.removed {
		if err := lines.Encode(run{Player: player, Removed: true}); err != nil {
			return err
		}
	}
	for _, board := range b.boards {
		for _, r := range board {
			if err := lines.Encode(r); err != nil {
				return err
			}
		}
	}
	if err := errors.Join(out.Flush(), next.Sync(), next.Close()); err != nil {
		return err
	}
	return os.Rename(next.Name(), path)
}

func (b *scoreBook) find(board int, player string) int {
	return slices.IndexFunc(b.boards[board-1], func(r run) bool { return r.Player == player })
}

// put adds a run in its place and drops the player's older one. It says whether
// the run is on the board afterwards.
func (b *scoreBook) put(r run) bool {
	if b.removed[r.Player] {
		return false
	}
	board := b.boards[r.Board-1]
	if old := b.find(r.Board, r.Player); old >= 0 {
		if board[old].Time <= r.Time {
			return false
		}
		board = slices.Delete(board, old, old+1)
	}
	at, _ := slices.BinarySearchFunc(board, r, compareRuns)
	if at >= maxRunsPerBoard {
		b.boards[r.Board-1] = board
		return false
	}
	board = slices.Insert(board, at, r)
	b.boards[r.Board-1] = board[:min(len(board), maxRunsPerBoard)]
	return true
}

// add is put for a new run, which is also saved.
func (b *scoreBook) add(r run) (improved bool, err error) {
	if !b.put(r) {
		return false, nil
	}
	return true, b.save(r)
}

func (b *scoreBook) save(r run) error {
	if b.file == nil {
		return nil
	}
	return json.NewEncoder(b.file).Encode(r)
}

func (b *scoreBook) remove(player string) {
	b.removed[player] = true
	for i := range b.boards {
		b.boards[i] = slices.DeleteFunc(b.boards[i], func(r run) bool { return r.Player == player })
	}
}

func (b *scoreBook) close() error {
	if b.file == nil {
		return nil
	}
	return b.file.Close()
}
