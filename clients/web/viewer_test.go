package main

import (
	"bufio"
	"context"
	"crypto/ecdh"
	"crypto/hmac"
	"crypto/rand"
	"encoding/json"
	"fmt"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"golang.org/x/net/dns/dnsmessage"
)

func TestMultipleAddresses(t *testing.T) {
	// The same name resolves to an idle IPv6 socket and a working IPv4
	// display. A lost enrollment reply left both credentials on disk.
	server, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	port := server.LocalAddr().(*net.UDPAddr).Port
	idle, err := net.ListenUDP("udp6", &net.UDPAddr{IP: net.IPv6loopback, Port: port})
	if err != nil {
		t.Skip("IPv6 loopback unavailable")
	}
	defer idle.Close()
	ips := []net.IPAddr{{IP: net.IPv6loopback}, {IP: net.IPv4(127, 0, 0, 1)}}
	d, err := parseLink("vein://dual.test?invite=" + strings.Repeat("51", 32))
	if err != nil {
		t.Fatal(err)
	}
	key, err := ecdh.X25519().GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	server.SetReadDeadline(time.Now().Add(4 * time.Second))
	go func() {
		var buf [128]byte
		for {
			n, peer, err := server.ReadFromUDP(buf[:])
			if err != nil {
				return
			}
			if n == 68 && hmac.Equal(buf[36:n], mac(keyBytes(d.Key), "vein hello", buf[:36])) {
				welcome := append([]byte{2, 1, 1, 0, 42, 0, 0, 0}, key.PublicKey().Bytes()...)
				server.WriteToUDP(append(welcome, mac(keyBytes(d.Key), "vein welcome", welcome, buf[4:36])...), peer)
				return
			}
		}
	}()
	w, err := dialAddresses(context.Background(), d, "watch", ips, port)
	if err != nil {
		t.Fatal(err)
	}
	defer w.conn.Close()
	if w.id != 42 || !w.managed || w.conn.RemoteAddr().String() != server.LocalAddr().String() {
		t.Fatal("connected to the wrong display")
	}
	idle.SetReadDeadline(time.Now().Add(time.Second))
	var buf [128]byte
	for _, credential := range []string{d.Invite, d.Key} {
		n, err := idle.Read(buf[:])
		if err != nil || n != 68 || !hmac.Equal(buf[36:n], mac(keyBytes(credential), "vein hello", buf[:36])) {
			t.Fatal("did not try both credentials on the first address")
		}
	}
	// Cancel while waiting on the first address. No second HELLO or READY
	// should be sent after the viewer has returned to the saved list.
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() {
		w, err := dialAddresses(ctx, d, "take", ips, port)
		if w != nil {
			w.conn.Close()
		}
		done <- err
	}()
	idle.SetReadDeadline(time.Now().Add(time.Second))
	if n, err := idle.Read(buf[:]); err != nil || n != 68 {
		t.Fatal("missing initial HELLO")
	}
	cancel()
	select {
	case err := <-done:
		if err != context.Canceled {
			t.Fatalf("unexpected dial result: %v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("disconnect did not cancel the dial")
	}
	idle.SetReadDeadline(time.Now().Add(50 * time.Millisecond))
	if n, err := idle.Read(buf[:]); err == nil || n > 0 {
		t.Fatal("continued to dial after disconnect")
	}
}

func TestInvitation(t *testing.T) {
	key := strings.Repeat("51", 32)
	link := "vein://[fd00::1]:4900?name=Work%20Mac&invite=" + key + "&role=view"
	d, err := parseLink(link)
	if err != nil || !d.View || d.Address != "[fd00::1]:4900" || d.Name != "Work Mac" || !d.Pending || d.Key == key {
		t.Fatal("bad invitation")
	}
	legacy, err := parseLink("vein://computer.local?key=" + key)
	if err != nil || legacy.Address != "computer.local:4900" || legacy.Pending {
		t.Fatal("legacy default port")
	}
	for _, invalid := range []string{
		"https://x:4900?key=" + key, "vein://name@pc:4900?invite=" + key, link + "&key=" + key,
		link + "&invite=" + key, "vein://pc:0?invite=" + key, "vein://pc:4900?invite=1234",
		"vein://pc:4900?key=" + strings.Repeat("00", 32), link + "#bad", link + "&role=control",
		"vein://pc:?invite=" + key, "vein://999.1.2.3?invite=" + key, "vein://0.1.2.3?key=" + key,
		"vein://pc?key=" + key + "&name=a%0A", "vein://pc?key=" + key + "&name=ab%E2%80%AE",
		"vein://[::]?key=" + key, "vein://pc:65536?key=" + key, "vein://224.0.0.1?key=" + key,
		"vein://[fe80::1]?key=" + key, "vein://[febf::2]?key=" + key,
	} {
		if _, err := parseLink(invalid); err == nil {
			t.Fatal("accepted malformed invitation")
		}
	}
	l := library(t.TempDir())
	if err := os.Chmod(string(l), 0700); err != nil {
		t.Fatal(err)
	}
	if err := l.save(d); err != nil {
		t.Fatal(err)
	}
	data, err := l.read(d.ID)
	if err != nil || data.Key != d.Key || data.Invite != key {
		t.Fatal("cannot recover an interrupted claim")
	}
	repeat, _ := parseLink(link)
	repeat, err = l.enroll(repeat)
	if err != nil || repeat.ID != d.ID || repeat.Key != d.Key {
		t.Fatal("rescanning a pending link must preserve the original device key")
	}
	rows, err := l.list()
	if err != nil || len(rows) != 1 {
		t.Fatal("missing saved display")
	}
	b, _ := json.Marshal(rows)
	if strings.Contains(string(b), key) || strings.Contains(string(b), d.Key) {
		t.Fatal("list exposed a key")
	}
	d.Pending, d.Invite = false, ""
	if err := l.save(d); err != nil {
		t.Fatal(err)
	}
	raw, err := os.ReadFile(filepath.Join(string(l), d.ID+deviceExt))
	if err != nil || len(raw) == 0 {
		t.Fatal("missing device record")
	}
	if runtime.GOOS == "windows" && (strings.Contains(string(raw), d.Key) || json.Valid(raw)) {
		t.Fatal("Windows device was not protected")
	}
	confirmed, err := l.read(d.ID)
	if err != nil || confirmed.Invite != "" || confirmed.Key != d.Key || strings.Contains(string(raw), key) {
		t.Fatal("kept spent invitation")
	}
	other, _ := parseLink(strings.Replace(link, key, strings.Repeat("ef", 32), 1))
	other, err = l.enroll(other)
	if err != nil || other.Key == d.Key || other.ID == d.ID {
		t.Fatal("a different invitation must not overwrite the working device")
	}
	if err = os.WriteFile(filepath.Join(string(l), other.ID+deviceExt), []byte("{"), 0600); err != nil {
		t.Fatal(err)
	}
	rows, err = l.list()
	if err != nil || len(rows) != 2 || rows[0].ID != d.ID || !rows[1].Broken {
		t.Fatal("damaged entries should leave other displays usable")
	}
	for _, address := range []string{"", "pc", "pc:0", "pc:65536", "[::]:4900", "224.0.0.1:4900", "bad\nname:4900"} {
		other.Address = address
		if err := l.save(other); err != nil {
			t.Fatal(err)
		}
		if _, err := l.read(other.ID); err == nil {
			t.Fatal("damaged address accepted")
		}
	}
	if runtime.GOOS != "windows" {
		if err := os.Chmod(string(l), 0755); err != nil {
			t.Fatal(err)
		}
		if _, err := l.read(d.ID); err == nil || l.forget(d.ID) == nil {
			t.Fatal("accessed a directory that was no longer private")
		}
		if err := os.Chmod(string(l), 0700); err != nil {
			t.Fatal(err)
		}
	}
	if l.forget("../outside") == nil || l.forget(d.ID) != nil {
		t.Fatal("forget")
	}
}

func TestSavedComputerEdits(t *testing.T) {
	l := library(t.TempDir())
	if err := os.Chmod(string(l), 0700); err != nil {
		t.Fatal(err)
	}
	d, err := parseLink("vein://lab.local?name=Lab&role=view&invite=" + strings.Repeat("29", 32))
	if err != nil || l.save(d) != nil {
		t.Fatal("save pending record")
	}
	for _, edit := range [][2]string{{"", d.Address}, {"Desk\nLab", d.Address}, {"Desk", "::"}, {"Desk", "pc:65536"}} {
		if err := l.edit(d.ID, d.Address, edit[0], edit[1]); err == nil {
			t.Fatal("invalid edit accepted")
		}
	}
	const address = "[fd00::5]:4902"
	if err := l.edit(d.ID, d.Address, "Desk", address); err != nil {
		t.Fatal(err)
	}
	if l.confirmed(d) == nil || l.edit(d.ID, d.Address, "Old", d.Address) == nil {
		t.Fatal("stale connection or edit allowed")
	}
	next, err := l.read(d.ID)
	if err != nil || next.Name != "Desk" || next.Address != address || next.Invite != d.Invite ||
		next.Key != d.Key || !next.View || !next.Pending {
		t.Fatal("edit changed the role or interrupted pairing")
	}
	if l.edit(d.ID, address, "Home", address) != nil || l.confirmed(next) != nil {
		t.Fatal("could not finish after renaming")
	}
	current, err := l.read(d.ID)
	if err != nil || current.Pending || current.Invite != "" || current.Key != d.Key || !current.View || current.Name != "Home" {
		t.Fatal("delayed confirmation reverted an edit")
	}
	if l.forget(d.ID) != nil || l.confirmed(current) == nil {
		t.Fatal("delayed confirmation restored a forgotten computer")
	}
	if rows, err := l.list(); err != nil || len(rows) != 0 {
		t.Fatal("forgotten display remained in the library")
	}
}

// Opening the Start menu shortcut twice launches two independent helpers.
// Each should resume the same pending device, and completing the connection
// in one must preserve a rename made in the other.
func TestSeparateViewerLaunches(t *testing.T) {
	link := func(i int) device {
		d, err := parseLink(fmt.Sprintf("vein://lab.local?name=Lab&invite=%064x", i))
		if err != nil {
			t.Fatal(err)
		}
		return d
	}
	const count = 8
	if dir := os.Getenv("VEIN_TEST_SECOND_LAUNCH"); dir != "" {
		l := library(dir)
		in := bufio.NewReader(os.Stdin)
		for i := 1; i <= count; i++ {
			d := link(i)
			fmt.Println("ready")
			if _, err := in.ReadByte(); err != nil {
				t.Fatal(err)
			}
			d, err := l.enroll(d)
			if err != nil {
				t.Fatal(err)
			}
			fmt.Println(d.ID)
			if _, err := in.ReadByte(); err != nil {
				t.Fatal(err)
			}
			if err := l.edit(d.ID, d.Address, "Desk", d.Address); err != nil {
				t.Fatal(err)
			}
		}
		return
	}
	l := library(t.TempDir())
	if err := os.Chmod(string(l), 0700); err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(t.Context(), 20*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, os.Args[0], "-test.run=^TestSeparateViewerLaunches$")
	cmd.Env = append(os.Environ(), "VEIN_TEST_SECOND_LAUNCH="+string(l))
	out, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	in, err := cmd.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	defer in.Close()
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	defer func() {
		if cmd.ProcessState == nil {
			cmd.Process.Kill()
			cmd.Wait()
		}
	}()
	results := bufio.NewScanner(out)
	for i := 1; i <= count; i++ {
		d := link(i)
		if !results.Scan() || results.Text() != "ready" {
			t.Fatalf("second launch failed: %s", results.Text())
		}
		fmt.Fprint(in, "p")
		d, err := l.enroll(d)
		if err != nil || !results.Scan() || results.Text() != d.ID {
			t.Fatal("two launches failed to share a single pending pairing")
		}
		fmt.Fprint(in, "e")
		if err := l.confirmed(d); err != nil {
			t.Fatal(err)
		}
	}
	if err := cmd.Wait(); err != nil {
		t.Fatal(err)
	}
	rows, err := l.list()
	if err != nil || len(rows) != count {
		t.Fatal("wrong number of saved computers")
	}
	for _, row := range rows {
		if row.Name != "Desk" || row.Pending {
			t.Fatal("concurrent edit and confirmation lost a change")
		}
	}
}

func TestLocalOnly(t *testing.T) {
	v := &viewer{token: "test-token", library: library(t.TempDir())}
	server := httptest.NewServer(v.handler())
	defer server.Close()
	v.host = server.Listener.Addr().String()
	req, _ := http.NewRequest("GET", server.URL, nil)
	req.Host = "other.example"
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != 403 {
		t.Fatal("unexpected host allowed")
	}
	for _, origin := range []string{"", "https://example.com", server.URL} {
		h := http.Header{"Origin": []string{origin}}
		c, resp, err := websocket.DefaultDialer.Dial("ws://"+v.host+"/session", h)
		if origin != server.URL {
			if err == nil || resp == nil || resp.StatusCode != 403 {
				t.Fatal("unexpected browser origin allowed")
			}
			resp.Body.Close()
			continue
		}
		if err != nil {
			t.Fatal(err)
		}
		c.WriteMessage(websocket.TextMessage, []byte("expired"))
		c.SetReadDeadline(time.Now().Add(time.Second))
		if _, _, err = c.ReadMessage(); err == nil {
			t.Fatal("expired launch link allowed")
		}
		c.Close()
	}
}

func TestFeedback(t *testing.T) {
	f := feedback{base: 1}
	const start = 1000000001
	if !f.note(start, 0) || f.base != start+1 || f.note(start, 0) {
		t.Fatal("first packet or replay")
	}
	if !f.note(start+2, 2) || f.base != start+1 || !f.note(start+1, 1) || f.base != start+3 {
		t.Fatal("out of order delivery")
	}
	if !f.note(start+6, 1) || f.base != start+5 {
		t.Fatal("floor")
	}
}

func TestDiscovery(t *testing.T) {
	header := func(name string) dnsmessage.ResourceHeader {
		return dnsmessage.ResourceHeader{Name: dnsmessage.MustNewName(name + "." + serviceName), Class: dnsmessage.ClassINET, TTL: 120}
	}
	srv := func(name string, port uint16) dnsmessage.Resource {
		return dnsmessage.Resource{Header: header(name), Body: &dnsmessage.SRVResource{Port: port, Target: dnsmessage.MustNewName("lab.local.")}}
	}
	txt := func(name string, fields ...string) dnsmessage.Resource {
		return dnsmessage.Resource{Header: header(name), Body: &dnsmessage.TXTResource{TXT: fields}}
	}
	gone := srv("Removed", 4905)
	gone.Header.TTL = 0
	msg := dnsmessage.Message{Header: dnsmessage.Header{Response: true}, Answers: []dnsmessage.Resource{srv("Lab", 4901), srv("VM", 4902)},
		Additionals: []dnsmessage.Resource{
			txt("vm", "address=fd00::3", "version=0.2.0", "invite=ignored"), srv("Bad hint", 4903),
			txt("Bad hint", "version=bad", "address=224.0.0.1", "address=unknown.example"),
			srv("control\ncode", 4904), gone,
		}}
	b, err := msg.Pack()
	if err != nil {
		t.Fatal(err)
	}
	a := newAnnouncements()
	a.receive(b, netip.MustParseAddr("192.168.1.50"))
	found := a.suggestions()
	vm, bad := found["[fd00::3]:4902"], found["192.168.1.50:4903"]
	if len(found) != 3 || found["192.168.1.50:4901"].Name != "Lab" || vm.Name != "VM" ||
		vm.Version != "0.2.0" || bad.Name != "Bad hint" || bad.Version != "" {
		t.Fatalf("wrong discovery results: %+v", found)
	}
	// IPv6 mDNS commonly replies from a link-local address. A zone-less
	// fe80:: address is unusable; a valid explicit binding still takes priority.
	a = newAnnouncements()
	src := netip.MustParseAddr("fe80::1%eth0")
	a.receive(b, src)
	found = a.suggestions()
	if len(found) != 1 || found["[fd00::3]:4902"].Name != "VM" {
		t.Fatalf("unexpected link-local address: %+v", found)
	}
	aaaa := func(name, ip string, ttl uint32) dnsmessage.Resource {
		return dnsmessage.Resource{
			Header: dnsmessage.ResourceHeader{Name: dnsmessage.MustNewName(name), Class: dnsmessage.ClassINET, TTL: ttl},
			Body:   &dnsmessage.AAAAResource{AAAA: [16]byte(net.ParseIP(ip))},
		}
	}
	msg.Additionals = append(msg.Additionals, aaaa("LAB.local.", "fd00::a", 120),
		aaaa("other.local.", "fd00::b", 120), aaaa("lab.local.", "fe80::8", 120),
		aaaa("lab.local.", "fd00::c", 0), txt("Lab", "address=fe80::1"))
	b, err = msg.Pack()
	if err != nil {
		t.Fatal(err)
	}
	a.receive(b, src)
	found = a.suggestions()
	if len(found) != 3 || found["[fd00::a]:4901"].Name != "Lab" || found["[fd00::3]:4902"].Name != "VM" ||
		found["[fd00::a]:4903"].Name != "Bad hint" {
		t.Fatalf("wrong IPv6 results: %+v", found)
	}
	// Avahi can split answers right between a VM's address and its port.
	// Late TXT data must replace the provisional address, without adding a
	// second row. Do not combine records across links or with loopback.
	a = newAnnouncements()
	send := func(from string, records ...dnsmessage.Resource) {
		t.Helper()
		reply := dnsmessage.Message{Header: dnsmessage.Header{Response: true}, Answers: records}
		packet, err := reply.Pack()
		if err != nil {
			t.Fatal(err)
		}
		a.receive(packet, netip.MustParseAddr(from))
	}
	send("127.0.0.1", srv("Lab", 4900))
	send("fe80::1%eth0", srv("Office", 4900))
	send("fe80::1%eth1", aaaa("lab.local.", "fd00::1", 120), txt("Office", "address=fd00::5"))
	if len(a.suggestions()) != 0 {
		t.Fatal("mixed replies from different links")
	}
	send("fe80::1%eth0", aaaa("lab.local.", "fd00::3", 120))
	if a.suggestions()["[fd00::3]:4900"].Name != "Office" {
		t.Fatal("missing separate host record")
	}
	send("fe80::1%eth0", txt("office", "address=fd00::4", "version=0.2.0"))
	if found = a.suggestions(); len(found) != 1 || found["[fd00::4]:4900"].Version != "0.2.0" {
		t.Fatalf("missed late binding: %+v", found)
	}
	gone = srv("Office", 4900)
	gone.Header.TTL = 0
	send("fe80::1%eth0", gone)
	if len(a.suggestions()) != 0 {
		t.Fatal("retained withdrawn service")
	}
	a = newAnnouncements()
	// Each family may list different addresses of a dual-stack computer.
	// Different bindings, even on the same host and port, must stay distinct.
	ip4 := dnsmessage.Resource{
		Header: dnsmessage.ResourceHeader{Name: dnsmessage.MustNewName("lab.local."), Class: dnsmessage.ClassINET, TTL: 120},
		Body:   &dnsmessage.AResource{A: [4]byte{192, 168, 1, 50}},
	}
	send("192.168.1.50", srv("Lab", 4900), srv("VM", 4901), txt("VM", "address=192.168.1.50"))
	v4 := a.suggestions()
	a = newAnnouncements()
	send("fe80::1%eth0", ip4, aaaa("lab.local.", "fd00::3", 120), srv("Lab", 4900), txt("Lab", "version=0.2.0"),
		srv("VM", 4901), txt("VM", "address=fd00::3"))
	send("fd00::5", srv("Lab", 4900))
	rows := mergeNearby(v4, a.suggestions())
	if len(rows) != 4 || rows[0].Address != "192.168.1.50:4900" || rows[0].Version != "0.2.0" ||
		!slices.Equal(rows[0].Aliases, []string{"[fd00::3]:4900"}) || rows[1].Address != "[fd00::5]:4900" ||
		len(rows[2].Aliases)+len(rows[3].Aliases) != 0 {
		t.Fatalf("incorrect dual-stack results: %+v", rows)
	}
	if !newer("v0.10.0", "0.2.1") || newer("v0.2.0", "0.2.0") || newer("v1.2.3-dev", "0.2.0") {
		t.Fatal("version comparison")
	}
}
