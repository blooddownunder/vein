// Link the production encoder manager against the SDK headers and a simulated
// VI/VPSS/VENC device. Run in the disposable C906 test container only.
#include "kvm_mmf.hpp"
#include "cvi_venc.h"
#include "sample_comm.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/ioctl.h>
#include <linux/cvi_vc_drv_ioctl.h>

static struct Device {
    bool created, running, leased;
    VENC_CHN_ATTR_S attr;
} devices[2];
static int requests;
static unsigned pools;
static bool fail_start;

// No stale channels at startup. The test container supplies empty device files.
extern "C" int __wrap_ioctl(int, int op, ...) {
    assert(op == CVI_VC_VENC_GET_CHN_ATTR);
    return CVI_ERR_VENC_UNEXIST;
}
CVI_S32 CVI_SYS_Init() { return 0; }
CVI_S32 CVI_SYS_Exit() { return 0; }
CVI_S32 CVI_SYS_GetBindbySrc(const MMF_CHN_S *, MMF_BIND_DEST_S *d) { d->u32Num = 0; return 0; }
CVI_S32 CVI_SYS_UnBind(const MMF_CHN_S *, const MMF_CHN_S *) { std::abort(); }
CVI_S32 CVI_VPSS_GetGrpAttr(VPSS_GRP, VPSS_GRP_ATTR_S *) { return CVI_ERR_VPSS_UNEXIST; }
CVI_S32 SAMPLE_COMM_VI_ParseIni(SAMPLE_INI_CFG_S *ini) {
    ini->devNum = 1;
    ini->enSnsType[0] = LONTIUM_LT6911_2M_60FPS_8BIT;
    return 0;
}
CVI_S32 CVI_VI_SetDevNum(CVI_U32) { return 0; }
CVI_S32 SAMPLE_COMM_VI_IniToViCfg(SAMPLE_INI_CFG_S *, SAMPLE_VI_CONFIG_S *) { return 0; }
CVI_S32 SAMPLE_COMM_VI_GetSizeBySensor(SAMPLE_SNS_TYPE_E, PIC_SIZE_E *p) { *p = PIC_1080P; return 0; }
CVI_S32 SAMPLE_COMM_SYS_GetPicSize(PIC_SIZE_E, SIZE_S *s) { *s = {1920, 1080}; return 0; }
CVI_S32 SAMPLE_COMM_SYS_Init(VB_CONFIG_S *) { return 0; }
CVI_S32 CVI_VPSS_CreateGrp(VPSS_GRP, const VPSS_GRP_ATTR_S *) { return 0; }
CVI_S32 CVI_VPSS_ResetGrp(VPSS_GRP) { return 0; }
CVI_S32 CVI_VPSS_StartGrp(VPSS_GRP) { return 0; }
CVI_S32 CVI_VPSS_StopGrp(VPSS_GRP) { return 0; }
CVI_S32 CVI_VPSS_DestroyGrp(VPSS_GRP) { return 0; }
CVI_S32 SAMPLE_COMM_VI_Bind_VPSS(VI_PIPE, VI_CHN, VPSS_GRP) { return 0; }
CVI_S32 SAMPLE_COMM_VI_UnBind_VPSS(VI_PIPE, VI_CHN, VPSS_GRP) { return 0; }
CVI_S32 SAMPLE_PLAT_VI_INIT(SAMPLE_VI_CONFIG_S *) { return 0; }
CVI_S32 SAMPLE_COMM_VI_DestroyIsp(SAMPLE_VI_CONFIG_S *) { return 0; }
CVI_S32 SAMPLE_COMM_VI_DestroyVi(SAMPLE_VI_CONFIG_S *) { return 0; }
CVI_S32 CVI_VB_Exit() { assert(pools == 0); return 0; }
VB_POOL CVI_VB_CreatePool(VB_POOL_CONFIG_S *cfg) {
    unsigned id = !std::strcmp(cfg->acName, "kvm_mjpeg");
    assert(!(pools & (1u << id)));
    pools |= 1u << id;
    return id;
}
CVI_S32 CVI_VB_DestroyPool(VB_POOL id) {
    assert(id < 2 && !devices[id].created && (pools & (1u << id)));
    pools &= ~(1u << id);
    return 0;
}
CVI_S32 CVI_VPSS_SetChnAttr(VPSS_GRP, VPSS_CHN, const VPSS_CHN_ATTR_S *a) {
    assert(a->enPixelFormat == PIXEL_FORMAT_NV21 && a->stFrameRate.s32DstFrameRate == 30);
    return 0;
}
CVI_S32 CVI_VPSS_AttachVbPool(VPSS_GRP, VPSS_CHN, VB_POOL) { return 0; }
CVI_S32 CVI_VPSS_DetachVbPool(VPSS_GRP, VPSS_CHN) { return 0; }
CVI_S32 CVI_VPSS_EnableChn(VPSS_GRP, VPSS_CHN) { return 0; }
CVI_S32 CVI_VPSS_DisableChn(VPSS_GRP, VPSS_CHN id) { assert(!devices[id].created); return 0; }
CVI_S32 SAMPLE_COMM_VPSS_Bind_VENC(VPSS_GRP, VPSS_CHN ch, VENC_CHN id) { assert(ch == id); return 0; }
CVI_S32 SAMPLE_COMM_VPSS_UnBind_VENC(VPSS_GRP, VPSS_CHN ch, VENC_CHN id) { assert(ch == id); return 0; }

