//go:build vein

package vein

import (
	"context"
	"net"
	"os"
	"sort"
	"testing"
	"time"
)

// Exercise the real sender with a synthetic 1080p/30 stream at 3 Mbit/s.
// VEIN_PACING=usb uses the hardware sample clock. Send only synthetic
// samples on loopback and never print or store the computer's audio.
func TestPacing(t *testing.T) {
	source := os.Getenv("VEIN_PACING")
	if source != "both" && source != "usb" {
		t.Skip("board timing check")
	}
	conn, peer := testSocket(t), testSocket(t)
	ch := &channel{peer: peer.LocalAddr().(*net.UDPAddr).AddrPort(), id: 3, out: gcm(make([]byte, 32)), payload: 1200}
	key := make([]byte, 96000)
	copy(key, []byte{0, 0, 1, 64, 1, 42, 0, 0, 1, 66, 1, 42, 0, 0, 1, 68, 1, 42, 0, 0, 1, 38, 1, 99})
	predicted := make([]byte, 4909)
	copy(predicted, []byte{0, 0, 1, 2, 1, 99})
	d := 3200 * time.Millisecond
	var pcm PCM
	pcm[0] = 12
	s := begin(conn, ch, Platform{
		Capture: func(ctx context.Context, frames chan<- Frame, _ <-chan struct{}) {
			tick := time.NewTicker(time.Second / 30)
			defer tick.Stop()
			for i := 0; ; i++ {
				select {
				case <-ctx.Done():
					return
				case <-tick.C:
				}
				f := predicted
				if i%12 == 0 {
					f = key
				}
				select {
				case frames <- Frame{1920, 1080, f}:
				case <-ctx.Done():
					return
				}
			}
		},
		Audio: func(ctx context.Context, samples chan<- PCM) {
			if source == "usb" {
				u := &USBAudio{root: "/sys/kernel/config/usb_gadget/g0", flag: "/etc/kvm/vein-audio", recorder: "/usr/bin/arecord", pcmList: "/proc/asound/pcm"}
				u.Capture(ctx, samples)
				return
			}
			tick := time.NewTicker(5 * time.Millisecond)
			defer tick.Stop()
			for {
				select {
				case <-ctx.Done():
					return
				case <-tick.C:
					select {
					case samples <- pcm:
					default:
					}
				}
			}
		},
	}, 1|capAudio)
	defer s.close()
	select {
	case <-s.samples:
	case <-time.After(2 * time.Second):
		t.Fatal("audio source did not start")
	}
	start, last := time.Now(), time.Now()
	frames, periods := 0, 0
	var spent time.Duration
	var gaps, costs []time.Duration
	canSend := make(chan struct{})
	close(canSend)
	var frameStart time.Time
	for time.Since(start) < d {
		var part <-chan struct{}
		next := s.frames
		if len(s.parts) > 0 {
			part, next = canSend, nil
		}
		select {
		case <-s.samples:
			now := time.Now()
			s.sound(&pcm, false)
			spent += time.Since(now)
			gaps = append(gaps, time.Since(last))
			last = time.Now()
			periods++
		case f := <-next:
			frameStart = time.Now()
			s.frame(f)
			spent += time.Since(frameStart)
		case <-part:
			now := time.Now()
			s.sendPart()
			spent += time.Since(now)
			if len(s.parts) == 0 {
				costs = append(costs, time.Since(frameStart))
				frames++
			}
		}
	}
	if frames == 0 || periods == 0 {
		t.Fatal("missing audio or video")
	}
	sort.Slice(gaps, func(i, j int) bool { return gaps[i] < gaps[j] })
	sort.Slice(costs, func(i, j int) bool { return costs[i] < costs[j] })
	t.Logf("video %d/96 frames, worst frame %v, mid frame %v, sender spent %v of %v", frames, costs[frames-1], costs[frames/2], spent, d)
	if periods > 0 {
		t.Logf("audio %d/640 periods, p99 gap %v, worst gap %v", periods, gaps[periods*99/100], gaps[periods-1])
		if periods < 620 || gaps[periods-1] > 35*time.Millisecond {
			t.Fail()
		}
	}
	if frames < 93 || s.core.failed {
		t.Fail()
	}
}
