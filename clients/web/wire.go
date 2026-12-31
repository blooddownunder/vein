package main

// The UDP side of the viewer. Keep the packet layout in step with
// libs/common/wire.h. All secrets and transport state stay in this process.
import (
	"context"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdh"
	"crypto/hkdf"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"net"
	"strconv"
	"time"
)

var le = binary.LittleEndian

const (
	tiles      = 16
	frame      = 17
	mode       = 18
	cursor     = 19
	position   = 20
	inputAck   = 21
	video      = 22
	access     = 27
	ready      = 32
	ack        = 33
	input      = 34
	bye        = 35
	requestIDR = 36
	capVideo   = 1
	capAccess  = 16
	capView    = 32
	capTake    = 64
)

type wire struct {
	conn    *net.UDPConn
	id      uint32
	in, out cipher.AEAD
	tx      uint64
	managed bool
}

func mac(key []byte, label string, fields ...[]byte) []byte {
	h := hmac.New(sha256.New, key)
	h.Write([]byte(label))
	for _, field := range fields {
		h.Write(field)
	}
	return h.Sum(nil)
}

func gcm(key []byte) cipher.AEAD {
	block, err := aes.NewCipher(key)
	if err != nil {
		panic(err)
	}
	c, err := cipher.NewGCM(block)
	if err != nil {
		panic(err)
	}
	return c
}

var (
	noAnswer     = errors.New("No authenticated reply. Check sharing, the address and UDP port. If the invitation expired or access was revoked, ask for a fresh link.")
	unreachable  = errors.New("Could not reach this address. Check the computer name, network and DNS settings.")
	incompatible = errors.New("This server needs an update to support invitations and view-only access.")
	lost         = errors.New("Connection lost. Check the network and whether the computer is awake.")
)

func dialDisplay(ctx context.Context, d device, intent string) (*wire, error) {
	host, service, err := net.SplitHostPort(d.Address)
	port, parseErr := strconv.Atoi(service)
	if err != nil || parseErr != nil || port < 1 || port > 65535 {
		return nil, unreachable
	}
	lookup, cancel := context.WithTimeout(ctx, 4*time.Second)
	defer cancel()
	ips, err := net.DefaultResolver.LookupIPAddr(lookup, host)
	if err != nil {
		return nil, unreachable
	}
	return dialAddresses(ctx, d, intent, ips, port)
}

// A UDP "connect" succeeds even on an address where nothing is listening.
// Keep the retry budget shared across the resolved addresses and send READY
// only on the first one to authenticate. Never change the saved hostname.
func dialAddresses(ctx context.Context, d device, intent string, ips []net.IPAddr, port int) (*wire, error) {
	if len(ips) == 0 {
		return nil, unreachable
	}
	tries := 1
	if d.Pending {
		tries = 2 // Try the invitation and the saved key on the same address.
	}
	if len(ips) == 1 {
		tries = 12
	}
	result := unreachable
	for i := 0; i*tries < 12; i++ {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		ip := ips[i%len(ips)]
		if !validHost(ip.IP.String()) {
			continue
		}
		conn, err := net.DialUDP("udp", nil, &net.UDPAddr{IP: ip.IP, Zone: ip.Zone, Port: port})
		if err != nil {
			continue
		}
		conn.SetReadBuffer(4 << 20)
		w := &wire{conn: conn}
		if err = w.handshake(ctx, d, intent, tries); err == nil {
			return w, nil
		}
		conn.Close()
		if err != noAnswer {
			return nil, err
		}
		result = noAnswer
	}
	return nil, result
}

