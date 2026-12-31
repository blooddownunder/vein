//go:build vein

package vein

import (
	"context"
	"crypto/ecdh"
	"crypto/hkdf"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"net"
	"path/filepath"
	"sync/atomic"
	"testing"
	"time"

	"NanoKVM-Server/authn"
)

// Exercise the managed listener with independent sockets and fresh traffic
// keys. A single fake capture stands in for the board's hardware encoder.
func TestSharedConsole(t *testing.T) {
	dir := t.TempDir()
	store := authn.NewStore(filepath.Join(dir, "accounts"))
	if err := store.Create("jo", "test password", authn.RoleUser, authn.PermConsoleControl); err != nil {
		t.Fatal(err)
	}
	var captures, starts, audioStarts, consoles atomic.Int32
	frames := make(chan Frame, 1)
	samples := make(chan PCM, 1)
	var lastConsole *testConsole
	m := NewManager(filepath.Join(dir, "vein.json"), store, "127.0.0.1:0", func(Pairing) Platform {
		return Platform{
			Capture: func(ctx context.Context, out chan<- Frame, _ <-chan struct{}) {
				captures.Add(1)
				starts.Add(1)
				defer captures.Add(-1)
				for {
					select {
					case <-ctx.Done():
						return
					case f := <-frames:
						select {
						case out <- f:
						case <-ctx.Done():
							return
						}
					}
				}
			},
			Audio: func(ctx context.Context, out chan<- PCM) {
				audioStarts.Add(1)
				for {
					select {
					case <-ctx.Done():
						return
					case p := <-samples:
						select {
						case out <- p:
						case <-ctx.Done():
							return
						}
					}
				}
			},
			OpenInput: func() Console {
				if lastConsole != nil {
					select {
					case <-lastConsole.closed:
					default:
						t.Error("old console still held during handover")
					}
				}
				consoles.Add(1)
				lastConsole = &testConsole{closed: make(chan struct{})}
				return lastConsole
			},
		}
	})
	defer m.Close()
	type client struct {
		socket *net.UDPConn
		wire   *channel
		key    [32]byte
		id     string
	}
	expect := func(c client, kind byte, state uint32) {
		t.Helper()
		for i := 0; i < 20; i++ {
			packet := readPacket(t, c.socket)
			body, ok := c.wire.open(packet, c.wire.peer, time.Now())
			if !ok || packet[0] != kind {
				continue
			}
			if kind == accessMessage && (len(body) != 20 || le.Uint32(body) != state) {
				t.Fatalf("expected access state %d, received %v", state, body)
			}
			return
		}
		t.Fatalf("missing packet %d", kind)
	}
	connect := func(c client, view bool, caps, want uint32) client {
		t.Helper()
		key := c.key
		body := le.AppendUint32(nil, capAccess|capVideo|caps)
		if c.id == "" {
			p, secret, err := newPairing(store, "jo", "192.168.1.5")
			if err != nil {
				t.Fatal(err)
			}
			p.Control = !view
			if err = m.activate(&p); err != nil {
				t.Fatal(err)
			}
			key, c.id = secret, p.ID
			rand.Read(c.key[:])
			body = append(body, c.key[:]...)
		}
		c.socket = testSocket(t)
		addr := m.live.conn.LocalAddr().(*net.UDPAddr)
		priv, err := ecdh.X25519().GenerateKey(rand.Reader)
		if err != nil {
			t.Fatal(err)
		}
		h := append([]byte{hello, version, 0, 5}, priv.PublicKey().Bytes()...)
		c.socket.WriteToUDP(append(h, mac(key, "vein hello", h)...), addr)
		w := readPacket(t, c.socket)
		if len(w) != 72 || w[2]&welcomeAccess == 0 || !hmac.Equal(w[40:], mac(key, "vein welcome", w[:40], h[4:])) {
			t.Fatal("managed handshake failed")
		}
		pub, err := ecdh.X25519().NewPublicKey(w[8:40])
		if err != nil {
			t.Fatal(err)
		}
		shared, err := priv.ECDH(pub)
		if err != nil {
			t.Fatal(err)
		}
		keys, err := hkdf.Key(sha256.New, append(shared, key[:]...), append(priv.PublicKey().Bytes(), w[8:40]...), "vein 1 keys", 64)
		if err != nil {
			t.Fatal(err)
		}
		c.wire = &channel{peer: addr.AddrPort(), id: le.Uint32(w[4:]), out: gcm(keys[:32]), in: gcm(keys[32:])}
		c.socket.WriteToUDP(c.wire.seal(make([]byte, 0, 100), ready, 1, body), addr)
		expect(c, accessMessage, want)
		return c
	}
	idr := []byte{0, 0, 1, 64, 1, 42, 0, 0, 1, 66, 1, 42, 0, 0, 1, 68, 1, 42, 0, 0, 1, 38, 1, 99}
	a := connect(client{}, false, capAudio, accessControl)
	b := connect(client{}, false, capAudio, accessBusy)
	frames <- Frame{640, 360, idr}
	expect(a, video, 0)
	samples <- PCM{46}
	expect(a, audioMessage, 0)
	b = connect(b, false, capTake|capAudio, accessControl)
	expect(a, accessMessage, accessMoved)
	frames <- Frame{640, 360, idr}
	expect(b, video, 0)
	samples <- PCM{16}
	expect(b, audioMessage, 0)
	if starts.Load() != 1 || audioStarts.Load() != 1 {
		t.Fatal("handover restarted hardware capture")
	}
	g := connect(client{}, true, capTake, accessView)
	v := connect(client{}, false, capView|capAudio, accessView)
	w := connect(client{}, true, 0, accessView)
	connect(client{}, true, 0, accessFull)
	frames <- Frame{640, 360, idr}
	for _, c := range []client{b, g, v, w} {
		expect(c, video, 0)
	}
	samples <- PCM{31}
	for _, c := range []client{b, v} {
		expect(c, audioMessage, 0)
	}
	if captures.Load() != 1 || consoles.Load() != 2 {
		t.Fatal("overlapping capture or viewer input")
	}
	a = connect(a, false, capTake, accessControl)
	expect(b, accessMessage, accessMoved)
	if err := revoke(m.path, g.id); err != nil {
		t.Fatal(err)
	}
	m.refresh()
	expect(g, accessMessage, accessRevoked)
	frames <- Frame{640, 360, idr}
	for _, c := range []client{a, v, w} {
		expect(c, video, 0)
	}
	samples <- PCM{53}
	expect(v, audioMessage, 0)
	if captures.Load() != 1 || starts.Load() != 1 || consoles.Load() != 3 || audioStarts.Load() != 1 {
		t.Fatal("unexpected handover or capture count")
	}
	if _, err := store.Revoke("jo"); err != nil {
		t.Fatal(err)
	}
	m.refresh()
	for _, c := range []client{a, v, w} {
		expect(c, accessMessage, accessRevoked)
	}
	if captures.Load() != 0 {
		t.Fatal("account revocation retained capture")
	}
}
