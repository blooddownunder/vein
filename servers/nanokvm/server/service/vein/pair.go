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

	"NanoKVM-Server/authn"
	"github.com/skip2/go-qrcode"
)

// A local administrator enrolls one app against an existing NanoKVM
// account. Pin the login generation so recreating an account cannot revive
// an old pairing. Privileges may shrink but never expand without re-pairing.
type Pairing struct {
	User    string `json:"user"`
	Version uint64 `json:"version"`
	Control bool   `json:"control"`
	Key     string `json:"key"`
}

const (
	PairPath = "/etc/kvm/vein.json"
	Port     = "4900"
)

var (
	errAddress = errors.New("use the NanoKVM's private LAN IP for pairing")
	errAccount = errors.New("pairing requires an enabled console viewer with a non-default password")
)

func Load(path string) (Pairing, [32]byte, error) {
	var p Pairing
	var secret [32]byte
	info, err := os.Lstat(path)
	if err != nil {
		return p, secret, err
	}
	if !info.Mode().IsRegular() || info.Mode().Perm() != 0600 || info.Size() > 1024 {
		return p, secret, errors.New("Vein pairing must be a private regular file (0600)")
	}
	b, err := os.ReadFile(path)
	if err != nil {
		return p, secret, err
	}
	if json.Unmarshal(b, &p) != nil || p.Version == 0 || authn.ValidateUsername(p.User) != nil || len(p.Key) != 64 {
		return p, secret, errors.New("invalid Vein pairing")
	}
	if _, err = hex.Decode(secret[:], []byte(p.Key)); err != nil || secret == [32]byte{} {
		return p, secret, errors.New("invalid Vein key")
	}
	return p, secret, nil
}

func (p Pairing) Authorized(path string, store *authn.Store) bool {
	current, _, err := Load(path)
	if err != nil || current != p {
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
	p := Pairing{User: u.Username, Version: u.TokenVersion, Control: authn.Has(perms, authn.PermConsoleControl), Key: hex.EncodeToString(key[:])}
	return p, key, nil
}

func (p Pairing) invitation(host string) string {
	return "vein://" + net.JoinHostPort(host, Port) + "?name=NanoKVM&key=" + p.Key
}

func (p Pairing) save(path string, store *authn.Store) error {
	file, err := os.CreateTemp(filepath.Dir(path), ".vein-*")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	err = json.NewEncoder(file).Encode(p)
	if err == nil {
		err = file.Sync()
	}
	if closeErr := file.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		return err
	}
	// A legacy account gets a transient generation until first login. Do not
	// replace a working pairing when the proposed one cannot be validated.
	if !p.Authorized(file.Name(), store) {
		return errors.New("log in to NanoKVM once to finish account migration and pair again")
	}
	return os.Rename(file.Name(), path)
}

func Pair(path string, store *authn.Store, username, host string) (string, error) {
	p, _, err := newPairing(store, username, host)
	if err != nil {
		return "", err
	}
	url := p.invitation(host)
	q, err := qrcode.New(url, qrcode.Medium)
	if err != nil {
		return "", err
	}
	if err = p.save(path, store); err != nil {
		return "", err
	}
	return fmt.Sprintf("Restart NanoKVM, then scan privately with iPhone Camera (control: %t):\n%s\n%s\n", p.Control, q.ToSmallString(false), url), nil
}
