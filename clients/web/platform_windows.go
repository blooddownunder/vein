package main

import (
	"bytes"
	"os"
	"path/filepath"
	"unsafe"

	"golang.org/x/sys/windows"
)

// Pairings belong to this device, even for a roaming Windows profile.
const deviceExt = ".vein"

func configRoot() (string, error) {
	return windows.KnownFolderPath(windows.FOLDERID_LocalAppData, 0)
}

// Keep a stable, empty lock file. LockFileEx works on separate handles in
// one process as well as across independent launches of the viewer.
func lockLibrary(path string) (*os.File, error) {
	f, err := os.OpenFile(filepath.Join(path, ".viewer.lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return nil, badFolder
	}
	if windows.LockFileEx(windows.Handle(f.Fd()), windows.LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &windows.Overlapped{}) != nil {
		f.Close()
		return nil, badFolder
	}
	return f, nil
}

// Protect the entire record with the current Windows user's data protection
// service. Never fall back to saving plaintext if the profile is unavailable.
func deviceData(data []byte, save bool) ([]byte, error) {
	if len(data) == 0 || len(data) > 4096 {
		return nil, badFolder
	}
	in := windows.DataBlob{Size: uint32(len(data)), Data: &data[0]}
	var out windows.DataBlob
	var err error
	if save {
		err = windows.CryptProtectData(&in, nil, nil, 0, nil, windows.CRYPTPROTECT_UI_FORBIDDEN, &out)
	} else {
		err = windows.CryptUnprotectData(&in, nil, nil, 0, nil, windows.CRYPTPROTECT_UI_FORBIDDEN, &out)
	}
	if err != nil {
		return nil, badFolder
	}
	defer windows.LocalFree(windows.Handle(unsafe.Pointer(out.Data)))
	b := unsafe.Slice(out.Data, out.Size)
	defer clear(b)
	if len(b) == 0 || len(b) > 4096 {
		return nil, badFolder
	}
	return bytes.Clone(b), nil
}

func openURL(link string) error {
	url, err := windows.UTF16PtrFromString(link)
	if err != nil {
		return err
	}
	return windows.ShellExecute(0, nil, url, nil, nil, windows.SW_SHOWNORMAL)
}

func notify(message string) {
	title, _ := windows.UTF16PtrFromString("Vein Remote")
	text, _ := windows.UTF16PtrFromString(message)
	windows.MessageBox(0, text, title, windows.MB_ICONERROR)
}
