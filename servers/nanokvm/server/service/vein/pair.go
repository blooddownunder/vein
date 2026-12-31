//go:build vein

package vein

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"net/netip"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"syscall"
	"time"
	"unicode"

	"NanoKVM-Server/authn"
	"github.com/skip2/go-qrcode"
)

// Pin each app to the account's login generation and a permission ceiling.
// Never serialize this type in a management API response.
type Pairing struct {
	ID       string `json:"id"`
	Label    string `json:"label"`
	Expires  int64  `json:"expires,omitempty"`
	LastUsed int64  `json:"lastUsed,omitempty"`
	User     string `json:"user"`
	Version  uint64 `json:"version"`
	Control  bool   `json:"control"`
	Key      string `json:"key"`
}

const (
	PairPath    = "/etc/kvm/vein.json"
	Port        = "4900"
	deviceLimit = 32
)

var (
	errAddress = errors.New("use the NanoKVM's private LAN IP for pairing")
	errAccount = errors.New("pairing requires an enabled console viewer with a non-default password")
	errStore   = errors.New("invalid Vein device list")
	errFull    = errors.New("remove a device before pairing more than 32")
	errDevice  = errors.New("invalid or expired device")
)

type deviceList struct {
	Devices []Pairing `json:"devices"`
}

func (p Pairing) secret() ([32]byte, error) {
	var secret [32]byte
	if len(p.Key) != 64 {
		return secret, errStore
	}
	if _, err := hex.Decode(secret[:], []byte(p.Key)); err != nil || secret == [32]byte{} {
		return [32]byte{}, errStore
	}
	return secret, nil
}

func labelOK(label string) bool {
	return len(label) <= 63 && strings.TrimSpace(label) != "" && strings.IndexFunc(label, unicode.IsControl) < 0
}

func loadDevices(path string) ([]Pairing, error) {
	info, err := os.Lstat(path)
	if err != nil {
		return nil, err
	}
	if !info.Mode().IsRegular() || info.Mode().Perm() != 0600 || info.Size() > 32768 {
		return nil, errors.New("Vein pairing must be a private regular file (0600)")
	}
	b, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var list deviceList
	if json.Unmarshal(b, &list) != nil {
		return nil, errStore
	}
	if list.Devices == nil {
		// Preserve the account-bound key from the original release.
		var legacy Pairing
		if json.Unmarshal(b, &legacy) != nil || legacy.ID != "" {
			return nil, errStore
		}
		legacy.ID, legacy.Label = "legacy", "Original device"
		list.Devices = []Pairing{legacy}
	}
	if len(list.Devices) > deviceLimit {
		return nil, errStore
	}
	ids, keys := map[string]bool{}, map[[32]byte]bool{}
	for _, p := range list.Devices {
		key, err := p.secret()
		if err != nil || p.ID == "" || ids[p.ID] || keys[key] || !labelOK(p.Label) ||
			p.Version == 0 || authn.ValidateUsername(p.User) != nil {
			return nil, errStore
		}
		ids[p.ID], keys[key] = true, true
	}
	now := time.Now().Unix()
	return slices.DeleteFunc(list.Devices, func(p Pairing) bool { return p.Expires != 0 && p.Expires <= now }), nil
}

// Load returns the most recently issued credential for local management.
func Load(path string) (Pairing, [32]byte, error) {
	list, err := loadDevices(path)
	if err != nil {
		return Pairing{}, [32]byte{}, err
	}
	if len(list) == 0 {
		return Pairing{}, [32]byte{}, os.ErrNotExist
	}
	p := list[len(list)-1]
	key, err := p.secret()
	return p, key, err
}

func (p Pairing) same(other Pairing) bool {
	p.LastUsed, other.LastUsed = 0, 0
	return p == other
}

func (p Pairing) Authorized(path string, store *authn.Store) bool {
	list, err := loadDevices(path)
	if err != nil || !slices.ContainsFunc(list, p.same) {
		return false
	}
	return p.permitted(store)
}

func (p Pairing) permitted(store *authn.Store) bool {
	if p.Expires != 0 && p.Expires <= time.Now().Unix() {
		return false
	}
	user, err := store.ValidateToken(p.User, p.Version)
	if err != nil || user.MustChangePassword {
		return false
	}
	perms := authn.EffectivePermissions(user)
	return authn.Has(perms, authn.PermConsoleView) && (!p.Control || authn.Has(perms, authn.PermConsoleControl))
}

