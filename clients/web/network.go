package main

import (
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/netip"
	"regexp"
	"slices"
	"sort"
	"strconv"
	"strings"
	"time"

	"golang.org/x/net/dns/dnsmessage"
	"golang.org/x/net/ipv4"
	"golang.org/x/net/ipv6"
)

const serviceName = "_vein._udp.local."
const maxNearby = 64
const maxHostAddresses = 8

type nearby struct {
	Name    string   `json:"name"`
	Address string   `json:"address"`
	Version string   `json:"version,omitempty"`
	Aliases []string `json:"aliases,omitempty"`
}

// DNS-SD can split the SRV, TXT and host records across packets, especially
// on a VM host. Keep just this search's results, separated by sender (including
// the IPv6 zone) so two hosts cannot supply different parts of the same entry.
type recordKey struct {
	from netip.Addr
	name string
}

type service struct {
	label, target, address, version string
	port                            uint16
}

type announcements struct {
	services map[recordKey]service
	hosts    map[recordKey][]netip.Addr
}

func newAnnouncements() announcements {
	return announcements{make(map[recordKey]service), make(map[recordKey][]netip.Addr)}
}

func (a announcements) host(k recordKey, ip netip.Addr, ttl uint32) {
	if ip.Is4In6() || !ip.IsGlobalUnicast() || !validHost(ip.String()) {
		return
	}
	ips := a.hosts[k]
	if i := slices.Index(ips, ip); i >= 0 {
		if ttl == 0 {
			a.hosts[k] = slices.Delete(ips, i, i+1)
		}
	} else if ttl != 0 && (len(ips) > 0 || len(a.hosts) < maxNearby) && len(ips) < maxHostAddresses {
		a.hosts[k] = append(ips, ip)
	}
}

// Never read keys or links from network TXT records. A suggestion can only
// point at an existing saved address or help check a private invitation.
func (a announcements) receive(b []byte, from netip.Addr) {
	var m dnsmessage.Message
	if from.IsLoopback() || m.Unpack(b) != nil || !m.Response || m.RCode != dnsmessage.RCodeSuccess {
		return
	}
	for _, r := range append(m.Answers, m.Additionals...) {
		if r.Header.Class&0x7fff != dnsmessage.ClassINET {
			continue
		}
		name := r.Header.Name.String()
		k := recordKey{from, strings.ToLower(name)}
		switch rr := r.Body.(type) {
		case *dnsmessage.PTRResource:
			if k.name == serviceName && r.Header.TTL == 0 {
				delete(a.services, recordKey{from, strings.ToLower(rr.PTR.String())})
			}
			continue
		case *dnsmessage.AResource:
			a.host(k, netip.AddrFrom4(rr.A), r.Header.TTL)
			continue
		case *dnsmessage.AAAAResource:
			a.host(k, netip.AddrFrom16(rr.AAAA), r.Header.TTL)
			continue
		}
		if !strings.HasSuffix(k.name, "."+serviceName) {
			continue
		}
		label := name[:len(name)-len(serviceName)-1]
		s, exists := a.services[k]
		if (!exists && len(a.services) >= maxNearby) || !validName(label) || strings.TrimSpace(label) == "" {
			continue
		}
		switch rr := r.Body.(type) {
		case *dnsmessage.SRVResource:
			if r.Header.TTL == 0 || rr.Port == 0 || rr.Target.String() == "." {
				delete(a.services, k)
				continue
			}
			s.label, s.target, s.port = label, strings.ToLower(rr.Target.String()), rr.Port
		case *dnsmessage.TXTResource:
			if r.Header.TTL == 0 {
				continue
			}
			s.address, s.version = "", ""
			for _, field := range rr.TXT {
				key, value, ok := strings.Cut(field, "=")
				if !ok {
					continue
				}
				switch strings.ToLower(key) {
				case "address":
					if ip := net.ParseIP(value); ip != nil && !ip.IsLoopback() && validHost(value) {
						s.address = ip.String()
					}
				case "version":
					if versionPattern.MatchString(value) {
						s.version = strings.TrimPrefix(value, "v")
					}
				}
			}
		default:
			continue
		}
		a.services[k] = s
	}
}

func (a announcements) suggestions() map[string]nearby {
	found := make(map[string]nearby)
	for k, s := range a.services {
		if s.port == 0 {
			continue
		}
		port := strconv.Itoa(int(s.port))
		d := nearby{Name: s.label, Version: s.version}
		if s.address != "" {
			// An explicit binding applies to this display alone. Other
			// addresses on the same host may lead to a different display.
			d.Address = net.JoinHostPort(s.address, port)
		} else {
			ips := a.hosts[recordKey{k.from, s.target}]
			host := k.from.WithZone("")
			if k.from.Is6() && k.from.IsLinkLocalUnicast() {
				// A link-local source needs a local interface zone. Use
				// the SRV target's routable IPv6 address instead.
				i := slices.IndexFunc(ips, netip.Addr.Is6)
				if i < 0 {
					continue
				}
				host = ips[i]
			}
			if !validHost(host.String()) {
				continue
			}
			d.Address = net.JoinHostPort(host.String(), port)
			for _, ip := range ips {
				if ip != host {
					d.Aliases = append(d.Aliases, net.JoinHostPort(ip.String(), port))
				}
			}
			slices.Sort(d.Aliases)
		}
		found[d.Address] = d
	}
	return found
}

type multicast interface {
	SetMulticastInterface(*net.Interface) error
	SetMulticastLoopback(bool) error
	JoinGroup(*net.Interface, net.Addr) error
}

