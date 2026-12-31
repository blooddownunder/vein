//go:build vein

package vein

/*
#cgo CFLAGS: -I${SRCDIR}/../../../support/sg2002/vein
#cgo amd64 CFLAGS: -I${SRCDIR}/../../../build/vein/native/amd64
#cgo arm64 CFLAGS: -I${SRCDIR}/../../../build/vein/native/arm64
#cgo riscv64 CFLAGS: -I${SRCDIR}/../../../build/vein/native/riscv64
#cgo amd64 LDFLAGS: -L${SRCDIR}/../../../build/vein/native/amd64
#cgo arm64 LDFLAGS: -L${SRCDIR}/../../../build/vein/native/arm64
#cgo riscv64 LDFLAGS: -L${SRCDIR}/../../../build/vein/native/riscv64 -lnano-sdk
#cgo !riscv64 LDFLAGS: -lnano
#cgo LDFLAGS: -lm -lpthread -ldl
#include "bridge.h"
#include "wire.h"
// Blood writes these layouts directly. Reject incompatible protocol changes.
_Static_assert(VEIN_VERSION == 1 && sizeof(WireHead) == 16 && VEIN_TAG == 16, "Vein v1");
_Static_assert(sizeof(WireHello) == 68 && sizeof(WireWelcome) == 72, "handshake");
_Static_assert(sizeof(WireClaim) == 36 && sizeof(WireAccess) == 20, "device enrollment");
_Static_assert(sizeof(WireMode) == 12 && sizeof(WireVideo) == 8 && sizeof(WireVideoHead) == 24, "HEVC");
_Static_assert(AUDIO_RATE == 48000 && AUDIO_END == 1 && sizeof(WireAudio) == 968, "stereo");
_Static_assert(sizeof(WireEvent) == 12 && sizeof(WireAck) == 540, "input and feedback");
*/
import "C"

import "unsafe"

const (
	version       = C.VEIN_VERSION
	hello         = C.MSG_HELLO
	welcome       = C.MSG_WELCOME
	mode          = C.MSG_MODE
	inputAck      = C.MSG_INPUT_ACK
	video         = C.MSG_VIDEO
	audioMessage  = C.MSG_AUDIO
	ready         = C.MSG_READY
	ack           = C.MSG_ACK
	input         = C.MSG_INPUT
	bye           = C.MSG_BYE
	key           = C.MSG_KEY
	capAudio      = C.CAP_AUDIO
	capVideo      = C.CAP_VIDEO
	capAccess     = C.CAP_ACCESS
	capView       = C.CAP_VIEW
	capTake       = C.CAP_TAKE
	accessMessage = C.MSG_ACCESS
	welcomeAccess = C.WELCOME_ACCESS
	accessControl = C.ACCESS_CONTROL
	accessView    = C.ACCESS_VIEW
	accessBusy    = C.ACCESS_BUSY
	accessFull    = C.ACCESS_FULL
	accessMoved   = C.ACCESS_MOVED
	accessRevoked = C.ACCESS_REVOKED
	audioBody     = C.sizeof_WireAudio
)

// PCM contains 5 ms of interleaved 48 kHz stereo S16_LE, one Vein period.
type PCM [C.AUDIO_FRAMES * 2 * 2]byte

// Video bodies live until the next picture. The session can interleave
// audio, feedback and input using a separate, short-lived scratch buffer.
type core struct {
	ptr    *C.nv_core
	out    *byte
	parts  *byte
	failed bool
}

func newCore() *core {
	p := C.nv_new()
	if p == nil {
		return nil
	}
	return &core{ptr: p, out: (*byte)(C.nv_output(p)), parts: (*byte)(C.nv_video_output(p))}
}

func (c *core) close() { C.nv_free(c.ptr) }

func (c *core) result(n C.int) []byte {
	if n < 0 {
		c.failed = true
		return nil
	}
	return unsafe.Slice(c.out, int(n))
}

func (c *core) mode(id uint32, w, h uint16) []byte {
	C.nv_reset_video(c.ptr)
	return c.result(C.nv_set_mode(c.ptr, C.uint32_t(id), C.uint32_t(w), C.uint32_t(h)))
}

func (c *core) video(f Frame, payload int, picture, mode uint32, asof uint64, needKey bool) []byte {
	key := C.uint32_t(0)
	if needKey {
		key = 1
	}
	n := C.nv_packetize(c.ptr, (*C.uint8_t)(unsafe.SliceData(f.Data)), C.uint32_t(len(f.Data)),
		C.uint32_t(payload), C.uint32_t(picture), C.uint32_t(mode), C.uint32_t(f.Width), C.uint32_t(f.Height),
		C.uint64_t(asof), key)
	if n < 0 {
		c.failed = true
		return nil
	}
	return unsafe.Slice(c.parts, int(n))
}

func (c *core) input(data []byte) []byte {
	return c.result(C.nv_reports(c.ptr, (*C.uint8_t)(unsafe.SliceData(data)), C.uint32_t(len(data))))
}

func (c *core) sound(pcm *PCM, end bool) []byte {
	flag := C.uint32_t(0)
	if end {
		flag = 1
	}
	return c.result(C.nv_sound(c.ptr, (*C.uint8_t)(&pcm[0]), flag))
}

func (c *core) record(slot int, now uint32) {
	C.nv_record(c.ptr, C.uint32_t(slot), C.uint32_t(now))
}

func (c *core) missing(data []byte, latest uint64, now uint32) []byte {
	n := C.nv_missing(c.ptr, (*C.uint8_t)(unsafe.SliceData(data)), C.uint32_t(len(data)), C.uint64_t(latest), C.uint32_t(now))
	return c.result(n * 4)
}
