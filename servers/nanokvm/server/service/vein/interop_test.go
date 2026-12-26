//go:build vein

package vein

import (
	"bytes"
	"context"
	"crypto/rand"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"testing"
	"time"
)

type testConsole struct {
	reports [][]byte
	closed  chan struct{}
}

func (c *testConsole) Report(b []byte) { c.reports = append(c.reports, bytes.Clone(b)) }
func (c *testConsole) Close()          { close(c.closed) }

func TestAppCore(t *testing.T) {
	dir := os.Getenv("VEIN_INTEROP")
	if dir == "" {
		t.Skip("run scripts/vein-interop.sh with the sibling Vein checkout")
	}
	stream, err := os.ReadFile(filepath.Join(dir, "input.hevc"))
	if err != nil {
		t.Fatal(err)
	}
	// The fixture has two access unit delimiters (HEVC NAL type 35).
	aud := []byte{0, 0, 1, 35 << 1, 1}
	split := bytes.LastIndex(stream, aud)
	if split < 3000 || bytes.Count(stream, aud) != 2 {
		t.Fatal("need a multi-part IDR and one predicted picture")
	}
	if stream[split-1] == 0 {
		split--
	}
	idr, predicted := stream[:split], stream[split:]
	conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	var psk [32]byte
	rand.Read(psk[:])
	file := filepath.Join(t.TempDir(), "test.key")
	if err = os.WriteFile(file, psk[:], 0600); err != nil {
		t.Fatal(err)
	}
	hid := &testConsole{closed: make(chan struct{})}
	platform := Platform{
		Authorized: func() bool { return true },
		OpenInput:  func() Console { return hid },
		Audio: func(ctx context.Context, samples chan<- PCM) {
			var p PCM
			for i := 0; i < len(p); i += 4 {
				le.PutUint16(p[i:], 0x2000)
				le.PutUint16(p[i+2:], 0xc000)
			}
			tick := time.NewTicker(5 * time.Millisecond)
			defer tick.Stop()
			for {
				select {
				case <-ctx.Done():
					return
				case <-tick.C:
					select {
					case samples <- p:
					case <-ctx.Done():
						return
					}
				}
			}
		},
		Capture: func(ctx context.Context, frames chan<- Frame, request <-chan struct{}) {
			for i, data := range [][]byte{idr, idr, predicted} {
				if i == 1 {
					select {
					case <-request:
					case <-ctx.Done():
						return
					}
				}
				select {
				case frames <- Frame{Width: 640, Height: 360, Data: data}:
				case <-ctx.Done():
					return
				}
			}
			<-ctx.Done()
		},
	}
	done := make(chan struct{})
	go func() { defer close(done); Serve(conn, psk, platform) }()
	defer func() { conn.Close(); <-done }()
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	output := filepath.Join(dir, "received.hevc")
	cmd := exec.CommandContext(ctx, filepath.Join(dir, "vein-client"), strconv.Itoa(conn.LocalAddr().(*net.UDPAddr).Port), file, output, "audio")
	if b, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("VeinCore client: %v: %s", err, b)
	}
	select {
	case <-hid.closed:
	case <-time.After(time.Second):
		t.Fatal("client BYE did not release control")
	}
	b, err := os.ReadFile(output)
	if err != nil || !bytes.Equal(b, stream) {
		t.Fatalf("decoder received %d of %d bytes: %v", len(b), len(stream), err)
	}
	want := [][]byte{
		{0, 210, 4, 255, 127, 0}, {1, 210, 4, 255, 127, 0}, {1, 210, 4, 255, 127, 255}, {0, 210, 4, 255, 127, 0},
		{1, 0, 0, 0, 0, 0, 0, 0}, {1, 0, 4, 0, 0, 0, 0, 0}, {1, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0},
	}
	if len(hid.reports) != len(want) {
		t.Fatalf("unexpected reports: %v", hid.reports)
	}
	for i, r := range hid.reports {
		if !bytes.Equal(r, want[i]) {
			t.Errorf("report %d: %v, want %v", i, r, want[i])
		}
	}
	t.Logf("VeinCore requested an IDR, reassembled %d HEVC bytes (IDR + P), displayed 920 tiles, decoded stereo PCM and delivered %d HID reports", len(stream), len(want))
}
