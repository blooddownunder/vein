package main

// Exercise both programs installed by the MSI in a disposable Windows guest.
// Sessions use loopback. The optional discovery test needs an isolated
// network. No input goes to the desktop, and no pixel data, invitation or
// launch URL is written to the test log.
import (
	"bufio"
	"context"
	"encoding/json"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

func installedViewer(t *testing.T, ctx context.Context) func() *websocket.Conn {
	t.Helper()
	exe := filepath.Join(os.Getenv("ProgramFiles"), "Vein", "VeinViewer.exe")
	viewer := exec.CommandContext(ctx, exe, "--no-open")
	pipe, err := viewer.StdoutPipe()
	if err != nil || viewer.Start() != nil {
		t.Fatal("installed viewer did not start")
	}
	t.Cleanup(func() { viewer.Process.Kill(); viewer.Wait() })
	line, err := bufio.NewReader(pipe).ReadString('\n')
	u, parseErr := url.Parse(strings.TrimSpace(line))
	if err != nil || parseErr != nil || u.Hostname() != "127.0.0.1" || u.Scheme != "http" || u.Fragment == "" {
		t.Fatal("missing private viewer launch URL")
	}
	return func() *websocket.Conn {
		t.Helper()
		ws, _, err := websocket.DefaultDialer.DialContext(ctx, "ws://"+u.Host+"/session", http.Header{"Origin": {"http://" + u.Host}})
		if err != nil || ws.WriteMessage(websocket.TextMessage, []byte(u.Fragment)) != nil {
			t.Fatal("could not open a local viewer tab")
		}
		t.Cleanup(func() { ws.Close() })
		return ws
	}
}

func TestInstalledDiscovery(t *testing.T) {
	version, mode := os.Getenv("VEIN_DISPOSABLE_INSTALL"), os.Getenv("VEIN_DISPOSABLE_DISCOVERY")
	if version == "" || (mode != "published" && mode != "off") {
		t.Skip("requires tests/windows.ps1 -IsolatedDiscovery")
	}
	ctx, cancel := context.WithTimeout(t.Context(), 20*time.Second)
	defer cancel()
	ws := installedViewer(t, ctx)()
	var hello struct{ Version string }
	ws.SetReadDeadline(time.Now().Add(5 * time.Second))
	if ws.ReadJSON(&hello) != nil || hello.Version != version {
		t.Fatal("wrong installed viewer version")
	}
	for range 2 {
		var reply struct{ Nearby []nearby }
		ws.SetReadDeadline(time.Now().Add(5 * time.Second))
		if ws.WriteJSON(request{Action: "nearby"}) != nil || ws.ReadJSON(&reply) != nil || reply.Nearby == nil {
			t.Fatal("missing discovery results")
		}
		rows := reply.Nearby
		if mode == "off" {
			if len(rows) != 0 {
				t.Fatal("found an advertisement after discovery was switched off")
			}
		} else if len(rows) != 1 || rows[0].Address != "192.0.2.15:4900" || rows[0].Version != version || rows[0].Name == "" {
			t.Fatal("expected one advertisement for the installed service")
		}
	}
	t.Logf("installed viewer: two searches with discovery %s passed", mode)
}

func TestInstalledViewer(t *testing.T) {
	version := os.Getenv("VEIN_DISPOSABLE_INSTALL")
	if version == "" {
		t.Skip("only run by tests/windows.ps1 in a disposable guest")
	}
	ctx, cancel := context.WithTimeout(t.Context(), 40*time.Second)
	defer cancel()
	dir := filepath.Join(os.Getenv("ProgramFiles"), "Vein")
	server := func(args ...string) string {
		t.Helper()
		b, err := exec.CommandContext(ctx, filepath.Join(dir, "vein-server.exe"), args...).Output()
		if err != nil {
			t.Fatalf("server %s: %v", args[0], err)
		}
		return strings.TrimSpace(string(b))
	}
	const address = "127.0.0.1:4917"
	if report := server("doctor"); !strings.Contains(report, "Listening on 127.0.0.1.") ||
		!strings.Contains(report, "sharing, UDP 4917.") {
		t.Fatal("test requires the isolated loopback listener")
	}
	phone := server("invite", "FixturePhone")
	laptop := server("invite", "FixtureLaptop")
	watcher := server("invite", "FixtureWatcher", "--view-only")
	openTab := installedViewer(t, ctx)
	type reply struct {
		Version  string
		Displays []display
		Preview  display
		Error    string
		State    string
		Server   string
		Control  bool
	}
	type tab struct {
		*websocket.Conn
		replies chan reply
		pixels  chan struct{}
	}
	next := func(c tab) reply {
		t.Helper()
		select {
		case r, ok := <-c.replies:
			if !ok || r.Error != "" {
				t.Fatalf("viewer connection closed or failed: %s", r.Error)
			}
			return r
		case <-time.After(8 * time.Second):
			t.Fatal("viewer did not reply")
			return reply{}
		}
	}
	open := func() tab {
		t.Helper()
		ws := openTab()
		c := tab{ws, make(chan reply, 16), make(chan struct{}, 1)}
		go func() {
			defer close(c.replies)
			for {
				kind, b, err := ws.ReadMessage()
				if err != nil {
					return
				}
				if kind == websocket.BinaryMessage {
					for len(b) >= 11 {
						n := 2 + int(le.Uint16(b))
						if n < 11 || n > len(b) {
							return
						}
						if b[2] == tiles && n > 11 {
							select {
							case c.pixels <- struct{}{}:
							default:
							}
						}
						b = b[n:]
					}
					continue
				}
				var r reply
				if json.Unmarshal(b, &r) != nil {
					return
				}
				select {
				case c.replies <- r:
				case <-ctx.Done():
					return
				}
			}
		}()
		if next(c).Version != version {
			t.Fatal("wrong installed viewer version")
		}
		return c
	}
	state := func(c tab, want string, control bool) {
		t.Helper()
		for {
			r := next(c)
			if r.State == "" {
				continue
			}
			if r.State != want || r.Control != control || (want == "connected" && r.Server != version) {
				t.Fatalf("wanted %s control=%v, got %s control=%v", want, control, r.State, r.Control)
			}
			return
		}
	}
	pair := func(c tab, token, role, want string) display {
		t.Helper()
		link := "vein://" + address + "?name=Fixture&invite=" + token + "&role=" + role
		if c.WriteJSON(request{Action: "preview", Link: link}) != nil {
			t.Fatal("preview failed")
		}
		d := next(c).Preview
		if !d.Pending || d.Address != address || d.View != (role == "view") ||
			c.WriteJSON(request{Action: "pair", ID: d.ID}) != nil {
			t.Fatal("pairing failed")
		}
		state(c, want, want == "connected" && role == "control")
		return d
	}
	a, b, guest := open(), open(), open()
	pair(a, phone, "control", "connected")
	saved := pair(b, laptop, "control", "busy")
	pair(guest, watcher, "view", "connected")
	if os.Getenv("VEIN_TEST_WINDOWS_SCREEN") == "1" {
		for _, c := range []tab{a, guest} {
			select {
			case <-c.pixels:
			case <-time.After(8 * time.Second):
				t.Fatal("no Windows desktop tiles")
			}
		}
		t.Log("received desktop tiles in both the control and view-only tabs")
	}
	connect := func(intent string, control bool) {
		t.Helper()
		if b.WriteJSON(request{Action: "connect", ID: saved.ID, Address: address, Intent: intent}) != nil {
			t.Fatal("could not open saved pairing")
		}
		state(b, "connected", control)
	}
	connect("watch", false)
	if b.WriteJSON(request{Action: "disconnect"}) != nil {
		t.Fatal("disconnect failed")
	}
	state(b, "closed", false)
	connect("take", true)
	state(a, "moved", false)
	for _, row := range strings.Split(server("devices"), "\n") {
		if strings.HasSuffix(strings.TrimSpace(row), "FixtureWatcher") {
			server("revoke", strings.Fields(row)[0])
		}
	}
	state(guest, "revoked", false)
	if b.WriteJSON(request{Action: "disconnect"}) != nil {
		t.Fatal("disconnect after revocation failed")
	}
	state(b, "closed", false)
	connect("connect", true)
	t.Log("installed viewer: pairing, busy, watching, takeover, individual revocation and saved reconnect passed")
}
