//go:build vein

package vein

import (
	"crypto/rand"
	"errors"
	"log"
	"net"
	"net/http"
	"os"
	"slices"

	"NanoKVM-Server/authn"
	"NanoKVM-Server/config"
	"NanoKVM-Server/middleware"
	"NanoKVM-Server/proto"
	"github.com/gin-gonic/gin"
)

// Only the POST response can contain a single-use invitation.
type access struct {
	User    string `json:"user"`
	Control bool   `json:"control"`
}

type status struct {
	Revision           string       `json:"revision"`
	Saved              bool         `json:"saved"`
	Active             *access      `json:"active,omitempty"`
	Devices            []deviceInfo `json:"devices"`
	Version            string       `json:"version"`
	Discoverable       bool         `json:"discoverable"`
	DiscoveryAvailable bool         `json:"discoveryAvailable"`
}

type deviceInfo struct {
	access
	ID       string `json:"id"`
	Label    string `json:"label"`
	Expires  int64  `json:"expires"`
	LastUsed int64  `json:"lastUsed"`
	Enabled  bool   `json:"enabled"`
}

func (m *Manager) status() status {
	_, err := os.Lstat(m.path)
	s := status{Revision: m.revision, Saved: !errors.Is(err, os.ErrNotExist), Devices: []deviceInfo{}, Version: release}
	s.DiscoveryAvailable, s.Discoverable = m.discovery()
	devices, _ := loadDevices(m.path)
	for _, p := range devices {
		a := access{p.User, p.Control}
		ok := m.running() && p.permitted(m.store)
		if ok {
			s.Active = &a
		}
		s.Devices = append(s.Devices, deviceInfo{a, p.ID, p.Label, p.Expires, p.LastUsed, ok})
	}
	return s
}

// Prefer the board address that accepted this HTTP connection, even if the
// browser reached it via mDNS. Never advertise the browser's remote address.
func lanAddresses(r *http.Request) []string {
	hosts := []string{}
	add := func(ip net.IP) {
		if ip.IsPrivate() && !slices.Contains(hosts, ip.String()) {
			hosts = append(hosts, ip.String())
		}
	}
	if local, ok := r.Context().Value(http.LocalAddrContextKey).(*net.TCPAddr); ok {
		add(local.IP)
	}
	addrs, _ := net.InterfaceAddrs()
	for _, addr := range addrs {
		if network, ok := addr.(*net.IPNet); ok {
			add(network.IP)
		}
	}
	return hosts
}

func (m *Manager) Register(r *gin.Engine, device audioDevice) {
	api := r.Group("/api/vein", func(c *gin.Context) {
		c.Header("Cache-Control", "private, no-store")
		c.Header("X-Content-Type-Options", "nosniff")
		// CheckToken supplies a synthetic admin when authentication is off.
		if config.GetInstance().Authentication == "disable" {
			var rsp proto.Response
			rsp.ErrRsp(c, -2, "Enable NanoKVM authentication to manage pairing")
			c.Abort()
			return
		}
		if c.Request.Method != http.MethodGet &&
			(c.GetHeader("Origin") == "" || !middleware.CheckWebSocketOrigin(c.Request) ||
				c.ContentType() != "application/json") {
			c.AbortWithStatus(http.StatusForbidden)
		}
	}, middleware.CheckToken(), middleware.RequireRole(authn.RoleAdmin), func(c *gin.Context) {
		principal, _ := middleware.CurrentPrincipal(c)
		user, err := m.store.Get(principal.Username)
		if err != nil || !user.Enabled || user.Role != authn.RoleAdmin || user.MustChangePassword {
			var rsp proto.Response
			rsp.ErrRsp(c, -3, "Change the administrator password before managing pairing")
			c.Abort()
		}
	})
	api.GET("/pairing", func(c *gin.Context) { m.getPairing(c, device) })
	api.POST("/pairing", m.changePairing)
	api.DELETE("/pairing", m.changePairing)
	api.POST("/audio", func(c *gin.Context) { m.changeAudio(c, device) })
	api.POST("/discovery", m.changeDiscovery)
}