CVI_S32 CVI_VENC_CreateChn(VENC_CHN id, const VENC_CHN_ATTR_S *a) {
    const auto type = a->stVencAttr.enType;
    assert(id == (type == PT_MJPEG ? 1 : 0) && !devices[id].created);
    assert(a->stVencAttr.bByFrame && a->stVencAttr.u32PicWidth == 1920 && a->stVencAttr.u32PicHeight == 1080);
    if (type == PT_H265) {
        assert(a->stRcAttr.enRcMode == VENC_RC_MODE_H265CBR);
        const auto &rc = a->stRcAttr.stH265Cbr;
        assert(rc.u32Gop == 12 && rc.fr32DstFrameRate == 30 && rc.u32BitRate == 3000);
    } else if (type == PT_H264) {
        assert(a->stRcAttr.enRcMode == VENC_RC_MODE_H264CBR && a->stRcAttr.stH264Cbr.u32Gop == 30);
    } else {
        assert(type == PT_MJPEG && a->stRcAttr.stMjpegFixQp.u32Qfactor == 80);
    }
    devices[id] = {true, false, false, *a};
    return 0;
}
CVI_S32 CVI_VENC_GetH264Vui(VENC_CHN, VENC_H264_VUI_S *) { return 0; }
CVI_S32 CVI_VENC_SetH264Vui(VENC_CHN, const VENC_H264_VUI_S *) { return 0; }
CVI_S32 CVI_VENC_GetH265Vui(VENC_CHN, VENC_H265_VUI_S *) { return 0; }
CVI_S32 CVI_VENC_SetH265Vui(VENC_CHN id, const VENC_H265_VUI_S *v) {
    assert(id == 0 && v->stVuiVideoSignal.video_signal_type_present_flag);
    return 0;
}
CVI_S32 CVI_VENC_StartRecvFrame(VENC_CHN id, const VENC_RECV_PIC_PARAM_S *) {
    assert(devices[id].created && !devices[id].running);
    if (fail_start) return CVI_FAILURE;
    devices[id].running = true;
    return 0;
}
CVI_S32 CVI_VENC_RequestIDR(VENC_CHN id, CVI_BOOL instant) {
    assert(id == 0 && instant && devices[id].running && devices[id].attr.stVencAttr.enType == PT_H265);
    ++requests;
    return 0;
}
CVI_S32 CVI_VENC_GetStream(VENC_CHN id, VENC_STREAM_S *s, CVI_S32) {
    auto &d = devices[id];
    assert(d.running && !d.leased && s->u32PackCount >= 2);
    d.leased = true;
    static CVI_U8 data[] = {99, 0, 0, 1, 99, 38, 1, 42};
    s->u32PackCount = 2;
    for (unsigned i = 0; i < 2; ++i) {
        auto &pack = s->pstPack[i];
        pack = {};
        pack.pu8Addr = data + 4 * i;
        pack.u32Offset = 1;
        pack.u32Len = 4;
        pack.u64PTS = 100;
    }
    if (d.attr.stVencAttr.enType == PT_H265) s->pstPack[1].DataType.enH265EType = H265E_NALU_IDRSLICE;
    if (d.attr.stVencAttr.enType == PT_H264) s->pstPack[1].DataType.enH264EType = H264E_NALU_IDRSLICE;
    return 0;
}
CVI_S32 CVI_VENC_ReleaseStream(VENC_CHN id, VENC_STREAM_S *) {
    assert(devices[id].leased);
    devices[id].leased = false;
    return 0;
}
CVI_S32 CVI_VENC_StopRecvFrame(VENC_CHN id) {
    assert(!devices[id].leased && devices[id].running);
    devices[id].running = false;
    return 0;
}
CVI_S32 CVI_VENC_ResetChn(VENC_CHN) { return 0; }
CVI_S32 CVI_VENC_DestroyChn(VENC_CHN id) {
    assert(devices[id].created && !devices[id].running);
    devices[id] = {};
    return 0;
}

int main() {
    using namespace kvm_mmf;
    auto read = [](Codec codec, int expected = 0) {
        Frame f;
        int status = acquire(codec, 1920, 1080, codec == MJPEG ? 80 : 3000, 30, codec == H265 ? 12 : 30, &f);
        assert(status == expected);
        if (!status) {
            const uint8_t data[] = {0, 0, 1, 38, 1, 42};
            assert(f.size == sizeof data && !std::memcmp(f.data, data, sizeof data));
            assert(f.keyframe == (codec != MJPEG) && f.timestamp && f.token);
            std::free(f.data);
        } else {
            assert(!f.data && !f.token);
        }
        return f.token;
    };
    auto first = read(H265);
    auto jpeg = read(MJPEG);
    read(H264, -5);
    stop(H264);
    release(H264, first);
    assert(devices[0].leased && devices[1].leased);
    release(H265, first);
    read(H264, -5); // The HEVC stream still owns channel zero between pictures.
    request_hevc_idr();
    assert(requests == 1);
    stop(H265);
    auto web = read(H264);
    assert(web != first && devices[1].leased);
    request_hevc_idr();
    stop(H265);
    read(H265, -5);
    assert(requests == 1 && devices[0].leased);
    release(H264, web);
    stop(H264);
    fail_start = true;
    read(H265, -2);
    assert(pools == 2 && devices[1].leased);
    fail_start = false;
    release(MJPEG, jpeg);
    auto stale = read(H265);
    assert(restart());
    auto current = read(H265);
    assert(stale != current);
    release(H265, stale);
    assert(devices[0].leased);
    release(H265, current);
    deinitialize();
    assert(!devices[0].created && !devices[1].created && !pools);
    std::puts("C906: HEVC settings, H.264 switching, MJPEG, startup failure and stale leases passed");
}
