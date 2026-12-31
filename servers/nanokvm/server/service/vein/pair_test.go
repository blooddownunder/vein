//go:build vein

package vein

import (
	"crypto/rand"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"NanoKVM-Server/authn"
)

func TestPairingFollowsAccountAndKeyRotation(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "vein.json")
	store := authn.NewStore(filepath.Join(dir, "accounts"))
	const host = "192.168.1.50"
	if err := store.Create("viewer", "test password", authn.RoleUser, authn.PermConsoleView); err != nil {
		t.Fatal(err)
	}
	if err := store.Create("operator", "test password", authn.RoleUser, authn.PermConsoleControl); err != nil {
		t.Fatal(err)
	}
	for _, username := range []string{"admin", "missing"} {
		if _, err := Pair(path, store, username, host); err == nil {
			t.Fatalf("paired %s without an eligible account", username)
		}
	}
	text, err := Pair(path, store, "viewer", host)
	if err != nil {
		t.Fatal(err)
	}
	view, key, err := Load(path)
	if err != nil || view.Control || !view.Authorized(path, store) ||
		!strings.Contains(text, "vein://"+host+":4900?name=NanoKVM&invite="+view.Key+"&role=view") {
		t.Fatalf("invalid viewer pairing: %v", err)
	}
	if _, err = Pair(path, store, "operator", "203.0.113.3"); err == nil || !view.Authorized(path, store) {
		t.Fatal("invalid address should leave the pairing unchanged")
	}
	if _, err = Pair(path, store, "operator", host); err != nil {
		t.Fatal(err)
	}
	op, newKey, err := Load(path)
	if err != nil || !op.Control || !op.Authorized(path, store) || key == newKey || !view.Authorized(path, store) {
		t.Fatalf("independent operator enrollment failed: %v", err)
	}
	if err = os.Chmod(path, 0644); err != nil {
		t.Fatal(err)
	}
	if op.Authorized(path, store) {
		t.Fatal("accepted a publicly readable key")
	}
	if err = os.Chmod(path, 0600); err != nil {
		t.Fatal(err)
	}
	if _, err = store.Revoke("operator"); err != nil {
		t.Fatal(err)
	}
	if op.Authorized(path, store) {
		t.Fatal("revoked account retained access")
	}
	disabled := false
	if _, _, err = store.Update("admin", "viewer", authn.UserPatch{Enabled: &disabled}); err != nil {
		t.Fatal(err)
	}
	if _, err = Pair(path, store, "viewer", host); err == nil {
		t.Fatal("disabled viewer paired")
	}
	if _, err = Pair(path, store, "operator", host); err != nil {
		t.Fatal(err)
	}
	op, _, err = Load(path)
	if err != nil {
		t.Fatal(err)
	}
	perms := []authn.Permission{authn.PermConsoleView}
	if _, _, err = store.Update("admin", "operator", authn.UserPatch{Permissions: &perms}); err != nil {
		t.Fatal(err)
	}
	if op.Authorized(path, store) {
		t.Fatal("control pairing survived loss of console.control")
	}
}

func TestClaimIsSingleUseAndLegacySurvives(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "vein.json")
	store := authn.NewStore(filepath.Join(dir, "accounts"))
	if err := store.Create("jo", "test password", authn.RoleUser, authn.PermConsoleControl); err != nil {
		t.Fatal(err)
	}
	legacy, _, err := newPairing(store, "jo", "192.168.1.5")
	if err != nil {
		t.Fatal(err)
	}
	data, _ := json.Marshal(map[string]any{"user": legacy.User, "control": true, "key": legacy.Key, "version": legacy.Version})
	if err := os.WriteFile(path, data, 0600); err != nil {
		t.Fatal(err)
	}
	legacy, _, err = Load(path)
	if err != nil || legacy.ID != "legacy" || legacy.Expires != 0 {
		t.Fatal("lost legacy credentials")
	}
	if _, err := Invite(path, store, "jo", "192.168.1.5", "Guest phone", true); err != nil {
		t.Fatal(err)
	}
	p, _, err := Load(path)
	if err != nil || p.Control || p.Expires <= time.Now().Unix() || p.Expires > time.Now().Unix()+300 {
		t.Fatal("wrong invitation")
	}
	if _, err := p.use(path, store, nil); err == nil {
		t.Fatal("used invitation as permanent key")
	}
	var won atomic.Int32
	var wg sync.WaitGroup
	for i := 0; i < 5; i++ {
		wg.Go(func() {
			var key [32]byte
			rand.Read(key[:])
			if _, err := p.use(path, store, key[:]); err == nil {
				won.Add(1)
			}
		})
	}
	wg.Wait()
	if won.Load() != 1 || p.Authorized(path, store) || !legacy.Authorized(path, store) {
		t.Fatal("claim was not isolated")
	}
	enrolled, _, err := Load(path)
	if err != nil || enrolled.Expires != 0 || enrolled.Control || enrolled.LastUsed == 0 || enrolled.ID != p.ID {
		t.Fatal("claim changed access")
	}
	if err := revoke(path, enrolled.ID); err != nil || enrolled.Authorized(path, store) || !legacy.Authorized(path, store) {
		t.Fatal("individual revoke failed")
	}
	if err := editDevices(path, func(list []Pairing) ([]Pairing, error) {
		p.Expires = time.Now().Unix() - 1
		return append(list, p), nil
	}); err != nil {
		t.Fatal(err)
	}
	list, err := loadDevices(path)
	if err != nil || len(list) != 1 || list[0].ID != "legacy" {
		t.Fatal("expired invitation remained active")
	}
}
