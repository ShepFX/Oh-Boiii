// Command list-server is the public server list for Oh-Boiii. Game servers
// register with it, the in-game browser reads it, and it introduces friends
// who want to join each other.
package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"log/slog"
	"net"
	"net/netip"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"
	"time"
)

const (
	defaultListen  = "0.0.0.0:20810"
	gameProtocol   = 8
	expiryInterval = 5 * time.Second
	queryTimeout   = 3 * time.Second
)

func main() {
	listen := flag.String("listen", envOr("LISTEN", defaultListen), "IPv4 address and UDP port to listen on")
	query := flag.String("query", "", "print the servers listed at this host:port, then exit")
	scores := flag.String("scores", os.Getenv("SCORES"), "file to keep Free Run times in, with the ghosts next to it; without one they are forgotten at a restart")
	remove := flag.String("remove", "", "remove this player's times from the -scores file and refuse new ones, then exit; stop the server first")
	check := flag.Bool("check", false, "check that the list server on the -listen address answers, then exit")
	flag.Parse()

	var err error
	switch {
	case *check:
		_, err = queryServers(localTarget(*listen))
	case *query != "":
		var servers []netip.AddrPort
		servers, err = queryServers(*query)
		for _, server := range servers {
			fmt.Println(server)
		}
	case *remove != "":
		err = removePlayer(*scores, *remove)
	default:
		ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
		defer stop()
		err = serve(ctx, *listen, *scores)
	}
	if err != nil {
		slog.Error("stopped", "error", err)
		os.Exit(1)
	}
}

func envOr(name, fallback string) string {
	if value := os.Getenv(name); value != "" {
		return value
	}
	return fallback
}

// localTarget turns a listen address into one that can be sent to.
func localTarget(listen string) string {
	address, err := netip.ParseAddrPort(listen)
	if err != nil || !address.Addr().IsUnspecified() {
		return listen
	}
	return netip.AddrPortFrom(netip.AddrFrom4([4]byte{127, 0, 0, 1}), address.Port()).String()
}

func removePlayer(path, player string) error {
	if path == "" || !validPlayerKey(player) {
		return errors.New("-remove needs -scores and a player, as the log shows them")
	}
	book, err := openScoreBook(path)
	if err != nil {
		return err
	}
	book.remove(player)
	var shelf ghostShelf
	return errors.Join(book.save(run{Player: player, Removed: true}), book.close(),
		shelf.open(filepath.Dir(path)), shelf.remove(player))
}

func serve(ctx context.Context, listen, scores string) error {
	book := newScoreBook()
	var shelf ghostShelf
	if scores != "" {
		var err error
		if book, err = openScoreBook(scores); err != nil {
			return err
		}
		defer book.close()
		if err := shelf.open(filepath.Dir(scores)); err != nil {
			return err
		}
	}
	address, err := net.ResolveUDPAddr("udp4", listen)
	if err != nil {
		return err
	}
	conn, err := net.ListenUDP("udp4", address)
	if err != nil {
		return err
	}
	defer conn.Close()
	return serveOn(ctx, conn, slog.Default(), book, shelf)
}

func serveOn(ctx context.Context, conn *net.UDPConn, log *slog.Logger, scores *scoreBook, ghosts ghostShelf) error {
	stop := context.AfterFunc(ctx, func() { conn.Close() })
	defer stop()

	s := newService(func(to netip.AddrPort, packet []byte) {
		// A packet that can't be delivered is the same as one that got lost
		_, _ = conn.WriteToUDPAddrPort(packet, to)
	}, log)
	s.scores = scores
	s.ghosts = ghosts
	log.Info("listening", "address", conn.LocalAddr())

	buffer := make([]byte, 65536)
	nextExpiry := time.Now().Add(expiryInterval)
	for {
		if err := conn.SetReadDeadline(nextExpiry); err != nil && ctx.Err() == nil {
			return err
		}
		size, from, err := conn.ReadFromUDPAddrPort(buffer)
		now := time.Now()
		switch {
		case ctx.Err() != nil:
			log.Info("shutting down")
			return nil
		case err == nil:
			s.handle(netip.AddrPortFrom(from.Addr().Unmap(), from.Port()), buffer[:size], now)
		case errors.Is(err, net.ErrClosed):
			return err
		case !errors.Is(err, os.ErrDeadlineExceeded):
			// Such as a report that an earlier reply was refused
			log.Debug("receive failed", "error", err)
		}
		if !now.Before(nextExpiry) {
			s.expire(now)
			nextExpiry = now.Add(expiryInterval)
		}
	}
}

func queryServers(target string) ([]netip.AddrPort, error) {
	conn, err := net.Dial("udp4", target)
	if err != nil {
		return nil, err
	}
	defer conn.Close()
	if err := conn.SetDeadline(time.Now().Add(queryTimeout)); err != nil {
		return nil, err
	}
	if _, err := fmt.Fprintf(conn, "\xff\xff\xff\xffgetservers %s %d full empty", gameName, gameProtocol); err != nil {
		return nil, err
	}
	var servers []netip.AddrPort
	buffer := make([]byte, 65536)
	for {
		size, err := conn.Read(buffer)
		if err != nil {
			return servers, err
		}
		part, last := parseServerList(buffer[:size])
		servers = append(servers, part...)
		if last {
			return servers, nil
		}
	}
}
