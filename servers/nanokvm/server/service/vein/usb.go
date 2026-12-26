//go:build vein

package vein

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"

	"NanoKVM-Server/service/hid"
)

type audioStatus struct {
	Enabled bool `json:"enabled"`
	Ready   bool `json:"ready"`
}

type audioDevice interface {
	status() audioStatus
	set(bool) error
}

var errUSBBusy = errors.New("USB configuration is busy or incompatible")

// The preference survives boot; the configfs objects do not. Leave S03usbdev
// and the composite device's VID, PID, serial number and HID order intact.
type USBAudio struct {
	root, flag, recorder, pcmList string
	guard                         func() (func(), error)
}

func NewUSBAudio(guard func() (func(), error)) *USBAudio {
	u := &USBAudio{
		root: "/sys/kernel/config/usb_gadget/g0", flag: "/etc/kvm/vein-audio",
		recorder: "/usr/bin/arecord", pcmList: "/proc/asound/pcm", guard: guard,
	}
	if exists(u.flag) {
		if err := u.set(true); err != nil {
			log.Printf("Vein: USB audio unavailable: %v", err)
		}
	}
	return u
}

func exists(path string) bool {
	_, err := os.Lstat(path)
	return err == nil
}

func (u *USBAudio) link() string { return u.root + "/configs/c.1/uac1.vein" }

// Never fall back to the default card: it could be a local microphone.
func (u *USBAudio) pcm() string {
	b, err := os.ReadFile(u.pcmList)
	if err != nil {
		return ""
	}
	pcm := ""
	for _, line := range strings.Split(string(b), "\n") {
		var card, dev int
		var name string
		if n, _ := fmt.Sscanf(line, "%d-%d: %s", &card, &dev, &name); n != 3 ||
			name != "UAC1_PCM" || !strings.Contains(line, "capture 1") {
			continue
		}
		if pcm != "" {
			return "" // Ambiguous gadget.
		}
		pcm = fmt.Sprintf("hw:%d,%d", card, dev)
	}
	return pcm
}

func (u *USBAudio) status() audioStatus {
	on := exists(u.flag)
	return audioStatus{Enabled: on, Ready: on && exists(u.link()) && u.pcm() != "" && exists(u.recorder)}
}

func writeAttr(path, value string) error {
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_TRUNC, 0)
	if err != nil {
		return err
	}
	_, err = io.WriteString(f, value+"\n")
	return errors.Join(err, f.Close())
}

func (u *USBAudio) prepare() error {
	if _, err := os.Stat(u.recorder); err != nil {
		return err
	}
	dir := u.root + "/functions/uac1.vein"
	if err := os.Mkdir(dir, 0755); err != nil && !errors.Is(err, os.ErrExist) {
		return err
	}
	// Linux 5.10 UAC1 always advertises both streaming interfaces. Leave
	// playback initialized but silent; Vein only reads the capture side.
	for name, value := range map[string]string{
		"c_chmask": "3", "c_srate": "48000", "c_ssize": "2",
		"p_chmask": "3", "p_srate": "48000", "p_ssize": "2", "req_number": "8",
	} {
		if err := writeAttr(filepath.Join(dir, name), value); err != nil {
			return err
		}
	}
	return nil
}

func (u *USBAudio) save(on bool) error {
	if !on {
		if err := os.Remove(u.flag); err != nil && !errors.Is(err, os.ErrNotExist) {
			return err
		}
		return nil
	}
	if st, err := os.Lstat(u.flag); err == nil && st.Mode().IsRegular() {
		return nil
	}
	f, err := os.OpenFile(u.flag, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return err
	}
	return f.Close()
}

