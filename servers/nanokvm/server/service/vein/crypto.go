//go:build vein

package vein

// Vein v1 (libs/common/wire.h and seal.c). Use Go's standard crypto
// implementations so the board doesn't need a second OpenSSL runtime.
import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdh"
	"crypto/hkdf"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"net/netip"
	"time"
)

var le = binary.LittleEndian

type channel struct {
	peer    netip.AddrPort
	id      uint32
	in, out cipher.AEAD
	payload int
	heard   time.Time
	rx, tx  uint64
}

func mac(psk [32]byte, label string, fields ...[]byte) []byte {
	m := hmac.New(sha256.New, psk[:])
	m.Write([]byte(label))
	for _, b := range fields {
		m.Write(b)
	}
	return m.Sum(nil)
}

func gcm(key []byte) cipher.AEAD {
	block, err := aes.NewCipher(key)
	if err != nil {
		panic(err)
	}
	aead, err := cipher.NewGCM(block)
	if err != nil {
		panic(err)
	}
	return aead
}

func accept(psk [32]byte, peer netip.AddrPort, h []byte, now time.Time) (*channel, []byte) {
	if len(h) != 68 || h[0] != hello || h[1] != version || !hmac.Equal(h[36:], mac(psk, "vein hello", h[:36])) {
		return nil, nil
	}
	client, err := ecdh.X25519().NewPublicKey(h[4:36])
	if err != nil {
		return nil, nil
	}
	server, err := ecdh.X25519().GenerateKey(rand.Reader)
	if err != nil {
		return nil, nil
	}
	shared, err := server.ECDH(client)
	if err != nil {
		return nil, nil
	}
	w := make([]byte, 72)
	w[0], w[1], w[2] = welcome, version, welcomeAccess
	rand.Read(w[4:8])
	copy(w[8:40], server.PublicKey().Bytes())
	copy(w[40:], mac(psk, "vein welcome", w[:40], h[4:36]))
	material := append(shared, psk[:]...)
	defer clear(material)
	salt := append(client.Bytes(), w[8:40]...)
	keys, err := hkdf.Key(sha256.New, material, salt, "vein 1 keys", 64)
	if err != nil {
		return nil, nil
	}
	defer clear(keys)
	mtu := min(1500, max(1200, int(le.Uint16(h[2:]))))
	return &channel{peer: peer, id: le.Uint32(w[4:]), heard: now, payload: mtu - 48 - 32, in: gcm(keys[:32]), out: gcm(keys[32:])}, w
}

func (c *channel) open(p []byte, peer netip.AddrPort, now time.Time) ([]byte, bool) {
	if c == nil || c.peer != peer || len(p) < 32 || p[1] != version || le.Uint32(p[4:]) != c.id {
		return nil, false
	}
	n := le.Uint64(p[8:])
	// Every client input retry has a fresh datagram number and carries
	// the unacknowledged prefix, so older datagrams can be discarded.
	if n <= c.rx {
		return nil, false
	}
	var iv [12]byte
	le.PutUint64(iv[4:], n)
	body, err := c.in.Open(p[16:16], iv[:], p[16:], p[:16])
	if err != nil {
		return nil, false
	}
	c.rx, c.heard = n, now
	return body, true
}

func (c *channel) seal(dst []byte, kind byte, floor uint64, body []byte) []byte {
	c.tx++
	h := dst[:16]
	h[0], h[1] = kind, version
	le.PutUint16(h[2:], uint16(min(c.tx-floor, 1023)))
	le.PutUint32(h[4:], c.id)
	le.PutUint64(h[8:], c.tx)
	var iv [12]byte
	le.PutUint64(iv[4:], c.tx)
	return c.out.Seal(h, iv[:], body, h)
}
