//go:build vein

// run.sh adds this test to the NanoKVM source archive's service/vein package.
package vein

import (
	"bytes"
	"context"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"NanoKVM-Server/authn"
)

func TestBrowserHDMI(t *testing.T) {
	stream, err := os.ReadFile(os.Getenv("VEIN_PICTURES"))
	if err != nil {
		t.Fatal(err)
	}
	// Split Annex B at each access unit delimiter (NAL type 35).
	start := []byte{0, 0, 0, 1, 35 << 1, 1}
	units := bytes.Split(stream, start)
	if len(units) != 31 || len(units[0]) != 0 || len(units[1]) < 3000 {
		t.Fatal("expected a fragmented keyframe and 29 predicted pictures")
	}
	frames := make([]Frame, 0, len(units)-1)
	for _, unit := range units[1:] {
		frames = append(frames, Frame{640, 360, append(bytes.Clone(start), unit...)})
	}
	dir := t.TempDir()
	store := authn.NewStore(filepath.Join(dir, "accounts"))
	if err := store.Create("desktop", "test password", authn.RoleUser, authn.PermConsoleControl); err != nil {
		t.Fatal(err)
	}
	var starts, requests atomic.Int32
	console := &testConsole{closed: make(chan struct{})}
	m := NewManager(filepath.Join(dir, "vein.json"), store, "127.0.0.1:0", func(Pairing) Platform {
		return Platform{
			OpenInput: func() Console { return console },
			Capture: func(ctx context.Context, out chan<- Frame, key <-chan struct{}) {
				starts.Add(1)
				tick := time.NewTicker(time.Second / 30)
				defer tick.Stop()
				for i := 0; ; {
					select {
					case <-ctx.Done():
						return
					case <-key:
						requests.Add(1)
						i = 0
					case <-tick.C:
						if i == len(frames) {
							continue // idle until a viewer requests a new key
						}
					}
					select {
					case <-ctx.Done():
						return
					case out <- frames[i]:
						i++
					}
				}
			},
		}
	})
	defer m.Close()
	// Keep test invitations in a pipe. Only substitute the test listener's
	// ephemeral loopback address for the board's usual private LAN address.
	var links strings.Builder
	for _, control := range []bool{true, false} {
		p, _, err := newPairing(store, "desktop", "192.168.1.2")
		if err != nil {
			t.Fatal(err)
		}
		p.Control = control
		if err := m.activate(&p); err != nil {
			t.Fatal(err)
		}
		fmt.Fprintln(&links, strings.Replace(p.invitation("127.0.0.1"), "127.0.0.1:"+Port, m.live.conn.LocalAddr().String(), 1))
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Minute)
	defer cancel()
	cmd := exec.CommandContext(ctx, "node", os.Getenv("VEIN_HDMI_TEST"))
	cmd.Stdin = strings.NewReader(links.String())
	cmd.Stdout, cmd.Stderr = os.Stdout, os.Stderr
	if err := cmd.Run(); err != nil {
		t.Fatal(err)
	}
	select {
	case <-console.closed:
	case <-time.After(time.Second):
		t.Fatal("controller did not release the keyboard")
	}
	if starts.Load() != 1 || requests.Load() < 3 {
		t.Fatalf("capture starts: %d, key requests: %d", starts.Load(), requests.Load())
	}
	var pressed bool
	for _, report := range console.reports {
		if len(report) == 8 && report[2] == 4 {
			pressed = true // USB keyboard usage for A
		}
	}
	if !pressed {
		t.Fatal("missing control input")
	}
}
