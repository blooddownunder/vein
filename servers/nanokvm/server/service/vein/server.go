//go:build vein

// Package vein implements Vein v1 HEVC, stereo audio and input for NanoKVM.
package vein

import (
	"bytes"
	"context"
	"net"
	"net/netip"
	"runtime"
	"sync"
	"time"
)

type Frame struct {
	Width, Height uint16
	Data          []byte
}

type Console interface {
	// Report must copy any data it retains before returning.
	Report([]byte)
	Close()
}

// Capture must return when ctx is canceled. Only one caller owns the HEVC
// channel and its frame lease at a time, even across immediate reconnects.
type Platform struct {
	Authorized func() bool
	OpenInput  func() Console // nil for view-only
	Capture    func(ctx context.Context, frames chan<- Frame, requestIDR <-chan struct{})
	Audio      func(ctx context.Context, samples chan<- PCM)
}

type packet struct {
	from netip.AddrPort
	n    int
	data [1501]byte
}

type session struct {
	*channel
	*stream
	conn                       *net.UDPConn
	core                       *core
	console                    Console
	caps                       uint32
	viewing                    bool
	authorized                 func() bool
	lastAccess                 time.Time
	parts                      []byte
	burst                      int
	request                    chan struct{}
	start, lastSent, lastKey   time.Time
	width, height              uint16
	picture, modeID, confirmed uint32
	modeBody                   [12]byte
	needKey                    bool
	floor                      uint64
	history                    [1024][]byte
}

// One hardware capture lease, independent per-device packetization, encryption,
// acknowledgements and repair. Stop the audio pipe with its last subscriber.
type stream struct {
	frames               chan Frame
	requestIDR           chan struct{}
	samples              chan PCM
	videoStop, audioStop context.CancelFunc
	videoDone, audioDone sync.WaitGroup
	viewers, listeners   int
}

func begin(conn *net.UDPConn, ch *channel, platform Platform, caps uint32) *session {
	s := new(stream).join(conn, ch, platform, caps)
	if s != nil {
		s.openInput(platform)
	}
	return s
}

// Subscribe to capture before removing an outgoing controller, so even a
// handover with no observers keeps the HDMI encoder and USB audio running.
func (m *stream) join(conn *net.UDPConn, ch *channel, platform Platform, caps uint32) *session {
	engine := newCore()
	if engine == nil {
		return nil
	}
	if m.viewers == 0 {
		ctx, cancel := context.WithCancel(context.Background())
		m.videoStop = cancel
		m.frames, m.requestIDR = make(chan Frame, 2), make(chan struct{}, 1)
		m.videoDone.Go(func() { platform.Capture(ctx, m.frames, m.requestIDR) })
	}
	m.viewers++
	s := &session{channel: ch, stream: m, conn: conn, core: engine, start: time.Now(), floor: 1,
		request: m.requestIDR, needKey: true, authorized: platform.Authorized, caps: caps,
		viewing: platform.OpenInput == nil || caps&capView != 0}
	if m.viewers > 1 {
		s.requestKey()
	}
	if caps&capAudio != 0 && platform.Audio != nil {
		if m.listeners == 0 {
			ctx, cancel := context.WithCancel(context.Background())
			m.audioStop = cancel
			m.samples = make(chan PCM, 8)
			m.audioDone.Go(func() { platform.Audio(ctx, m.samples) })
		}
		m.listeners++
	} else {
		s.caps &^= capAudio
	}
	return s
}

// The old console must have released any held keys before this runs.
func (s *session) openInput(platform Platform) {
	if !s.viewing {
		s.console = platform.OpenInput()
		s.viewing = s.console == nil
	}
}

func (s *session) close() {
	if s.console != nil {
		s.console.Close()
	}
	if s.caps&capAudio != 0 {
		s.listeners--
		if s.listeners == 0 {
			s.audioStop()
			s.audioDone.Wait()
			s.samples = nil
		}
	}
	s.viewers--
	if s.viewers == 0 {
		s.videoStop()
		s.videoDone.Wait()
		s.frames = nil
	}
	s.core.close()
}

var release = "dev"

