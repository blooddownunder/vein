//go:build vein

package main

import (
	"context"
	"fmt"
	"log"
	"os"
	"strings"
	"sync/atomic"
	"time"

	"NanoKVM-Server/authn"
	"NanoKVM-Server/common"
	"NanoKVM-Server/config"
	"NanoKVM-Server/service/storage"
	"NanoKVM-Server/service/vein"
	"NanoKVM-Server/service/vm"
	"NanoKVM-Server/service/ws"
	"NanoKVM-Server/utils"
	"github.com/gin-gonic/gin"
)

func veinCommand() bool {
	if len(os.Args) < 2 || os.Args[1] != "vein-pair" {
		return false
	}
	args := os.Args[2:]
	view := len(args) > 2 && args[len(args)-1] == "--view-only"
	if view {
		args = args[:len(args)-1]
	}
	if len(args) < 2 || len(args) > 3 || len(args) == 3 && strings.HasPrefix(args[2], "-") {
		log.Fatal("usage: NanoKVM-Server vein-pair USER LAN_IP [DEVICE] [--view-only]")
	}
	label := args[0]
	if len(args) == 3 {
		label = args[2]
	}
	text, err := vein.Invite(vein.PairPath, authn.DefaultStore, args[0], args[1], label, view)
	if err != nil {
		log.Fatal(err)
	}
	fmt.Print(text)
	return true
}

var viewerVersion atomic.Uint64

func captureHEVC(ctx context.Context, frames chan<- vein.Frame, requests <-chan struct{}) {
	vm.UpdateHdmiViewerSnapshot("vein", 1, viewerVersion.Add(1))
	defer func() { vm.UpdateHdmiViewerSnapshot("vein", 0, viewerVersion.Add(1)) }()
	vision := common.GetKvmVision()
	defer vision.StopHEVC()
	var lastWarning time.Time
	for ctx.Err() == nil {
		if utils.IsHdmiDisabled() {
			select {
			case <-ctx.Done():
				return
			case <-time.After(250 * time.Millisecond):
				continue
			}
		}
		select {
		case <-requests:
			vision.RequestHEVCIDR()
		default:
		}
		frame := vision.AcquireHEVC(3000, 30)
		frame.Release() // acquireFrame copied the encoded bytes into Go memory.
		if frame.Result < 0 || len(frame.Data) == 0 {
			if time.Since(lastWarning) > 10*time.Second {
				log.Printf("Vein: HEVC capture unavailable (%d; -5 means H.264 is busy)", frame.Result)
				lastWarning = time.Now()
			}
			select {
			case <-ctx.Done():
				return
			case <-time.After(100 * time.Millisecond):
			}
		}
		select {
		case frames <- vein.Frame{Width: frame.Width, Height: frame.Height, Data: frame.Data}:
		case <-ctx.Done():
			return
		}
	}
}

func startVein(r *gin.Engine) func() {
	addr := utils.ListenAddr(config.GetInstance().Host, vein.Port)
	audio := vein.NewUSBAudio(storage.LockVirtualDiskTransition)
	manager := vein.NewManager(vein.PairPath, authn.DefaultStore, addr, func(p vein.Pairing) vein.Platform {
		return vein.Platform{
			Capture:   captureHEVC,
			Audio:     audio.Capture,
			OpenInput: func() vein.Console { return ws.NewConsoleInput(p.User) },
		}
	})
	manager.Register(r, audio)
	return manager.Close
}