func (m *Manager) getPairing(c *gin.Context, device audioDevice) {
	var rsp proto.Response
	users, err := m.store.List()
	if err != nil {
		rsp.ErrRsp(c, -1, "Cannot load accounts")
		return
	}
	accounts := []access{}
	for _, u := range users {
		perms := authn.EffectivePermissions(&authn.User{Role: u.Role, Permissions: u.Permissions})
		if u.Enabled && !u.MustChangePassword && authn.Has(perms, authn.PermConsoleView) {
			accounts = append(accounts, access{u.Username, authn.Has(perms, authn.PermConsoleControl)})
		}
	}
	m.mu.Lock()
	state := m.status()
	audio := device.status()
	m.mu.Unlock()
	rsp.OkRspWithData(c, gin.H{
		"state": state, "audio": audio, "accounts": accounts, "hosts": lanAddresses(c.Request),
		"revokeOnLogout": config.GetInstance().JWT.RevokeTokensOnLogout,
	})
}

func (m *Manager) changeAudio(c *gin.Context, device audioDevice) {
	var rsp proto.Response
	var req struct {
		Revision string `json:"revision"`
		Enabled  *bool  `json:"enabled"`
	}
	c.Request.Body = http.MaxBytesReader(c.Writer, c.Request.Body, 1024)
	if c.ShouldBindJSON(&req) != nil || req.Enabled == nil || req.Revision == "" {
		rsp.ErrRsp(c, -1, "Invalid USB audio request")
		return
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.closed || req.Revision != m.revision {
		rsp.ErrRsp(c, -4, "Settings changed. Refresh and try again")
		return
	}
	if err := device.set(*req.Enabled); err != nil {
		log.Printf("Vein: USB audio change failed: %v", err)
		if errors.Is(err, errUSBBusy) {
			rsp.ErrRsp(c, -8, "USB is busy or in an incompatible mode")
		} else {
			rsp.ErrRsp(c, -9, "Cannot configure USB audio")
		}
		return
	}
	m.revision = rand.Text()
	rsp.OkRspWithData(c, gin.H{"state": m.status(), "audio": device.status()})
}

func (m *Manager) changePairing(c *gin.Context) {
	var rsp proto.Response
	var req struct {
		Revision string `json:"revision"`
		User     string `json:"user"`
		Host     string `json:"host"`
		Control  *bool  `json:"control"`
		ID       string `json:"id"`
		Label    string `json:"label"`
		ViewOnly bool   `json:"viewOnly"`
	}
	c.Request.Body = http.MaxBytesReader(c.Writer, c.Request.Body, 1024)
	if c.ShouldBindJSON(&req) != nil || req.Revision == "" {
		rsp.ErrRsp(c, -1, "Invalid pairing request")
		return
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	// Another tab may have replaced the selection since confirmation.
	if m.closed || req.Revision != m.revision {
		rsp.ErrRsp(c, -4, "Pairing changed. Refresh and try again")
		return
	}
	if c.Request.Method == http.MethodDelete {
		var err error
		if req.ID != "" {
			err = revoke(m.path, req.ID)
		} else {
			err = resetDevices(m.path)
		}
		if err != nil && !errors.Is(err, os.ErrNotExist) {
			rsp.ErrRsp(c, -1, "Could not remove pairing")
			return
		}
		m.refresh()
		if list, _ := loadDevices(m.path); len(list) == 0 {
			m.stop()
			_ = m.setDiscovery(false)
		}
		m.revision = rand.Text()
		rsp.OkRspWithData(c, gin.H{"state": m.status()})
		return
	}
	p, _, err := newPairing(m.store, req.User, req.Host)
	if errors.Is(err, errAddress) {
		rsp.ErrRsp(c, -5, errAddress.Error())
		return
	}
	if err != nil || req.Control == nil || p.Control != *req.Control {
		rsp.ErrRsp(c, -6, "Account or console permissions changed. Refresh and try again")
		return
	}
	if req.Label != "" {
		p.Label = req.Label
	}
	if !labelOK(p.Label) {
		rsp.ErrRsp(c, -10, "Use a device name of 1–63 bytes")
		return
	}
	p.Control = p.Control && !req.ViewOnly
	if err := m.activate(&p); err != nil {
		if errors.Is(err, errListener) {
			rsp.ErrRsp(c, -7, "Could not start Vein on UDP port "+Port)
		} else if errors.Is(err, errFull) {
			rsp.ErrRsp(c, -11, errFull.Error())
		} else {
			rsp.ErrRsp(c, -1, "Could not save pairing")
		}
		return
	}
	m.revision = rand.Text()
	rsp.OkRspWithData(c, gin.H{"state": m.status(), "invitation": p.invitation(req.Host), "deviceId": p.ID})
}