func (u *USBAudio) set(on bool) error {
	unlock, err := u.guard()
	if err != nil {
		return errUSBBusy
	}
	defer unlock()
	h := hid.GetHid()
	h.Lock()
	defer h.Unlock()
	if exists(u.link()) == on {
		return u.save(on)
	}
	// An unbind would eject even a locked medium, and could cut off a
	// management session using USB networking.
	mode, err := os.ReadFile(u.root + "/bcdDevice")
	if err != nil || strings.TrimSpace(string(mode)) != "0x0510" {
		return errUSBBusy
	}
	links, err := os.ReadDir(u.root + "/configs/c.1")
	if err != nil {
		return err
	}
	for _, entry := range links {
		if entry.Type()&os.ModeSymlink != 0 && !strings.HasPrefix(entry.Name(), "hid.") && entry.Name() != "uac1.vein" {
			return errUSBBusy
		}
	}
	udc, err := os.ReadFile(u.root + "/UDC")
	if err != nil || strings.TrimSpace(string(udc)) == "" {
		return errUSBBusy
	}
	if on {
		if err := u.prepare(); err != nil {
			return err
		}
	}
	h.CloseNoLock()
	defer hid.ReopenAfterRebind()
	return u.rebind(on, strings.TrimSpace(string(udc)))
}

// On a failed bind, missing PCM or persistence failure, restore the previous
// link set and bind the original controller before releasing the HID lock.
func (u *USBAudio) rebind(on bool, controller string) error {
	udc := u.root + "/UDC"
	link := func(enable bool) error {
		if enable {
			return os.Symlink(u.root+"/functions/uac1.vein", u.link())
		}
		return os.Remove(u.link())
	}
	bind := func() error {
		time.Sleep(150 * time.Millisecond)
		return writeAttr(udc, controller)
	}
	if err := writeAttr(udc, ""); err != nil {
		return err
	}
	if err := link(on); err != nil {
		return errors.Join(err, bind())
	}
	err := bind()
	if err == nil {
		if on && u.pcm() == "" {
			err = errors.New("USB audio capture device missing after bind")
		} else {
			err = u.save(on)
		}
		if err == nil {
			return nil
		}
		if unbindErr := writeAttr(udc, ""); unbindErr != nil {
			return errors.Join(err, unbindErr)
		}
	}
	return errors.Join(err, link(!on), bind())
}

// Capture is started only by an authenticated, audio-capable session.
// arecord is part of the board image. A pipe keeps PCM off disk and lets
// us cancel a blocked ALSA read when the host pauses or the USB link resets.
func (u *USBAudio) Capture(ctx context.Context, samples chan<- PCM) {
	var lastWarning time.Time
	for ctx.Err() == nil {
		reset := hid.GetHid().RebindSignal()
		if exists(u.flag) && exists(u.link()) {
			if device := u.pcm(); device != "" {
				err := u.record(ctx, reset, device, samples)
				if err != nil && ctx.Err() == nil && time.Since(lastWarning) > 30*time.Second {
					log.Printf("Vein: USB audio capture: %v", err)
					lastWarning = time.Now()
				}
			}
		}
		select {
		case <-ctx.Done():
			return
		case <-reset:
		case <-time.After(500 * time.Millisecond):
		}
	}
}

func (u *USBAudio) record(parent context.Context, reset <-chan struct{}, device string, samples chan<- PCM) error {
	ctx, cancel := context.WithCancel(parent)
	defer cancel()
	go func() {
		select {
		case <-ctx.Done():
		case <-reset:
			cancel()
		}
	}()
	cmd := exec.CommandContext(ctx, u.recorder, "-q", "-D", device, "-t", "raw", "-f", "S16_LE",
		"-c", "2", "-r", "48000", "--period-size=240", "--buffer-size=1920")
	pipe, err := cmd.StdoutPipe()
	if err != nil {
		return err
	}
	if err = cmd.Start(); err != nil {
		return err
	}
	var pcm PCM
	for ctx.Err() == nil {
		if _, err = io.ReadFull(pipe, pcm[:]); err != nil {
			break
		}
		select {
		case samples <- pcm:
		default: // Bound latency if a large IDR temporarily stalls the sender.
		}
	}
	interrupted := ctx.Err() != nil
	cancel()
	waitErr := cmd.Wait()
	if interrupted {
		return nil
	}
	return errors.Join(err, waitErr)
}
