//go:build vein

package vein

import (
	"context"
	"errors"
	"math"
	"net"
	"os"
	"testing"
	"time"

	"NanoKVM-Server/service/hid"
)

func TestUSBConfiguration(t *testing.T) {
	dir := t.TempDir()
	u := &USBAudio{
		root: dir, flag: dir + "/enabled", pcmList: dir + "/pcm", recorder: dir + "/arecord",
		guard: func() (func(), error) { return func() {}, nil },
	}
	for _, sub := range []string{"/configs/c.1", "/functions/uac1.vein", "/functions/hid.GS0"} {
		if err := os.MkdirAll(dir+sub, 0755); err != nil {
			t.Fatal(err)
		}
	}
	write := func(path, value string) {
		t.Helper()
		if err := os.WriteFile(path, []byte(value), 0600); err != nil {
			t.Fatal(err)
		}
	}
	write(dir+"/UDC", "test.usb\n")
	write(dir+"/bcdDevice", "0x0510\n")
	write(u.recorder, "")
	write(u.pcmList, "00-00: Other : Local microphone : capture 1\n")
	for _, attr := range []string{"c_chmask", "c_srate", "c_ssize", "p_chmask", "p_srate", "p_ssize", "req_number"} {
		write(dir+"/functions/uac1.vein/"+attr, "")
	}
	keyboard := dir + "/configs/c.1/hid.GS0"
	if err := os.Symlink(dir+"/functions/hid.GS0", keyboard); err != nil {
		t.Fatal(err)
	}
	for _, device := range []string{"mass_storage.disk0", "rndis.usb0", "ncm.usb0"} {
		path := dir + "/configs/c.1/" + device
		if err := os.Symlink(dir, path); err != nil {
			t.Fatal(err)
		}
		if !errors.Is(u.set(true), errUSBBusy) || exists(u.link()) {
			t.Fatalf("transition allowed with %s active", device)
		}
		os.Remove(path)
	}
	if err := u.prepare(); err != nil {
		t.Fatal(err)
	}
	if u.pcm() != "" || u.rebind(true, "test.usb") == nil || exists(u.link()) || exists(u.flag) {
		t.Fatal("missing gadget PCM did not roll back")
	}
	const gadget = "02-00: UAC1_PCM : UAC1_PCM : playback 1 : capture 1\n"
	write(u.pcmList, gadget+gadget)
	if u.pcm() != "" {
		t.Fatal("accepted ambiguous capture")
	}
	write(u.pcmList, gadget)
	if u.pcm() != "hw:2,0" || u.rebind(true, "test.usb") != nil || !u.status().Ready {
		t.Fatal("failed to attach gadget PCM")
	}
	if err := u.rebind(false, "test.usb"); err != nil || u.status().Enabled || exists(u.link()) {
		t.Fatal("failed to detach gadget PCM")
	}
	udc, err := os.ReadFile(dir + "/UDC")
	if err != nil || string(udc) != "test.usb\n" || !exists(keyboard) {
		t.Fatal("controller or keyboard lost on rebind")
	}
}

func TestUSBReadCancellation(t *testing.T) {
	u := &USBAudio{recorder: t.TempDir() + "/arecord"}
	// A whole frame then an idle source: the host can pause indefinitely.
	if err := os.WriteFile(u.recorder, []byte("#!/bin/sh\nprintf '\\001'\nhead -c 959 /dev/zero\nexec sleep 15\n"), 0700); err != nil {
		t.Fatal(err)
	}
	for _, rebind := range []bool{true, false} {
		ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
		defer cancel()
		h := hid.GetHid()
		reset := h.RebindSignal()
		frames := make(chan PCM, 1)
		done := make(chan error, 1)
		go func() { done <- u.record(ctx, reset, "hw:2,0", frames) }()
		select {
		case p := <-frames:
			if p != (PCM{1}) {
				t.Fatal("partial PCM read")
			}
		case err := <-done:
			t.Fatalf("recorder exited early: %v", err)
		case <-ctx.Done():
			t.Fatal("no audio")
		}
		if rebind {
			h.Lock()
			h.Unlock()
		} else {
			cancel()
		}
		select {
		case err := <-done:
			if err != nil {
				t.Fatal(err)
			}
		case <-time.After(time.Second):
			t.Fatal("USB capture still held")
		}
	}
}

// An explicit board-only check. Play 1 kHz left, 500 Hz right at amplitude
// 1024 directly into the host's NanoKVM output. Do not use the live pairing
// or save any audio. Only count matching periods after encrypted loopback.
func TestUSBStereo(t *testing.T) {
	if os.Getenv("VEIN_USB_TEST") != "1" {
		t.Skip("requires a real NanoKVM and stereo test signal")
	}
	u := &USBAudio{
		root: "/sys/kernel/config/usb_gadget/g0", flag: "/etc/kvm/vein-audio",
		recorder: "/usr/bin/arecord", pcmList: "/proc/asound/pcm",
	}
	if !u.status().Ready {
		t.Fatal("USB audio is not enabled and ready")
	}
	conn, peer := testSocket(t), testSocket(t)
	ch := &channel{peer: peer.LocalAddr().(*net.UDPAddr).AddrPort(), id: 7, out: gcm(make([]byte, 32))}
	client := &channel{peer: conn.LocalAddr().(*net.UDPAddr).AddrPort(), id: ch.id, in: ch.out}
	s := begin(conn, ch, Platform{
		Audio:   u.Capture,
		Capture: func(ctx context.Context, _ chan<- Frame, _ <-chan struct{}) { <-ctx.Done() },
	}, 1|capAudio)
	defer s.close()
	deadline := time.After(10 * time.Second)
	var matched, total int
	for matched < 150 {
		select {
		case <-deadline:
			t.Fatalf("only %d/%d periods matched", matched, total)
		case p := <-s.samples:
			total++
			before := s.tx
			s.sound(&p, false)
			for seq := before + 1; seq <= s.tx; seq++ {
				msg := readPacket(t, peer)
				b, ok := client.open(msg, client.peer, time.Now())
				if !ok || msg[0] != audioMessage || len(b) != audioBody {
					t.Fatal("invalid audio datagram")
				}
				if seq != before+1 {
					continue
				}
				// Count zero crossings and check peak levels on each channel.
				var crossings, peak [2]int
				for j := 0; j < 240; j++ {
					for k := range peak {
						i := 8 + j*4 + k*2
						v := int16(le.Uint16(b[i:]))
						peak[k] = max(peak[k], int(math.Abs(float64(v))))
						if j > 0 && v > 0 && int16(le.Uint16(b[i-4:])) <= 0 {
							crossings[k]++
						}
					}
				}
				if peak == [2]int{1024, 1024} && crossings[0] >= 4 && crossings[0] <= 5 &&
					crossings[1] >= 2 && crossings[1] <= 3 {
					matched++
				}
			}
		}
	}
	t.Logf("verified %d stereo periods from USB through Blood and encrypted UDP loopback (%d read)", matched, total)
}
