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
	conn                       *net.UDPConn
	core                       *core
	console                    Console
	cancel                     context.CancelFunc
	workers                    sync.WaitGroup
	frames                     chan Frame
	samples                    chan PCM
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

func begin(conn *net.UDPConn, ch *channel, platform Platform, caps uint32) *session {
	engine := newCore()
	if engine == nil {
		return nil
	}
	ctx, cancel := context.WithCancel(context.Background())
	// Keep pulling from the hardware during IDR bursts, without building
	// an unbounded backlog or reusing pictures after a key change.
	s := &session{channel: ch, conn: conn, core: engine, cancel: cancel, start: time.Now(), floor: 1,
		request: make(chan struct{}, 1), frames: make(chan Frame, 2), needKey: true}
	if platform.OpenInput != nil {
		s.console = platform.OpenInput()
	}
	s.workers.Go(func() {
		platform.Capture(ctx, s.frames, s.request)
	})
	if caps&capAudio != 0 && platform.Audio != nil {
		// Never reuse queued PCM across disconnects or pairing changes.
		s.samples = make(chan PCM, 8)
		s.workers.Go(func() { platform.Audio(ctx, s.samples) })
	}
	return s
}

func (s *session) close() {
	s.cancel()
	if s.console != nil {
		s.console.Close()
	}
	s.workers.Wait()
	s.core.close()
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
	var pending *channel
	var lastHello, lastWelcome []byte
	var active *session
	defer func() {
		if active != nil {
			active.close()
		}
	}()
	var lastCheck time.Time
	for {
		var samples <-chan PCM
		var next <-chan Frame
		var part <-chan struct{}
		if active != nil {
			samples = active.samples
			// Give audio, input and ACKs a scheduling point between every
			// pair of video datagrams, even during a large 1080p IDR.
			if len(active.parts) > 0 {
				part = canSend
			} else {
				next = active.frames
			}
		}
		select {
		case err := <-readError:
			return err
		case change := <-changes:
			// Retain the bound socket, but never carry a pending handshake,
			// held input or encoder lease across a key rotation.
			if active != nil {
				active.close()
				active = nil
			}
			pending, lastHello, lastWelcome = nil, nil, nil
			psk, platform = change.key, change.platform
			close(change.applied)
		case p := <-packets:
			now := time.Now()
			b := p.data[:p.n]
			switch b[0] {
			case hello:
				// A delayed welcome must still work if the app retried its hello.
				if pending != nil && pending.peer == p.from && now.Sub(pending.heard) < 3*time.Second && bytes.Equal(b, lastHello) {
					if platform.Authorized() {
						_, _ = conn.WriteToUDPAddrPort(lastWelcome, p.from)
					}
					continue
				}
				ch, resp := accept(psk, p.from, b, now)
				if ch != nil && platform.Authorized() {
					lastHello, lastWelcome = bytes.Clone(b), resp
					pending = ch
					_, _ = conn.WriteToUDPAddrPort(resp, p.from)
				}
			case ready:
				body, ok := pending.open(b, p.from, now)
				if !ok || len(body) != 4 || le.Uint32(body)&capVideo == 0 || !platform.Authorized() {
					continue
				}
				if active != nil {
					active.close()
				}
				audioIdle.Stop()
				active = begin(conn, pending, platform, le.Uint32(body))
				pending = nil
			default:
				if active == nil {
					continue
				}
				body, ok := active.open(b, p.from, now)
				if !ok {
					continue
				}
				if b[0] == bye || (b[0] == input && !platform.Authorized()) {
					active.close()
					active = nil
					continue
				}
				active.receive(b[0], body)
			}
		case f := <-next:
			active.frame(f)
		case <-part:
			active.sendPart()
		case pcm := <-samples:
			active.sound(&pcm, false)
			audioIdle.Reset(45 * time.Millisecond)
		case <-audioIdle.C:
			// Some hosts stop the USB endpoint instead of sending zeros.
			if active != nil {
				active.sound(&PCM{}, true)
			}
		case now := <-tick.C:
			if pending != nil && now.Sub(pending.heard) > 3*time.Second {
				pending = nil
			}
			if active == nil {
				continue
			}
			if now.Sub(active.heard) > 3*time.Second {
				active.close()
				active = nil
				continue
			}
			if now.Sub(lastCheck) >= 500*time.Millisecond {
				lastCheck = now
				if !platform.Authorized() {
					active.close()
					active = nil
					continue
				}
			}
			if active.modeID != active.confirmed || now.Sub(active.lastSent) > time.Second {
				if active.modeID != 0 {
					active.send(mode, active.modeBody[:])
				} else {
					// Keep the app connected while HDMI wakes or H.264 is busy.
					if reply := active.core.input(make([]byte, 8)); len(reply) >= 4 {
						active.send(inputAck, reply[:4])
					}
				}
			}
		}
		if active != nil && active.core.failed {
			active.close()
			active = nil
		}
	}
}
