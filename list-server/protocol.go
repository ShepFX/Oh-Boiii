package main

import (
	"bytes"
	"encoding/binary"
	"net/netip"
	"strings"
)

const (
	gameName = "T7"

	// maxPacket keeps replies below the size at which networks split packets.
	maxPacket = 1200
)

var (
	oobPrefix      = []byte("\xff\xff\xff\xff")
	listHeader     = []byte("\xff\xff\xff\xffgetserversResponse\n")
	endOfList      = []byte("\\EOT\x00\x00\x00")
	carrierGradeIP = netip.MustParsePrefix("100.64.0.0/10")
)

// parsePacket splits a connectionless packet into its lower case command and
// the text after the one separator character.
func parsePacket(packet []byte) (command, payload string, ok bool) {
	body, ok := bytes.CutPrefix(packet, oobPrefix)
	if !ok {
		return "", "", false
	}
	text := strings.TrimRight(string(body), "\x00")
	end := strings.IndexAny(text, " \n\\")
	if end < 0 {
		return strings.ToLower(text), "", text != ""
	}
	command, payload = text[:end], text[end:]
	if payload[0] != '\\' {
		payload = payload[1:]
	}
	return strings.ToLower(command), payload, command != ""
}

// parseInfo reads the game's \key\value\key\value text.
func parseInfo(text string) map[string]string {
	parts := strings.Split(strings.TrimPrefix(strings.TrimSpace(text), "\\"), "\\")
	info := make(map[string]string, len(parts)/2)
	for i := 0; i+1 < len(parts); i += 2 {
		info[strings.ToLower(parts[i])] = parts[i+1]
	}
	return info
}

// buildServerList packs addresses into as many packets as they need. Each
// server is a backslash, four address bytes and two port bytes. The last
// packet ends with an EOT entry.
func buildServerList(servers []netip.AddrPort) [][]byte {
	var packets [][]byte
	packet := bytes.Clone(listHeader)
	for _, server := range servers {
		if len(packet)+2*len(endOfList) > maxPacket {
			packets = append(packets, packet)
			packet = bytes.Clone(listHeader)
		}
		ip := server.Addr().As4()
		packet = append(packet, '\\')
		packet = append(packet, ip[:]...)
		packet = binary.BigEndian.AppendUint16(packet, server.Port())
	}
	return append(packets, append(packet, endOfList...))
}

// parseServerList reads one packet's worth of servers and says whether it was
// the last packet.
func parseServerList(packet []byte) (servers []netip.AddrPort, last bool) {
	data, ok := bytes.CutPrefix(packet, listHeader)
	for ok && len(data) >= len(endOfList) && data[0] == '\\' {
		if bytes.HasPrefix(data, endOfList) {
			return servers, true
		}
		ip := netip.AddrFrom4([4]byte(data[1:5]))
		servers = append(servers, netip.AddrPortFrom(ip, binary.BigEndian.Uint16(data[5:7])))
		data = data[7:]
	}
	return servers, false
}

// parseLocalEndpoint accepts only an address on a home network. Anything else
// could be used to point other players' packets at a stranger.
func parseLocalEndpoint(text string) netip.AddrPort {
	endpoint, err := netip.ParseAddrPort(text)
	if err != nil || !endpoint.Addr().Is4() || endpoint.Port() < 1024 {
		return netip.AddrPort{}
	}
	if !endpoint.Addr().IsPrivate() && !carrierGradeIP.Contains(endpoint.Addr()) {
		return netip.AddrPort{}
	}
	return endpoint
}

func validToken(token string) bool {
	if len(token) < 8 || len(token) > 64 {
		return false
	}
	for _, c := range []byte(token) {
		switch {
		case c >= '0' && c <= '9', c >= 'a' && c <= 'z', c >= 'A' && c <= 'Z', c == '-', c == '_':
		default:
			return false
		}
	}
	return true
}
