//go:build !windows

package main

import (
	"fmt"
	"os"
	"os/exec"
	"runtime"

	"golang.org/x/sys/unix"
)

// The library uses a 0700 directory and individual 0600 records.
const deviceExt = ".json"

func configRoot() (string, error) { return os.UserConfigDir() }

// The directory inode stays in place when individual records are replaced.
func lockLibrary(path string) (*os.File, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, badFolder
	}
	for {
		err = unix.Flock(int(f.Fd()), unix.LOCK_EX)
		if err != unix.EINTR {
			break
		}
	}
	if err != nil {
		f.Close()
		return nil, badFolder
	}
	return f, nil
}

func deviceData(data []byte, _ bool) ([]byte, error) { return data, nil }

func openURL(link string) error {
	tool := "xdg-open"
	if runtime.GOOS == "darwin" {
		tool = "open"
	}
	cmd := exec.Command(tool, link)
	if err := cmd.Start(); err != nil {
		return err
	}
	go func() {
		if cmd.Wait() != nil {
			notify("Could not open a browser. Run vein-viewer --no-open from a terminal for a private launch link.")
		}
	}()
	return nil
}

func notify(message string) { fmt.Fprintln(os.Stderr, message) }