func accessBody(state uint32) []byte {
	body := make([]byte, 20)
	le.PutUint32(body, state)
	copy(body[4:19], release)
	return body
}

func (s *session) reportAccess() {
	if s.caps&capAccess == 0 {
		return
	}
	state := uint32(accessControl)
	if s.viewing {
		state = accessView
	}
	s.send(accessMessage, accessBody(state))
	s.lastAccess = time.Now()
}

func dismiss(conn *net.UDPConn, ch *channel, caps, state uint32) {
	if caps&capAccess == 0 || state == 0 {
		return
	}
	b := ch.seal(make([]byte, 0, 64), accessMessage, 1, accessBody(state))
	for i := 0; i < 3; i++ {
		_, _ = conn.WriteToUDPAddrPort(b, ch.peer)
	}
}

func (s *session) ms(now time.Time) uint32 { return uint32(now.Sub(s.start)/time.Millisecond) + 1 }

func (s *session) send(kind byte, body []byte) {
	slot := int((s.tx + 1) % 1024)
	buf := s.history[slot]
	if cap(buf) < 1452 {
		buf = make([]byte, 1452)
	}
	b := s.seal(buf[:0], kind, s.floor, body)
	s.history[slot] = b
	s.lastSent = time.Now()
	s.core.record(slot, s.ms(s.lastSent))
	_, _ = s.conn.WriteToUDPAddrPort(b, s.peer)
}

func (s *session) requestKey() {
	s.needKey = true
	if time.Since(s.lastKey) < 150*time.Millisecond {
		return
	}
	select {
	case s.request <- struct{}{}:
		s.lastKey = time.Now()
	default:
	}
}

func (s *session) frame(f Frame) {
	if len(f.Data) == 0 {
		s.requestKey()
		return
	}
	if f.Width != s.width || f.Height != s.height {
		m := s.core.mode(s.modeID+1, f.Width, f.Height)
		if len(m) != 12 {
			return
		}
		s.modeID++
		s.width, s.height = f.Width, f.Height
		s.needKey = true
		copy(s.modeBody[:], m)
		s.send(mode, s.modeBody[:])
	}
	bodies := s.core.video(f, s.payload, s.picture+1, s.modeID, s.tx, s.needKey)
	if len(bodies) == 0 {
		s.requestKey()
		return
	}
	s.needKey = false
	s.picture++
	s.parts = bodies
}

func (s *session) sendPart() {
	n := min(len(s.parts), s.payload)
	s.send(video, s.parts[:n])
	s.parts = s.parts[n:]
	// The board has one Linux core. While a frame is pending the select
	// never blocks, so also yield to the PCM pipe and UDP reader goroutines.
	s.burst++
	if s.burst == 2 || len(s.parts) == 0 {
		s.burst = 0
		runtime.Gosched()
	}
}

func (s *session) sound(pcm *PCM, end bool) {
	if b := s.core.sound(pcm, end); len(b) == audioBody {
		s.send(audioMessage, b)
	}
}

func (s *session) receive(kind byte, body []byte) {
	switch kind {
	case input:
		reports := s.core.input(body)
		if len(reports) < 4 {
			return
		}
		for data := reports[4:]; s.console != nil && len(data) > 0; {
			n := int(data[0])
			if (n != 6 && n != 8) || n >= len(data) {
				return
			}
			s.console.Report(data[1 : 1+n])
			data = data[1+n:]
		}
		s.send(inputAck, reports[:4])
	case key:
		s.requestKey()
	case ack:
		if len(body) < 28 || le.Uint32(body[24:]) > 64 || len(body) != 28+8*int(le.Uint32(body[24:])) {
			return
		}
		base, largest := le.Uint64(body), le.Uint64(body[8:])
		if base == 0 || base > largest+1 || largest > s.tx {
			return
		}
		s.floor = max(s.floor, base)
		if le.Uint32(body[16:]) == s.modeID {
			s.confirmed = s.modeID
		}
		if base > largest {
			return
		}
		missing := s.core.missing(body, s.tx, s.ms(time.Now()))
		for len(missing) >= 4 {
			b := s.history[le.Uint32(missing)%1024]
			if len(b) > 0 && le.Uint64(b[8:]) >= s.floor {
				// Retransmit the original sealed bytes, including header and tag.
				_, _ = s.conn.WriteToUDPAddrPort(b, s.peer)
			}
			missing = missing[4:]
		}
	}
}