func (w *wire) handshake(ctx context.Context, d device, intent string, tries int) error {
	priv, err := ecdh.X25519().GenerateKey(rand.Reader)
	if err != nil {
		return errors.New("Could not start an encrypted connection.")
	}
	h := []byte{1, 1, 0, 5} // MTU 1280
	h = append(h, priv.PublicKey().Bytes()...)
	var buf [1501]byte
	for attempt := 0; attempt < tries; attempt++ {
		if err := ctx.Err(); err != nil {
			return err
		}
		claim := d.Pending && attempt%2 == 0
		psk := keyBytes(d.Key)
		if claim {
			psk = keyBytes(d.Invite)
		}
		until := time.Now().Add(250 * time.Millisecond)
		w.conn.SetReadDeadline(until)
		var n int
		_, err := w.conn.Write(append(h, mac(psk, "vein hello", h)...))
		if err == nil {
			n, err = w.conn.Read(buf[:])
		}
		if err != nil {
			if pause := time.Until(until); pause > 0 {
				select {
				case <-ctx.Done():
					return ctx.Err()
				case <-time.After(pause):
				}
			}
			continue
		}
		b := buf[:n]
		if n != 72 || b[0] != 2 || b[1] != 1 || !hmac.Equal(b[40:], mac(psk, "vein welcome", b[:40], h[4:])) {
			continue
		}
		w.managed = le.Uint16(b[2:])&1 != 0
		if !w.managed && (d.Pending || d.View || intent == "watch" || intent == "take") {
			return incompatible
		}
		pub, err := ecdh.X25519().NewPublicKey(b[8:40])
		if err != nil {
			continue
		}
		secret, err := priv.ECDH(pub)
		if err != nil {
			continue
		}
		material := append(secret, psk...)
		keys, err := hkdf.Key(sha256.New, material, append(priv.PublicKey().Bytes(), b[8:40]...), "vein 1 keys", 64)
		clear(material)
		if err != nil {
			return noAnswer
		}
		w.id, w.out, w.in = le.Uint32(b[4:]), gcm(keys[:32]), gcm(keys[32:])
		clear(keys)
		var caps uint32
		if w.managed {
			caps |= capAccess
		}
		if d.HDMI {
			caps |= capVideo
		}
		if d.View || intent == "watch" {
			caps |= capView
		} else if intent == "take" {
			caps |= capTake
		}
		body := le.AppendUint32(nil, caps)
		if claim {
			body = append(body, keyBytes(d.Key)...)
		}
		if err := ctx.Err(); err != nil {
			clear(body)
			return err
		}
		w.conn.SetReadDeadline(time.Time{})
		for i := 0; i < 3; i++ {
			w.send(ready, body)
		}
		clear(body)
		return nil
	}
	return noAnswer
}

func (w *wire) send(kind byte, body []byte) {
	var iv [12]byte
	w.tx++
	le.PutUint64(iv[4:], w.tx)
	h := make([]byte, 16, 32+len(body))
	h[0], h[1] = kind, 1
	le.PutUint32(h[4:], w.id)
	le.PutUint64(h[8:], w.tx)
	w.conn.Write(w.out.Seal(h, iv[:], body, h))
}

func (w *wire) open(b []byte) ([]byte, bool) {
	if len(b) < 32 || b[1] != 1 || le.Uint32(b[4:]) != w.id {
		return nil, false
	}
	var iv [12]byte
	copy(iv[4:], b[8:16])
	body, err := w.in.Open(b[16:16], iv[:], b[16:], b[:16])
	return body, err == nil
}

// A server may already have sent millions of packets to other devices.
// Advancing to its advertised floor takes constant time.
type feedback struct {
	base, largest, modeNumber   uint64
	modeID, cursorID, pendingID uint32
	parts                       uint16
	received                    [65536]uint64
}

func (f *feedback) note(number uint64, age uint16) bool {
	if number < f.base || number < uint64(age) || number == ^uint64(0) ||
		f.received[number%65536] == number {
		return false
	}
	f.largest = max(f.largest, number)
	f.base = max(f.base, number-uint64(age))
	f.received[number%65536] = number
	for f.base <= f.largest && f.received[f.base%65536] == f.base {
		f.base++
	}
	return true
}

func (f *feedback) report(w *wire) {
	words := min((f.largest+1-f.base+63)/64, 64)
	b := make([]byte, 28+8*words)
	le.PutUint64(b, f.base)
	le.PutUint64(b[8:], f.largest)
	le.PutUint32(b[16:], f.modeID)
	le.PutUint32(b[20:], f.cursorID)
	le.PutUint32(b[24:], uint32(words))
	for i := uint64(0); i < words*64 && i <= f.largest-f.base; i++ {
		if f.received[(f.base+i)%65536] == f.base+i {
			b[28+i/8] |= 1 << (i % 8)
		}
	}
	w.send(ack, b)
}

type event [4]int32
type controls struct {
	first   uint32
	pending []event
	sent    time.Time
}

func (c *controls) flush(w *wire) {
	if len(c.pending) == 0 {
		return
	}
	count := min(len(c.pending), 64)
	b := le.AppendUint32(nil, c.first)
	b = le.AppendUint32(b, uint32(count))
	for _, e := range c.pending[:count] {
		for _, v := range e[:3] {
			b = le.AppendUint16(b, uint16(v))
		}
		b = le.AppendUint16(b, 0)
		b = le.AppendUint32(b, uint32(e[3]))
	}
	c.sent = time.Now()
	w.send(input, b)
}

func (c *controls) confirm(next uint32) {
	if n := next - c.first; n <= uint32(len(c.pending)) {
		c.pending = c.pending[n:]
		c.first = next
	}
}
