package main

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"net"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"
)

// Only the public projection ever crosses the WebSocket. Keep the candidate
// key and the invitation together until authenticated confirmation, including
// when READY was delivered but its response was lost.
type display struct {
	ID      string `json:"id"`
	Name    string `json:"name"`
	Address string `json:"address"`
	View    bool   `json:"view"`
	Pending bool   `json:"pending"`
	HDMI    bool   `json:"hdmi"`
	Last    int64  `json:"last"`
	Broken  bool   `json:"broken,omitempty"`
}

type device struct {
	display
	Key    string `json:"key"`
	Invite string `json:"invite,omitempty"`
}

type library string

var (
	badLink   = errors.New("Use the complete private vein:// link from the sharing computer.")
	badFolder = errors.New("Could not open your private Vein folder. Check the folder permissions and available space.")
	changed   = errors.New("This saved computer changed. Check its details before connecting again.")
	idPattern = regexp.MustCompile(`^[A-Z2-7]{26,64}$`)
	dnsLabel  = regexp.MustCompile(`^[a-zA-Z0-9]([a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?$`)
)

func keyBytes(s string) []byte {
	if len(s) != 64 {
		return nil
	}
	b, err := hex.DecodeString(s)
	if err != nil || [32]byte(b) == [32]byte{} {
		return nil
	}
	return b
}

func validHost(host string) bool {
	if ip := net.ParseIP(host); ip != nil {
		if v4 := ip.To4(); v4 != nil {
			return v4[0] > 0 && v4[0] < 224
		}
		return !ip.IsUnspecified() && !ip.IsMulticast() && !ip.IsLinkLocalUnicast()
	}
	if len(host) > 253 || strings.Trim(host, ".0123456789") == "" {
		return false
	}
	for _, part := range strings.Split(strings.TrimSuffix(host, "."), ".") {
		if !dnsLabel.MatchString(part) {
			return false
		}
	}
	return true
}

func validName(name string) bool {
	return utf8.ValidString(name) && len(name) <= 255 && strings.IndexFunc(name, func(r rune) bool {
		return unicode.IsControl(r) || unicode.Is(unicode.Cf, r) || r == '\u2028' || r == '\u2029'
	}) == -1
}

func validAddress(address string) bool {
	host, port, err := net.SplitHostPort(address)
	if err != nil || !validHost(host) {
		return false
	}
	n, err := strconv.Atoi(port)
	return err == nil && n > 0 && n <= 65535 && address == net.JoinHostPort(host, strconv.Itoa(n))
}

func parseLink(link string) (device, error) {
	u, err := url.Parse(strings.TrimSpace(link))
	if err != nil || len(link) > 2048 || u.Scheme != "vein" || u.User != nil || strings.Contains(link, "#") ||
		(u.Path != "" && u.Path != "/") || !validHost(u.Hostname()) {
		return device{}, badLink
	}
	port := 4900
	if u.Port() != "" || strings.HasSuffix(u.Host, ":") {
		port, err = strconv.Atoi(u.Port())
		if err != nil || port < 1 || port > 65535 {
			return device{}, badLink
		}
	}
	q, err := url.ParseQuery(u.RawQuery)
	if err != nil {
		return device{}, badLink
	}
	for _, v := range q {
		if len(v) != 1 {
			return device{}, badLink
		}
	}
	name := q.Get("name")
	if !validName(name) {
		return device{}, badLink
	}
	name = strings.TrimSpace(name)
	if name == "" {
		name = u.Hostname()
	}
	role := q.Get("role")
	if (role != "" && role != "control" && role != "view") || q.Has("invite") == q.Has("key") {
		return device{}, badLink
	}
	d := device{display: display{
		ID: rand.Text(), Name: name, Address: net.JoinHostPort(u.Hostname(), strconv.Itoa(port)),
		View: role == "view", HDMI: q.Get("video") == "hevc" || (q.Has("key") && name == "NanoKVM"),
	}}
	if q.Has("invite") {
		d.Invite = q.Get("invite")
		if keyBytes(d.Invite) == nil {
			return device{}, badLink
		}
		var key [32]byte
		rand.Read(key[:])
		d.Key, d.Pending = hex.EncodeToString(key[:]), true
	} else {
		d.Key = q.Get("key")
		if keyBytes(d.Key) == nil {
			return device{}, badLink
		}
	}
	return d, nil
}

func private(path string, dir bool) bool {
	f, err := os.Lstat(path)
	return err == nil && ((dir && f.IsDir()) || (!dir && f.Mode().IsRegular() && f.Size() <= 4096)) &&
		(runtime.GOOS == "windows" || f.Mode().Perm()&0077 == 0)
}

func openLibrary() (library, error) {
	root, err := configRoot()
	if err != nil {
		return "", badFolder
	}
	path := filepath.Join(root, "Vein Remote", "viewer")
	if os.MkdirAll(path, 0700) != nil || !private(path, true) {
		return "", badFolder
	}
	return library(path), nil
}

// Separate launches share the same library. Lock across the whole local
// read/modify/replace, never across a network request. Readers participate
// too: an open record can prevent replacement on Windows. Closing the handle
// releases the lock, including when a viewer exits unexpectedly.
func (l library) lock() (*os.File, error) {
	if !private(string(l), true) {
		return nil, badFolder
	}
	return lockLibrary(string(l))
}

