//go:build vein

package vein

import (
	"bytes"
	"context"
	"crypto/ecdh"
	"crypto/hkdf"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"net"
	"net/netip"
	"sync/atomic"
	"testing"
	"time"
)

func testSocket(t *testing.T) *net.UDPConn {
	t.Helper()
	c, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	return c
}

func readPacket(t *testing.T, conn *net.UDPConn) []byte {
	t.Helper()
	if err := conn.SetReadDeadline(time.Now().Add(2 * time.Second)); err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, 1500)
	n, _, err := conn.ReadFromUDP(buf)
	if err != nil {
		t.Fatal(err)
	}
	return buf[:n]
}

func TestAuthenticatedPackets(t *testing.T) {
	peer := netip.MustParseAddrPort("127.0.0.1:4900")
	var psk [32]byte
	rand.Read(psk[:])
	priv, err := ecdh.X25519().GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	h := append([]byte{hello, version, 0, 5}, priv.PublicKey().Bytes()...)
	h = append(h, mac(psk, "vein hello", h)...)
	now := time.Now()
	if ch, _ := accept([32]byte{}, peer, h, now); ch != nil {
		t.Fatal("wrong pairing accepted")
	}
	server, _ := accept(psk, peer, h, now)
	if server == nil || server.payload != 1200 {
		t.Fatal("handshake or MTU negotiation failed")
	}
	client := channel{out: server.in, id: server.id}
	msg := client.seal(make([]byte, 0, 100), ready, 1, []byte{1, 0, 0, 0})
	bad := bytes.Clone(msg)
	bad[0] = bye
	if _, ok := server.open(bad, peer, now); ok || server.rx != 0 {
		t.Fatal("accepted a changed header")
	}
	if _, ok := server.open(msg, netip.AddrPortFrom(peer.Addr(), 4901), now); ok {
		t.Fatal("wrong peer accepted")
	}
	if _, ok := server.open(bytes.Clone(msg), peer, now); !ok {
		t.Fatal("valid packet rejected")
	}
	if _, ok := server.open(msg, peer, now); ok {
		t.Fatal("duplicate accepted")
	}
}

func TestModeChangeAndPacketRepair(t *testing.T) {
	conn, peer := testSocket(t), testSocket(t)
	s := &session{
		channel: &channel{peer: peer.LocalAddr().(*net.UDPAddr).AddrPort(), id: 19, out: gcm(make([]byte, 32)), payload: 1120},
		conn:    conn, core: newCore(), start: time.Now(), floor: 1, request: make(chan struct{}, 1),
	}
	defer s.core.close()
	idr := []byte{0, 0, 1, 64, 1, 42, 0, 0, 1, 66, 1, 42, 0, 0, 1, 68, 1, 42, 0, 0, 1, 38, 1, 99}
	s.frame(Frame{640, 360, append(bytes.Clone(idr), make([]byte, 1600)...)})
	s.sendPart()
	s.sendPart()
	if readPacket(t, peer)[0] != mode {
		t.Fatal("missing initial mode")
	}
	lost := readPacket(t, peer)
	if lost[0] != video || readPacket(t, peer)[0] != video {
		t.Fatal("missing video fragments")
	}
	// Age the cached datagrams deterministically without sleeping.
	s.start = s.start.Add(-20 * time.Millisecond)
	report := make([]byte, 36)
	report[0], report[8], report[16], report[24], report[28] = 2, 3, 1, 1, 2
	s.receive(ack, report)
	if !bytes.Equal(lost, readPacket(t, peer)) || s.confirmed != 1 {
		t.Fatal("failed to repair the original datagram")
	}
	s.frame(Frame{1280, 720, idr[18:]})
	if readPacket(t, peer)[0] != mode || s.modeID != 2 || !s.needKey || s.picture != 1 {
		t.Fatal("reused old parameter sets after resolution change")
	}
	s.frame(Frame{1280, 720, idr})
	s.sendPart()
	if readPacket(t, peer)[0] != video || s.picture != 2 || s.needKey {
		t.Fatal("new IDR did not resume capture")
	}
}

func TestStereoRepairInsteadOfContinuousDuplication(t *testing.T) {
	conn, peer := testSocket(t), testSocket(t)
	s := &session{
		channel: &channel{peer: peer.LocalAddr().(*net.UDPAddr).AddrPort(), id: 4, out: gcm(make([]byte, 32)), payload: 1120},
		conn:    conn, core: newCore(), start: time.Now(), floor: 1,
	}
	defer s.core.close()
	var lost []byte
	for n := 1; n <= 4; n++ {
		p := PCM{byte(n)}
		s.sound(&p, false)
		b := readPacket(t, peer)
		if b[0] != audioMessage || s.tx != uint64(n) {
			t.Fatal("continuous stereo should cost one datagram per 5 ms")
		}
		if n == 2 {
			lost = b
		}
	}
	s.start = s.start.Add(-20 * time.Millisecond)
	report := make([]byte, 36)
	report[0], report[8], report[24], report[28] = 2, 4, 1, 6
	s.receive(ack, report)
	if !bytes.Equal(lost, readPacket(t, peer)) {
		t.Fatal("did not repair missing stereo period")
	}
}