// Full mDNS answers can span multiple packets. Legacy unicast replies from
// Avahi stop at 512 bytes, so use those only if we cannot share port 5353.
// Select each link explicitly: an isolated LAN may have no default route.
func browse(network string, links []net.Interface, query []byte, until time.Time) map[string]nearby {
	found := newAnnouncements()
	group := net.UDPAddr{IP: net.IPv4(224, 0, 0, 251), Port: 5353}
	if network == "udp6" {
		group.IP = net.ParseIP("ff02::fb")
	}
	var c *net.UDPConn
	first := -1
	for i := range links {
		if conn, err := net.ListenMulticastUDP(network, &links[i], &group); err == nil {
			c, first = conn, i
			break
		}
	}
	if c == nil {
		conn, err := net.ListenUDP(network, nil)
		if err != nil {
			return found.suggestions()
		}
		c = conn
	}
	defer c.Close()
	c.SetDeadline(until)
	var m multicast
	if network == "udp4" {
		p := ipv4.NewPacketConn(c)
		p.SetMulticastTTL(255)
		m = p
	} else {
		p := ipv6.NewPacketConn(c)
		p.SetMulticastHopLimit(255)
		m = p
	}
	m.SetMulticastLoopback(true)
	var joined []net.Interface
	for i, link := range links {
		if first < 0 || i == first || m.JoinGroup(&link, &group) == nil {
			joined = append(joined, link)
		}
	}
	// Responders suppress duplicate answers for a second after announcing
	// or answering a previous search. Retry once within the same time budget.
	for _, deadline := range []time.Time{until.Add(-550 * time.Millisecond), until} {
		sent := false
		for _, link := range joined {
			if m.SetMulticastInterface(&link) != nil {
				continue
			}
			if network == "udp6" {
				group.Zone = strconv.Itoa(link.Index)
			}
			if _, err := c.WriteToUDP(query, &group); err == nil {
				sent = true
			}
		}
		c.SetReadDeadline(deadline)
		var buf [9000]byte
		for sent {
			n, src, err := c.ReadFromUDPAddrPort(buf[:])
			if err != nil {
				break
			}
			if src.Port() == 5353 {
				found.receive(buf[:n], src.Addr())
			}
		}
	}
	return found.suggestions()
}

func discover() []nearby {
	result := []nearby{}
	query := dnsmessage.Message{
		Questions: []dnsmessage.Question{{
			Name: dnsmessage.MustNewName(serviceName), Type: dnsmessage.TypePTR, Class: dnsmessage.ClassINET,
		}},
	}
	b, err := query.Pack()
	if err != nil {
		return result
	}
	interfaces, err := net.Interfaces()
	if err != nil {
		return result
	}
	var links []net.Interface
	for _, link := range interfaces {
		if link.Flags&(net.FlagUp|net.FlagMulticast|net.FlagLoopback) == net.FlagUp|net.FlagMulticast {
			links = append(links, link)
		}
	}
	until := time.Now().Add(1600 * time.Millisecond)
	v6 := make(chan map[string]nearby, 1)
	go func() { v6 <- browse("udp6", links, b, until) }()
	return mergeNearby(browse("udp4", links, b, until), <-v6)
}

// A dual-stack server may answer twice. Match the same instance through
// its advertised addresses and port, never by display name alone.
func mergeNearby(found, v6 map[string]nearby) []nearby {
	for address, d := range v6 {
		if found[address].Name != "" {
			continue
		}
		duplicate := false
		for addr, v4 := range found {
			if v4.Name != d.Name || !(slices.Contains(d.Aliases, addr) || slices.Contains(v4.Aliases, address)) {
				continue
			}
			if !slices.Contains(v4.Aliases, address) {
				v4.Aliases = append(v4.Aliases, address)
			}
			if v4.Version == "" {
				v4.Version = d.Version
			}
			found[addr] = v4
			duplicate = true
			break
		}
		if !duplicate && len(found) < maxNearby {
			found[address] = d
		}
	}
	result := make([]nearby, 0, len(found))
	for _, d := range found {
		result = append(result, d)
	}
	sort.Slice(result, func(i, j int) bool {
		if result[i].Name == result[j].Name {
			return result[i].Address < result[j].Address
		}
		return result[i].Name < result[j].Name
	})
	return result
}

var versionPattern = regexp.MustCompile(`^v?[0-9]{1,8}\.[0-9]{1,8}\.[0-9]{1,8}$`)

func newer(latest, current string) bool {
	if !versionPattern.MatchString(latest) || !versionPattern.MatchString(current) {
		return false
	}
	a, b := strings.Split(strings.TrimPrefix(latest, "v"), "."), strings.Split(strings.TrimPrefix(current, "v"), ".")
	for i := range a {
		x, _ := strconv.Atoi(a[i])
		y, _ := strconv.Atoi(b[i])
		if x != y {
			return x > y
		}
	}
	return false
}

func checkUpdate() string {
	const unavailable = "Couldn’t reach GitHub. Try again later or check Downloads."
	c := &http.Client{Timeout: 8 * time.Second}
	resp, err := c.Get("https://api.github.com/repos/blooddownunder/vein/releases/latest")
	if err != nil {
		return unavailable
	}
	defer resp.Body.Close()
	var result struct {
		Tag string `json:"tag_name"`
	}
	if resp.StatusCode != 200 || json.NewDecoder(io.LimitReader(resp.Body, 1<<20)).Decode(&result) != nil || !versionPattern.MatchString(result.Tag) {
		return unavailable
	}
	if newer(result.Tag, release) {
		return "Vein " + result.Tag + " is available. Open Downloads to update."
	}
	return "You’re up to date. Latest public version: " + result.Tag + "."
}
