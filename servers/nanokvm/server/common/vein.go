//go:build vein

package common

/*
#include "kvm_vision.h"
*/
import "C"

func (k *KvmVision) RequestHEVCIDR() {
	k.mutex.RLock()
	defer k.mutex.RUnlock()
	if !k.closed {
		C.kvmv_request_hevc_idr()
	}
}
