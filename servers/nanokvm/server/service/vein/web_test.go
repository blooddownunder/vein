//go:build vein

package vein

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"NanoKVM-Server/authn"
	"NanoKVM-Server/config"
	"NanoKVM-Server/middleware"
	"github.com/gin-gonic/gin"
)

type fakeAudio struct {
	on  bool
	err error
}

func (a *fakeAudio) status() audioStatus { return audioStatus{a.on, a.on} }
func (a *fakeAudio) set(on bool) error {
	if a.err == nil {
		a.on = on
	}
	return a.err
}

func TestWebPairing(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "vein.json")
	store := authn.NewStore(filepath.Join(dir, "pwd"))
	conf := config.GetInstance()
	oldStore, oldAuth := authn.DefaultStore, conf.Authentication
	defer func() { authn.DefaultStore, conf.Authentication = oldStore, oldAuth }()
	authn.DefaultStore, conf.Authentication = store, "enable"
	if err := store.Create("viewer", "test password", authn.RoleUser, authn.PermConsoleView); err != nil {
		t.Fatal(err)
	}
	if err := store.Create("other", "test password", authn.RoleUser, authn.PermTerminal); err != nil {
		t.Fatal(err)
	}
	token := func(username string) string {
		t.Helper()
		u, err := store.Get(username)
		if err != nil {
			t.Fatal(err)
		}
		value, err := middleware.GenerateJWT(username, u.TokenVersion)
		if err != nil {
			t.Fatal(err)
		}
		return value
	}
	port := testSocket(t)
	address := port.LocalAddr().String()
	platform := func(Pairing) Platform { return Platform{} }
	m := NewManager(path, store, address, platform)
	defer m.Close()
	r := gin.New()
	audio := &fakeAudio{}
	m.Register(r, audio)
	endpoint := "/api/vein/pairing"
	const origin = "http://kvm.local"
	type reply struct {
		Code int
		Data struct {
			State      status
			Audio      audioStatus
			Accounts   []access
			Hosts      []string
			Invitation string
			DeviceID   string
		}
	}
	request := func(method, cookie, from, body string, wantStatus, wantCode int) reply {
		t.Helper()
		req := httptest.NewRequest(method, origin+endpoint, strings.NewReader(body))
		local := &net.TCPAddr{IP: net.ParseIP("192.168.1.50"), Port: 80}
		req = req.WithContext(context.WithValue(req.Context(), http.LocalAddrContextKey, local))
		req.Header.Set("Origin", from)
		req.Header.Set("Content-Type", "application/json")
		if cookie != "" {
			req.AddCookie(&http.Cookie{Name: middleware.CookieName, Value: cookie})
		}
		w := httptest.NewRecorder()
		r.ServeHTTP(w, req)
		if w.Code != wantStatus || !strings.Contains(w.Header().Get("Cache-Control"), "no-store") {
			t.Fatalf("%s: status %d, cache policy %q", method, w.Code, w.Header().Get("Cache-Control"))
		}
		var resp reply
		if w.Code == 200 && (json.Unmarshal(w.Body.Bytes(), &resp) != nil || resp.Code != wantCode) {
			t.Fatalf("%s: result %d, want %d", method, resp.Code, wantCode)
		}
		if endpoint == "/api/vein/audio" || method != "POST" || wantCode != 0 || wantStatus != 200 {
			p, _, _ := Load(path)
			if strings.Contains(w.Body.String(), "vein://") || (p.Key != "" && strings.Contains(w.Body.String(), p.Key)) {
				t.Fatal("pairing secret exposed outside creation response")
			}
		}
		return resp
	}
	request("GET", "", "", "", 401, 0)
	request("GET", token("viewer"), "", "", 403, 0)
	request("GET", token("admin"), "", "", 200, -3)
	conf.Authentication = "disable"
	request("GET", "", "", "", 200, -2)
	request("POST", "", origin, `{}`, 200, -2)
	conf.Authentication = "enable"
	if _, err := store.SetPassword("admin", "new test password"); err != nil {
		t.Fatal(err)
	}
	admin := token("admin")
	initial := request("GET", admin, "", "", 200, 0).Data
	if initial.State.Saved || initial.State.Revision == "" || len(initial.Accounts) != 2 ||
		len(initial.Hosts) == 0 || initial.Hosts[0] != "192.168.1.50" {
		t.Fatal("wrong initial status, eligible accounts or default host")
	}
	create := func(rev, user string, control bool, host string) string {
		return fmt.Sprintf(`{"revision":%q,"user":%q,"host":%q,"control":%t}`, rev, user, host, control)
	}
	body := create(initial.State.Revision, "viewer", false, "192.168.1.50")
	request("POST", token("viewer"), origin, body, 403, 0)
	request("POST", admin, "http://other.local", body, 403, 0)
	request("POST", admin, "", body, 403, 0)
	request("POST", admin, origin, body, 200, -7)
	if _, err := os.Stat(path); !errors.Is(err, os.ErrNotExist) {
		t.Fatal("busy UDP port left a saved key")
	}
	port.Close()
	first := request("POST", admin, origin, body, 200, 0).Data
	p, _, err := Load(path)
	if err != nil || p.Control || !m.running() || first.DeviceID != p.ID || first.Invitation != p.invitation("192.168.1.50") {
		t.Fatal("web pairing failed to issue a working viewer invitation")
	}
	conn := m.live.conn
	rev := first.State.Revision
	endpoint = "/api/vein/audio"
	enable := fmt.Sprintf(`{"revision":%q,"enabled":true}`, rev)
	request("POST", "", origin, enable, 401, 0)
	request("POST", token("viewer"), origin, enable, 403, 0)
	request("POST", admin, "http://other.local", enable, 403, 0)
	request("POST", admin, origin, `{}`, 200, -1)
	audio.err = errUSBBusy
	request("POST", admin, origin, enable, 200, -8)
	audio.err = nil
	on := request("POST", admin, origin, enable, 200, 0).Data
	request("POST", admin, origin, enable, 200, -4)
	if !on.Audio.Ready || !on.Audio.Enabled || on.State.Revision == rev || !p.Authorized(path, store) || m.live.conn != conn {
		t.Fatal("audio change did not preserve the paired session")
	}
	off := request("POST", admin, origin, fmt.Sprintf(`{"revision":%q,"enabled":false}`, on.State.Revision), 200, 0).Data
	if off.Audio.Enabled || off.Audio.Ready {
		t.Fatal("audio still enabled")
	}
	rev = off.State.Revision
	endpoint = "/api/vein/discovery"
	request("POST", token("viewer"), origin, enable, 403, 0)
	request("POST", admin, origin, enable, 200, -4)
	request("POST", admin, origin, fmt.Sprintf(`{"revision":%q,"enabled":true}`, rev), 200, -12)
	endpoint = "/api/vein/pairing"
	request("POST", admin, origin, body, 200, -4)
	request("POST", admin, origin, create(rev, "admin", true, "203.0.113.1"), 200, -5)
	request("POST", admin, origin, create(rev, "viewer", true, "10.0.0.1"), 200, -6)
	request("POST", admin, origin, create(rev, "other", false, "10.0.0.1"), 200, -6)
	if !p.Authorized(path, store) {
		t.Fatal("invalid request replaced the active pairing")
	}
	second := request("POST", admin, origin, create(rev, "admin", true, "fd00::1"), 200, 0).Data
	current := request("GET", admin, "", "", 200, 0).Data.State
	if !current.Saved || current.Active == nil || !current.Active.Control || current.Active.User != "admin" ||
		current.Revision != second.State.Revision || !strings.HasPrefix(second.Invitation, "vein://[fd00::1]:4900?") ||
		m.live.conn != conn || !p.Authorized(path, store) || len(current.Devices) != 2 {
		t.Fatal("adding a second device disturbed the first")
	}
	request("DELETE", admin, origin, body, 200, -4)
	request("DELETE", admin, "http://other.local", body, 403, 0)
	m.Close()
	restarted := NewManager(path, store, address, platform)
	defer restarted.Close()
	r = gin.New()
	restarted.Register(r, audio)
	state := request("GET", admin, "", "", 200, 0).Data.State
	if state.Active == nil || !state.Active.Control {
		t.Fatal("pairing did not survive restart")
	}
	after := request("DELETE", admin, origin, `{"revision":"`+state.Revision+`","id":"`+p.ID+`"}`, 200, 0).Data.State
	if len(after.Devices) != 1 || after.Devices[0].User != "admin" || p.Authorized(path, store) || !restarted.running() {
		t.Fatal("individual revoke affected another device")
	}
	removed := request("DELETE", admin, origin, `{"revision":"`+after.Revision+`"}`, 200, 0).Data
	if _, err := os.Stat(path); !errors.Is(err, os.ErrNotExist) || removed.State.Saved || restarted.running() {
		t.Fatal("unpair left a key or listener")
	}
}
