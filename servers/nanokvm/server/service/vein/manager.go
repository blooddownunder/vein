//go:build vein

package vein

import (
	"crypto/rand"
	"errors"
	"log"
	"net"
	"os"
	"slices"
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
	conn    *net.UDPConn
	changes chan replacement
	done    chan struct{}
}

var errListener = errors.New("Vein UDP listener unavailable")

func NewManager(path string, store *authn.Store, addr string, platform func(Pairing) Platform) *Manager {
	m := &Manager{path: path, store: store, addr: addr, platform: platform, revision: rand.Text()}
	devices, err := loadDevices(path)
	switch {
	case errors.Is(err, os.ErrNotExist):
	case err != nil:
		log.Printf("Vein disabled: %v", err)
	case !slices.ContainsFunc(devices, func(p Pairing) bool { return p.permitted(store) }):
		log.Print("Vein pairing expired; pair again")
	default:
		if err := m.activate(nil); err != nil {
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
func (m *Manager) activate(p *Pairing) error {
	if m.running() {
		if p != nil {
			if err := p.save(m.path, m.store); err != nil {
				return err
			}
			p = nil
		}
		if m.refresh() {
			return nil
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
	if p != nil {
		if err := p.save(m.path, m.store); err != nil {
			conn.Close()
			return err
		}
	}
	l := &listener{conn, make(chan replacement), make(chan struct{})}
	m.live = l
	go func() {
		defer close(l.done)
		if err := serveMany(conn, m, [32]byte{}, Platform{}, l.changes); !errors.Is(err, net.ErrClosed) {
			log.Printf("Vein: %v", err)
		}
	}()
	log.Printf("Vein listening on %s (UDP)", conn.LocalAddr())
	return nil
}

// Wait for the session owner to release any revoked console before replying
// to the administrator. No account or device-file lock is held here.
func (m *Manager) refresh() bool {
	if !m.running() {
		return false
	}
	change := replacement{applied: make(chan struct{})}
	select {
	case m.live.changes <- change:
		<-change.applied
		return true
	case <-m.live.done:
		return false
	}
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