func newPairing(store *authn.Store, username, host string) (Pairing, [32]byte, error) {
	var key [32]byte
	addr, err := netip.ParseAddr(host)
	if err != nil || !addr.IsPrivate() || addr.Zone() != "" {
		return Pairing{}, key, errAddress
	}
	u, err := store.Get(username)
	if err != nil {
		return Pairing{}, key, errAccount
	}
	perms := authn.EffectivePermissions(u)
	if !u.Enabled || u.MustChangePassword || !authn.Has(perms, authn.PermConsoleView) {
		return Pairing{}, key, errAccount
	}
	rand.Read(key[:])
	p := Pairing{ID: rand.Text(), Label: u.Username, Expires: time.Now().Add(5 * time.Minute).Unix(),
		User: u.Username, Version: u.TokenVersion, Control: authn.Has(perms, authn.PermConsoleControl), Key: hex.EncodeToString(key[:])}
	return p, key, nil
}

func (p Pairing) invitation(host string) string {
	role := "view"
	if p.Control {
		role = "control"
	}
	return "vein://" + net.JoinHostPort(host, Port) + "?name=NanoKVM&invite=" + p.Key + "&role=" + role + "&video=hevc"
}

// Serialize enrollment, web administration and the separate CLI across the
// atomic rename. A spent invitation cannot be committed twice.
func lockDirectory(path string) (*os.File, error) {
	dir, err := os.Open(filepath.Dir(path))
	if err != nil {
		return nil, err
	}
	if err := syscall.Flock(int(dir.Fd()), syscall.LOCK_EX); err != nil {
		dir.Close()
		return nil, err
	}
	return dir, nil
}

// Reset can also remove an unreadable list. Lock against an in-flight claim
// so its final rename cannot bring a revoked device back.
func resetDevices(path string) error {
	dir, err := lockDirectory(path)
	if err != nil {
		return err
	}
	defer dir.Close()
	if err := os.Remove(path); err != nil && !errors.Is(err, os.ErrNotExist) {
		return err
	}
	return dir.Sync()
}

func editDevices(path string, edit func([]Pairing) ([]Pairing, error)) error {
	dir, err := lockDirectory(path)
	if err != nil {
		return err
	}
	defer dir.Close()
	old, err := loadDevices(path)
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		return err
	}
	updated, err := edit(old)
	if err != nil {
		return err
	}
	if len(updated) > deviceLimit {
		return errFull
	}
	if len(updated) == 0 {
		if err := os.Remove(path); err != nil && !errors.Is(err, os.ErrNotExist) {
			return err
		}
		return dir.Sync()
	}
	file, err := os.CreateTemp(filepath.Dir(path), ".vein-*")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	err = json.NewEncoder(file).Encode(deviceList{updated})
	if err == nil {
		err = file.Sync()
	}
	if closeErr := file.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		return err
	}
	if _, err = loadDevices(file.Name()); err != nil {
		return err
	}
	if err = os.Rename(file.Name(), path); err != nil {
		return err
	}
	return dir.Sync()
}

func (p Pairing) save(path string, store *authn.Store) error {
	return editDevices(path, func(list []Pairing) ([]Pairing, error) {
		if !p.permitted(store) {
			return nil, errAccount
		}
		return append(list, p), nil
	})
}

func (p Pairing) use(path string, store *authn.Store, claim []byte) (Pairing, error) {
	err := editDevices(path, func(list []Pairing) ([]Pairing, error) {
		i := slices.IndexFunc(list, p.same)
		if i < 0 || !p.permitted(store) || (p.Expires != 0) != (len(claim) != 0) {
			return nil, errDevice
		}
		if len(claim) > 0 {
			if len(claim) != 32 || [32]byte(claim) == [32]byte{} {
				return nil, errDevice
			}
			for _, item := range list {
				key, _ := item.secret()
				if key == [32]byte(claim) {
					return nil, errDevice
				}
			}
			p.Key, p.Expires = hex.EncodeToString(claim), 0
		}
		p.LastUsed = time.Now().Unix()
		list[i] = p
		return list, nil
	})
	return p, err
}

func revoke(path, id string) error {
	return editDevices(path, func(list []Pairing) ([]Pairing, error) {
		i := slices.IndexFunc(list, func(p Pairing) bool { return p.ID == id })
		if i < 0 {
			return nil, errDevice
		}
		return slices.Delete(list, i, i+1), nil
	})
}

func Pair(path string, store *authn.Store, username, host string) (string, error) {
	return Invite(path, store, username, host, username, false)
}

func Invite(path string, store *authn.Store, username, host, label string, viewOnly bool) (string, error) {
	p, _, err := newPairing(store, username, host)
	if err != nil {
		return "", err
	}
	if !labelOK(label) {
		return "", errDevice
	}
	p.Label, p.Control = label, p.Control && !viewOnly
	url := p.invitation(host)
	q, err := qrcode.New(url, qrcode.Medium)
	if err != nil {
		return "", err
	}
	if err = p.save(path, store); err != nil {
		return "", err
	}
	return fmt.Sprintf("For the first CLI invitation, restart NanoKVM to open the listener. Scan or paste privately within five minutes (control: %t).\n%s\n%s\n", p.Control, q.ToSmallString(false), url), nil
}