// Serve owns conn. Closing the socket terminates the reader and synchronously
// releases any held input and encoder in the session loop.
func Serve(conn *net.UDPConn, psk [32]byte, platform Platform) error {
	return serve(conn, psk, platform, nil)
}

type replacement struct {
	key      [32]byte
	platform Platform
	applied  chan struct{}
}

func serve(conn *net.UDPConn, psk [32]byte, platform Platform, changes <-chan replacement) error {
	return serveMany(conn, nil, psk, platform, changes)
}

type handshake struct {
	*channel
	hello, welcome []byte
	pair           Pairing
}

func serveMany(conn *net.UDPConn, manager *Manager, psk [32]byte, platform Platform, changes <-chan replacement) error {
	defer conn.Close()
	_ = conn.SetReadBuffer(512 << 10)
	packets := make(chan packet, 64)
	readError := make(chan error, 1)
	stop := make(chan struct{})
	defer close(stop)
	go func() {
		var p packet
		for {
			n, from, err := conn.ReadFromUDPAddrPort(p.data[:])
			if err != nil {
				readError <- err
				return
			}
			if n < 32 || n > 1500 {
				continue
			}
			p.n, p.from = n, from
			select {
			case packets <- p:
			case <-stop:
				return
			}
		}
	}()
	tick := time.NewTicker(100 * time.Millisecond)
	defer tick.Stop()
	audioIdle := time.NewTimer(time.Hour)
	audioIdle.Stop()
	defer audioIdle.Stop()
	canSend := make(chan struct{})
	close(canSend)
	var pending [8]*handshake
	var pendingSlot int
	var source stream
	active := make(map[uint32]*session)
	var candidates []Pairing
	var lastCheck, loaded time.Time
	drop := func(s *session, reason uint32) {
		dismiss(conn, s.channel, s.caps, reason)
		delete(active, s.id)
		s.close()
		if source.listeners == 0 {
			audioIdle.Stop()
		}
	}
	defer func() {
		for _, s := range active {
			drop(s, 0)
		}
	}()
	lookup := func(b []byte, peer netip.AddrPort, now time.Time) *handshake {
		if len(b) != 68 || b[1] != version {
			return nil
		}
		if manager == nil {
			ch, resp := accept(psk, peer, b, now)
			if ch != nil && platform.Authorized() {
				return &handshake{ch, bytes.Clone(b), resp, Pairing{}}
			}
			return nil
		}
		if now.Sub(loaded) >= 100*time.Millisecond {
			candidates, _ = loadDevices(manager.path)
			loaded = now
		}
		for _, p := range candidates {
			key, _ := p.secret()
			ch, resp := accept(key, peer, b, now)
			if ch != nil && p.Authorized(manager.path, manager.store) {
				return &handshake{ch, bytes.Clone(b), resp, p}
			}
		}
		return nil
	}
	for {
		next := source.frames
		var part <-chan struct{}
		for _, s := range active {
			if len(s.parts) > 0 {
				next, part = nil, canSend
				break
			}
		}
		select {
		case err := <-readError:
			return err
		case change := <-changes:
			// Additions and individual revocations leave the other devices
			// connected. A legacy single-key replacement invalidates all.
			for _, s := range active {
				if manager == nil || !s.authorized() {
					drop(s, accessRevoked)
				}
			}
			loaded = time.Time{}
			if manager == nil {
				clear(pending[:])
				psk, platform = change.key, change.platform
			}
			close(change.applied)
		case p := <-packets:
			now := time.Now()
			b := p.data[:p.n]
			switch b[0] {
			case hello:
				var match *handshake
				for _, h := range pending {
					if h != nil && h.peer == p.from && now.Sub(h.heard) < 3*time.Second && bytes.Equal(b, h.hello) {
						match = h
						break
					}
				}
				if match == nil {
					match = lookup(b, p.from, now)
					if match == nil {
						continue
					}
					pending[pendingSlot] = match
					pendingSlot = (pendingSlot + 1) % len(pending)
				}
				_, _ = conn.WriteToUDPAddrPort(match.welcome, p.from)
			case ready:
				var match *handshake
				var body []byte
				for i, h := range pending {
					if h == nil || now.Sub(h.heard) > 3*time.Second {
						continue
					}
					if plain, ok := h.open(b, p.from, now); ok {
						body, match, pending[i] = plain, h, nil
						break
					}
				}
				if match == nil || active[match.id] != nil || (len(body) != 4 && len(body) != 36) {
					continue
				}
				caps := le.Uint32(body)
				if caps&capVideo == 0 || (len(body) == 36 && caps&capAccess == 0) {
					continue
				}
				device := platform
				if manager != nil {
					paired, err := match.pair.use(manager.path, manager.store, body[4:])
					loaded = time.Time{}
					if err != nil {
						dismiss(conn, match.channel, caps, accessRevoked)
						continue
					}
					device = manager.platform(paired)
					device.Authorized = func() bool { return paired.Authorized(manager.path, manager.store) }
					if !paired.Control {
						device.OpenInput = nil
					}
				} else if len(body) != 4 || !device.Authorized() {
					continue
				}
				viewing := device.OpenInput == nil || caps&capView != 0
				var controller *session
				viewers := 0
				for _, s := range active {
					if s.viewing {
						viewers++
					} else {
						controller = s
					}
				}
				if viewing && viewers >= 3 {
					dismiss(conn, match.channel, caps, accessFull)
					continue
				}
				if !viewing && controller != nil {
					legacyRetry := manager == nil && caps&capAccess == 0 && controller.caps&capAccess == 0 && controller.peer == p.from
					if !legacyRetry && caps&(capAccess|capTake) != capAccess|capTake {
						dismiss(conn, match.channel, caps, accessBusy)
						continue
					}
				}
				s := source.join(conn, match.channel, device, caps)
				if s == nil {
					dismiss(conn, match.channel, caps, accessFull)
					continue
				}
				if !viewing && controller != nil {
					drop(controller, accessMoved)
				}
				s.openInput(device)
				if s.viewing && viewers >= 3 {
					drop(s, accessFull)
					continue
				}
				active[s.id] = s
				s.reportAccess()
			default:
				s := active[le.Uint32(b[4:])]
				if s == nil {
					continue
				}
				body, ok := s.open(b, p.from, now)
				if !ok {
					continue
				}
				if b[0] == bye {
					drop(s, 0)
					continue
				}
				if b[0] == input && !s.authorized() {
					drop(s, accessRevoked)
					continue
				}
				s.receive(b[0], body)
			}
		case f := <-next:
			for _, s := range active {
				s.frame(f)
			}
		case <-part:
			for _, s := range active {
				if len(s.parts) > 0 {
					s.sendPart()
				}
			}
		case pcm := <-source.samples:
			for _, s := range active {
				if s.caps&capAudio != 0 {
					s.sound(&pcm, false)
				}
			}
			audioIdle.Reset(45 * time.Millisecond)
		case <-audioIdle.C:
			for _, s := range active {
				if s.caps&capAudio != 0 {
					s.sound(&PCM{}, true)
				}
			}
		case now := <-tick.C:
			for i, h := range pending {
				if h != nil && now.Sub(h.heard) > 3*time.Second {
					pending[i] = nil
				}
			}
			check := now.Sub(lastCheck) >= 500*time.Millisecond
			if check {
				lastCheck = now
			}
			for _, s := range active {
				if now.Sub(s.heard) > 3*time.Second {
					drop(s, 0)
					continue
				}
				if check && !s.authorized() {
					drop(s, accessRevoked)
					continue
				}
				if now.Sub(s.lastAccess) > time.Second {
					s.reportAccess()
				}
				if s.modeID != s.confirmed || now.Sub(s.lastSent) > time.Second {
					if s.modeID != 0 {
						s.send(mode, s.modeBody[:])
					} else if reply := s.core.input(make([]byte, 8)); len(reply) >= 4 {
						s.send(inputAck, reply[:4])
					}
				}
			}
		}
		for _, s := range active {
			if s.core.failed {
				drop(s, 0)
			}
		}
	}
}