func TestAudioInsideKeyframe(t *testing.T) {
	conn, peer := testSocket(t), testSocket(t)
	s := &session{
		channel: &channel{peer: peer.LocalAddr().(*net.UDPAddr).AddrPort(), id: 5, out: gcm(make([]byte, 32)), payload: 1120},
		conn:    conn, core: newCore(), start: time.Now(), floor: 1, request: make(chan struct{}, 1),
	}
	defer s.core.close()
	idr := []byte{0, 0, 1, 64, 1, 42, 0, 0, 1, 66, 1, 42, 0, 0, 1, 68, 1, 42, 0, 0, 1, 38, 1, 99}
	s.frame(Frame{1920, 1080, append(idr, bytes.Repeat([]byte{0xac}, 4500)...)})
	if len(s.parts) < 4*s.payload || s.tx != 1 {
		t.Fatal("keyframe monopolized the sender")
	}
	s.sendPart()
	remaining := bytes.Clone(s.parts)
	s.sound(&PCM{1}, false)
	s.receive(input, make([]byte, 8))
	if !bytes.Equal(remaining, s.parts) {
		t.Fatal("audio or input overwrote unsent video")
	}
	s.sendPart()
	for _, want := range []byte{mode, video, audioMessage, inputAck, video} {
		if got := readPacket(t, peer)[0]; got != want {
			t.Fatalf("received %d instead of %d", got, want)
		}
	}
}

func TestReconnectAndRevocation(t *testing.T) {
	server, peer := testSocket(t), testSocket(t)
	addr := server.LocalAddr().(*net.UDPAddr)
	var psk [32]byte
	rand.Read(psk[:])
	var allowed, control atomic.Bool
	allowed.Store(true)
	control.Store(true)
	opened := make(chan *testConsole, 3)
	var capturing, recording, overlap atomic.Bool
	soundStarted := make(chan struct{}, 1)
	platform := Platform{
		Authorized: allowed.Load,
		Audio: func(ctx context.Context, _ chan<- PCM) {
			if recording.Swap(true) {
				overlap.Store(true)
			}
			soundStarted <- struct{}{}
			<-ctx.Done()
			recording.Store(false)
		},
		OpenInput: func() Console {
			if !control.Load() {
				return nil
			}
			c := &testConsole{closed: make(chan struct{})}
			opened <- c
			return c
		},
		Capture: func(ctx context.Context, _ chan<- Frame, _ <-chan struct{}) {
			if capturing.Swap(true) {
				overlap.Store(true)
			}
			<-ctx.Done()
			capturing.Store(false)
		},
	}
	done := make(chan struct{})
	changes := make(chan replacement)
	go func(initial [32]byte) { defer close(done); serve(server, initial, platform, changes) }(psk)
	defer func() { server.Close(); <-done }()
	send := func(b []byte) {
		t.Helper()
		if _, err := peer.WriteToUDP(b, addr); err != nil {
			t.Fatal(err)
		}
	}
	connect := func(caps byte) *channel {
		t.Helper()
		priv, err := ecdh.X25519().GenerateKey(rand.Reader)
		if err != nil {
			t.Fatal(err)
		}
		h := append([]byte{hello, version, 0, 5}, priv.PublicKey().Bytes()...)
		packet := append(h, mac(psk, "vein hello", h)...)
		send(packet)
		w := readPacket(t, peer)
		for w[0] != welcome {
			w = readPacket(t, peer)
		}
		if len(w) != 72 || !hmac.Equal(w[40:], mac(psk, "vein welcome", w[:40], h[4:])) {
			t.Fatal("invalid welcome")
		}
		send(packet)
		if !bytes.Equal(w, readPacket(t, peer)) {
			t.Fatal("duplicate hello replaced the pending session")
		}
		pub, err := ecdh.X25519().NewPublicKey(w[8:40])
		if err != nil {
			t.Fatal(err)
		}
		shared, err := priv.ECDH(pub)
		if err != nil {
			t.Fatal(err)
		}
		keys, err := hkdf.Key(sha256.New, append(shared, psk[:]...), append(priv.PublicKey().Bytes(), w[8:40]...), "vein 1 keys", 64)
		if err != nil {
			t.Fatal(err)
		}
		c := &channel{peer: addr.AddrPort(), id: le.Uint32(w[4:]), out: gcm(keys[:32]), in: gcm(keys[32:])}
		send(c.seal(make([]byte, 0, 64), ready, 1, []byte{caps, 0, 0, 0}))
		return c
	}
	press := func(c *channel) {
		t.Helper()
		data := make([]byte, 32)
		data[4], data[10], data[12], data[16] = 2, 1, 30, 1
		send(c.seal(make([]byte, 0, 64), input, 1, data))
		for i := 0; i < 4; i++ {
			msg := readPacket(t, peer)
			body, ok := c.open(msg, c.peer, time.Now())
			if ok && msg[0] == inputAck && len(body) == 4 && le.Uint32(body) == 2 {
				return
			}
		}
		t.Fatal("no input acknowledgement")
	}
	waitClose := func(c *testConsole) {
		t.Helper()
		select {
		case <-c.closed:
		case <-time.After(2 * time.Second):
			t.Fatal("console still held")
		}
		if len(c.reports) != 1 || c.reports[0][2] != 4 {
			t.Fatalf("expected held A at cleanup: %v", c.reports)
		}
	}
	press(connect(1))
	first := <-opened
	if recording.Load() {
		t.Fatal("audio started without client capability")
	}
	press(connect(1 | capAudio))
	select {
	case <-soundStarted:
	case <-time.After(2 * time.Second):
		t.Fatal("audio-capable client did not start audio")
	}
	waitClose(first)
	second := <-opened
	rand.Read(psk[:])
	change := replacement{psk, platform, make(chan struct{})}
	changes <- change
	<-change.applied
	waitClose(second)
	if capturing.Load() || recording.Load() {
		t.Fatal("rotation returned before releasing capture")
	}
	press(connect(1))
	third := <-opened
	allowed.Store(false)
	waitClose(third)
	control.Store(false)
	allowed.Store(true)
	press(connect(1)) // View-only peers still need input ACKs to stop retries.
	if len(opened) != 0 || overlap.Load() {
		t.Fatal("view-only input opened or overlapping capture owners")
	}
}
