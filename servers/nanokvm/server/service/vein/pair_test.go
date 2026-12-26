//go:build vein

package vein

import (
	"os"
	"path/filepath"
	"strings"
	"testing"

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
		!strings.Contains(text, "vein://"+host+":4900?name=NanoKVM&key="+view.Key) {
		t.Fatalf("invalid viewer pairing: %v", err)
	}
	if _, err = Pair(path, store, "operator", "203.0.113.3"); err == nil || !view.Authorized(path, store) {
		t.Fatal("invalid address should leave the pairing unchanged")
	}
	if _, err = Pair(path, store, "operator", host); err != nil {
		t.Fatal(err)
	}
	op, newKey, err := Load(path)
	if err != nil || !op.Control || !op.Authorized(path, store) || key == newKey || view.Authorized(path, store) {
		t.Fatalf("operator rotation failed: %v", err)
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
