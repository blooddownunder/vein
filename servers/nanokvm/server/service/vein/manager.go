//go:build vein

package vein

import (
	"crypto/rand"
	"errors"
	"log"
	"net"
	"os"
	"sync"

	"NanoKVM-Server/authn"
)

// Manager serializes web changes, startup and shutdown. The session goroutine
// validates the file independently; it never needs the management lock.
type Manager struct {
	mu       sync.Mutex
	path     string
	store    *authn.Store
	addr     string
	platform func(Pairing) Platform
	live     *listener
	revision string
	closed   bool
}

type listener struct {
	pairing Pairing
	conn    *net.UDPConn
	changes chan replacement
	done    chan struct{}
}

var errListener = errors.New("Vein UDP listener unavailable")

func NewManager(path string, store *authn.Store, addr string, platform func(Pairing) Platform) *Manager {
	m := &Manager{path: path, store: store, addr: addr, platform: platform, revision: rand.Text()}
	p, key, err := Load(path)
	switch {
	case errors.Is(err, os.ErrNotExist):
	case err != nil:
		log.Printf("Vein disabled: %v", err)
	case !p.Authorized(path, store):
		log.Print("Vein pairing expired; pair again")
	default:
		if err := m.activate(p, key, false); err != nil {
			log.Printf("Vein disabled: %v", err)
		}
	}
	return m
}

func (m *Manager) running() bool {
	if m.live == nil {
		return false
	}
	select {
	case <-m.live.done:
		return false
	default:
		return true
	}
}

// Called with mu held or during construction. Bind before committing the
// first key so a busy port never yields an unusable invitation.
func (m *Manager) activate(p Pairing, key [32]byte, persist bool) error {
	platform := m.platform(p)
	platform.Authorized = func() bool { return p.Authorized(m.path, m.store) }
	if !p.Control {
		platform.OpenInput = nil
	}
	if m.running() {
		if err := p.save(m.path, m.store); err != nil {
			return err
		}
		change := replacement{key, platform, make(chan struct{})}
		select {
		case m.live.changes <- change:
			<-change.applied
			m.live.pairing = p
			return nil
		case <-m.live.done:
			// A read error raced the save. Reopen using the committed key.
			persist = false
		}
	}
	addr, err := net.ResolveUDPAddr("udp", m.addr)
	if err != nil {
		return errListener
	}
	conn, err := net.ListenUDP("udp", addr)
	if err != nil {
		return errListener
	}
	if persist {
		if err := p.save(m.path, m.store); err != nil {
			conn.Close()
			return err
		}
	}
	l := &listener{p, conn, make(chan replacement), make(chan struct{})}
	m.live = l
	go func() {
		defer close(l.done)
		if err := serve(conn, key, platform, l.changes); !errors.Is(err, net.ErrClosed) {
			log.Printf("Vein: %v", err)
		}
	}()
	log.Printf("Vein listening on %s (UDP)", conn.LocalAddr())
	return nil
}

func (m *Manager) stop() {
	if m.live != nil {
		m.live.conn.Close()
		<-m.live.done
		m.live = nil
	}
}

func (m *Manager) Close() {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.closed = true
	m.stop()
}