func (l library) read(id string) (device, error) {
	lock, err := l.lock()
	if err != nil {
		return device{}, err
	}
	defer lock.Close()
	return l.readLocked(id)
}

func (l library) readLocked(id string) (device, error) {
	var d device
	p := filepath.Join(string(l), id+deviceExt)
	if !idPattern.MatchString(id) || !private(string(l), true) || !private(p, false) {
		return d, badFolder
	}
	data, err := os.ReadFile(p)
	if err != nil {
		return d, badFolder
	}
	data, err = deviceData(data, false)
	defer clear(data)
	if err != nil || json.Unmarshal(data, &d) != nil || d.ID != id || keyBytes(d.Key) == nil ||
		d.Broken || !validName(d.Name) || strings.TrimSpace(d.Name) == "" || !validAddress(d.Address) ||
		d.Pending != (d.Invite != "") || (d.Pending && keyBytes(d.Invite) == nil) {
		return device{}, badFolder
	}
	return d, nil
}

func (l library) list() ([]display, error) {
	lock, err := l.lock()
	if err != nil {
		return nil, err
	}
	defer lock.Close()
	return l.listLocked()
}

func (l library) listLocked() ([]display, error) {
	entries, err := os.ReadDir(string(l))
	if err != nil {
		return nil, badFolder
	}
	rows := []display{}
	for _, entry := range entries {
		if id, ok := strings.CutSuffix(entry.Name(), deviceExt); ok && idPattern.MatchString(id) {
			d, err := l.readLocked(id)
			if err != nil {
				// A damaged file should not block access to every other display.
				rows = append(rows, display{ID: id, Name: "Unreadable saved display", Broken: true})
				continue
			}
			rows = append(rows, d.display)
		}
	}
	sort.Slice(rows, func(i, j int) bool { return rows[i].Last > rows[j].Last })
	return rows, nil
}

// Re-pasting a link can follow a lost reply to READY. Keep the original
// device key in that case, without changing any unrelated saved access.
func (l library) enroll(d device) (device, error) {
	lock, err := l.lock()
	if err != nil {
		return device{}, err
	}
	defer lock.Close()
	rows, err := l.listLocked()
	if err != nil {
		return device{}, err
	}
	for _, row := range rows {
		if row.Broken || !strings.EqualFold(row.Address, d.Address) || row.Pending != d.Pending ||
			row.View != d.View || row.HDMI != d.HDMI {
			continue
		}
		old, err := l.readLocked(row.ID)
		if err != nil {
			return device{}, err
		}
		if (d.Pending && strings.EqualFold(old.Invite, d.Invite)) || (!d.Pending && strings.EqualFold(old.Key, d.Key)) {
			return old, nil
		}
	}
	return d, l.save(d)
}

// A new name or address must come from the local edit form. Never associate
// an existing key with an address taken automatically from a DNS-SD reply.
func (l library) edit(id, previous, name, address string) error {
	lock, err := l.lock()
	if err != nil {
		return err
	}
	defer lock.Close()
	d, err := l.readLocked(id)
	if err != nil || previous != d.Address {
		return changed
	}
	name, address = strings.TrimSpace(name), strings.TrimSpace(address)
	if name == "" || !validName(name) {
		return errors.New("Enter a short name for this computer.")
	}
	if !validAddress(address) {
		return errors.New("Include a host and UDP port, for example desk.local:4900 or [fd00::2]:4900.")
	}
	d.Name, d.Address = name, address
	return l.save(d)
}

// Re-read after the network round trip. A delayed reply must not recreate a
// forgotten record, revert an edit or clear an unrelated pending invitation.
func (l library) confirmed(d device) error {
	lock, err := l.lock()
	if err != nil {
		return err
	}
	defer lock.Close()
	current, err := l.readLocked(d.ID)
	if err != nil || current.Key != d.Key || current.Address != d.Address ||
		(current.Pending && current.Invite != d.Invite) {
		return changed
	}
	current.Pending, current.Invite = false, ""
	return l.save(current)
}

func (l library) forget(id string) error {
	lock, err := l.lock()
	if err != nil {
		return err
	}
	defer lock.Close()
	if !idPattern.MatchString(id) || !private(string(l), true) || os.Remove(filepath.Join(string(l), id+deviceExt)) != nil {
		return badFolder
	}
	return nil
}

func (l library) save(d device) error {
	if !idPattern.MatchString(d.ID) || !private(string(l), true) {
		return badFolder
	}
	d.Last = time.Now().Unix()
	plain, err := json.Marshal(d)
	if err != nil {
		return badFolder
	}
	defer clear(plain)
	data, err := deviceData(plain, true)
	if err != nil {
		return badFolder
	}
	f, err := os.CreateTemp(string(l), ".pair-")
	if err != nil {
		return badFolder
	}
	defer os.Remove(f.Name())
	_, err = f.Write(data)
	if err == nil {
		err = f.Sync()
	}
	if f.Close() != nil || err != nil || os.Rename(f.Name(), filepath.Join(string(l), d.ID+deviceExt)) != nil {
		return badFolder
	}
	if runtime.GOOS != "windows" {
		dir, err := os.Open(string(l))
		if err != nil {
			return badFolder
		}
		defer dir.Close()
		if dir.Sync() != nil {
			return badFolder
		}
	}
	return nil
}
