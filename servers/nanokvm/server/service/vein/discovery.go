//go:build vein

package vein

import (
	"crypto/rand"
	"errors"
	"fmt"
	"net/http"
	"os"
	"path/filepath"

	"NanoKVM-Server/proto"
	"github.com/gin-gonic/gin"
)

// Use the board's own opt-in mDNS daemon. Do not change its network settings.
const announcement = "/etc/avahi/services/vein-remote.service"

func (m *Manager) discovery() (available, enabled bool) {
	if m.path != PairPath {
		return false, false
	}
	_, running := os.Stat("/run/avahi-daemon/pid")
	_, present := os.Lstat(announcement)
	return running == nil, present == nil
}

func (m *Manager) setDiscovery(on bool) error {
	if m.path != PairPath {
		return os.ErrNotExist
	}
	if !on {
		err := os.Remove(announcement)
		if errors.Is(err, os.ErrNotExist) {
			return nil
		}
		return err
	}
	if ok, _ := m.discovery(); !ok || !m.running() {
		return os.ErrNotExist
	}
	dir := filepath.Dir(announcement)
	if err := os.MkdirAll(dir, 0755); err != nil {
		return err
	}
	f, err := os.CreateTemp(dir, ".vein-*")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	_, err = fmt.Fprintf(f, `<?xml version="1.0" standalone='no'?>
<!DOCTYPE service-group SYSTEM "avahi-service.dtd">
<service-group>
  <name replace-wildcards="yes">%%h NanoKVM</name>
  <service><type>_vein._udp</type><port>%s</port><txt-record>version=%s</txt-record></service>
</service-group>
`, Port, release)
	if err == nil {
		err = f.Chmod(0644)
	}
	if e := f.Close(); err == nil {
		err = e
	}
	if err != nil {
		return err
	}
	return os.Rename(f.Name(), announcement)
}

func (m *Manager) changeDiscovery(c *gin.Context) {
	var rsp proto.Response
	var req struct {
		Revision string `json:"revision"`
		Enabled  *bool  `json:"enabled"`
	}
	c.Request.Body = http.MaxBytesReader(c.Writer, c.Request.Body, 1024)
	if c.ShouldBindJSON(&req) != nil || req.Enabled == nil {
		rsp.ErrRsp(c, -1, "Invalid discovery request")
		return
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.closed || req.Revision != m.revision {
		rsp.ErrRsp(c, -4, "Refresh before changing settings")
		return
	}
	if err := m.setDiscovery(*req.Enabled); err != nil {
		rsp.ErrRsp(c, -12, "Check that mDNS is running")
		return
	}
	m.revision = rand.Text()
	rsp.OkRspWithData(c, gin.H{"state": m.status()})
}
