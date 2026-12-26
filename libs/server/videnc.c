#define _GNU_SOURCE
#include "videnc.h"
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <va/va.h>

#define INPUTS 2
#define RECON 2

// libva is loaded at run time, so the server also runs on hosts without it.
#define CALLS(X)                                                                                                                        \
    X(vaInitialize) X(vaTerminate) X(vaQueryVendorString) X(vaGetConfigAttributes) X(vaCreateConfig) X(vaDestroyConfig)                  \
    X(vaCreateSurfaces) X(vaDestroySurfaces) X(vaCreateContext) X(vaDestroyContext) X(vaCreateBuffer) X(vaDestroyBuffer)                 \
    X(vaMapBuffer) X(vaUnmapBuffer) X(vaBeginPicture) X(vaRenderPicture) X(vaEndPicture) X(vaSyncSurface)                                \
    X(vaDeriveImage) X(vaDestroyImage) X(vaErrorStr) X(vaSetInfoCallback) X(vaSetErrorCallback)
#define DECLARE(f) static __typeof__(&f) p_##f;
CALLS(DECLARE)
static VADisplay (*p_vaGetDisplayDRM)(int fd);

struct VideoEnc {
    int fd;
    VADisplay dpy;
    VAConfigID config;
    VAContextID ctx;
    VASurfaceID input[INPUTS], recon[RECON];
    VABufferID coded;
    bool mapped;
    uint32_t width, height, cw, ch; // picture and coded size
    uint32_t packed, rc;
    VAConfigAttribValEncHEVCFeatures feat;
    VAConfigAttribValEncHEVCBlockSizes block;
    uint32_t ctb_log2, min_cb_log2, tb_depth;
    uint32_t in; // input that holds the current picture
    uint64_t count; // pictures since the last key
    uint8_t *joined;
    size_t joined_len;
    char name[128];
};

static bool load(char *why, size_t n) {
    static int state;
    if (state) return state > 0;
    void *va = dlopen("libva.so.2", RTLD_NOW), *drm = dlopen("libva-drm.so.2", RTLD_NOW);
    state = -1;
    if (!va || !drm) return snprintf(why, n, "libva is not installed"), false;
#define FIND(f) if (!(p_##f = (__typeof__(p_##f))dlsym(va, #f))) return snprintf(why, n, "libva has no " #f), false;
    CALLS(FIND)
    if (!(p_vaGetDisplayDRM = (__typeof__(p_vaGetDisplayDRM))dlsym(drm, "vaGetDisplayDRM"))) return snprintf(why, n, "libva has no vaGetDisplayDRM"), false;
    state = 1;
    return true;
}

// ---------------------------------------------------------------------------
// Headers

typedef struct {
    uint8_t b[256];
    size_t bits;
} Bits;

static void put(Bits *w, uint32_t n, uint32_t v) {
    while (n--) {
        if (v >> n & 1) w->b[w->bits / 8] |= (uint8_t)(0x80 >> (w->bits % 8));
        w->bits++;
    }
}
static void ue(Bits *w, uint32_t v) {
    uint32_t n = 31 - (uint32_t)__builtin_clz(v + 1);
    put(w, n, 0), put(w, n + 1, v + 1);
}
static void se(Bits *w, int32_t v) { ue(w, v > 0 ? (uint32_t)v * 2 - 1 : (uint32_t)-v * 2); }
static void nal(Bits *w, uint32_t type) { put(w, 32, 1), put(w, 1, 0), put(w, 6, type), put(w, 6, 0), put(w, 3, 1); }
static void trail(Bits *w) {
    put(w, 1, 1);
    while (w->bits % 8) put(w, 1, 0);
}

static void profile(Bits *w) {
    put(w, 2, 0), put(w, 1, 1), put(w, 5, 1); // main profile, high tier
    put(w, 32, 0x60000000);                   // compatible with main and main 10
    put(w, 1, 1), put(w, 1, 0), put(w, 1, 1), put(w, 1, 1); // progressive, not interlaced, non-packed, frames only
    put(w, 32, 0), put(w, 12, 0);
    put(w, 8, 153);
}

static void vps(Bits *w) {
    nal(w, 32);
    put(w, 4, 0), put(w, 2, 3), put(w, 6, 0), put(w, 3, 0), put(w, 1, 1), put(w, 16, 0xffff);
    profile(w);
    put(w, 1, 1), ue(w, 1), ue(w, 0), ue(w, 0); // two pictures, no reordering
    put(w, 6, 0), ue(w, 0), put(w, 1, 0), put(w, 1, 0);
    trail(w);
}

static void sps(const VideoEnc *e, Bits *w) {
    nal(w, 33);
    put(w, 4, 0), put(w, 3, 0), put(w, 1, 1);
    profile(w);
    ue(w, 0), ue(w, 1), ue(w, e->cw), ue(w, e->ch);
    bool crop = e->cw != e->width || e->ch != e->height;
    put(w, 1, crop);
    if (crop) ue(w, 0), ue(w, (e->cw - e->width) / 2), ue(w, 0), ue(w, (e->ch - e->height) / 2);
    ue(w, 0), ue(w, 0);
    ue(w, 12); // 16-bit picture order count
    put(w, 1, 1), ue(w, 1), ue(w, 0), ue(w, 0);
    ue(w, e->min_cb_log2 - 3), ue(w, e->ctb_log2 - e->min_cb_log2);
    ue(w, e->block.bits.log2_min_luma_transform_block_size_minus2);
    ue(w, e->block.bits.log2_max_luma_transform_block_size_minus2 - e->block.bits.log2_min_luma_transform_block_size_minus2);
    ue(w, e->tb_depth), ue(w, e->tb_depth);
    put(w, 1, 0); // scaling lists
    put(w, 1, e->feat.bits.amp != 0), put(w, 1, e->feat.bits.sao != 0), put(w, 1, 0);
    ue(w, 0);     // reference sets are in the slices
    put(w, 1, 0); // long-term references
    put(w, 1, e->feat.bits.temporal_mvp != 0), put(w, 1, e->feat.bits.strong_intra_smoothing != 0);
    put(w, 1, 1); // VUI: full range BT.709
    put(w, 1, 0), put(w, 1, 0), put(w, 1, 1);
    put(w, 3, 5), put(w, 1, 1), put(w, 1, 1), put(w, 8, 1), put(w, 8, 1), put(w, 8, 1);
    put(w, 1, 0), put(w, 3, 0), put(w, 1, 0), put(w, 1, 0), put(w, 1, 0);
    put(w, 1, 0);
    trail(w);
}

static void pps(const VideoEnc *e, Bits *w) {
    nal(w, 34);
    ue(w, 0), ue(w, 0), put(w, 1, 0), put(w, 1, 0), put(w, 3, 0);
    put(w, 1, e->feat.bits.sign_data_hiding != 0), put(w, 1, 0);
    ue(w, 0), ue(w, 0), se(w, 0);
    put(w, 1, 0), put(w, 1, e->feat.bits.transform_skip != 0);
    put(w, 1, e->feat.bits.cu_qp_delta != 0);
    if (e->feat.bits.cu_qp_delta) ue(w, e->ctb_log2 - e->min_cb_log2);
    se(w, 0), se(w, 0), put(w, 1, 0);
    put(w, 1, 0), put(w, 1, 0), put(w, 1, 0), put(w, 1, 0), put(w, 1, 0);
    put(w, 1, 1); // filter across slices
    put(w, 1, 0), put(w, 1, 0), put(w, 1, 0), ue(w, 0), put(w, 1, 0), put(w, 1, 0);
    trail(w);
}

static void slice(const VideoEnc *e, Bits *w, bool key) {
    nal(w, key ? 19 : 1);
    put(w, 1, 1);
    if (key) put(w, 1, 0);
    ue(w, 0), ue(w, key ? 2 : 1);
    if (!key) {
        put(w, 16, (uint32_t)e->count & 0xffff);
        put(w, 1, 0), ue(w, 1), ue(w, 0), ue(w, 0), put(w, 1, 1); // the picture before this one
        if (e->feat.bits.temporal_mvp) put(w, 1, 0);
    }
    if (e->feat.bits.sao) put(w, 1, 1), put(w, 1, 1);
    if (!key) put(w, 1, 0), ue(w, 0);
    se(w, 0);
    put(w, 1, 1);
    trail(w);
}

// ---------------------------------------------------------------------------
// Encoder

static VABufferID buffer(VideoEnc *e, VABufferType type, uint32_t size, void *data) {
    VABufferID id = VA_INVALID_ID;
    if (p_vaCreateBuffer(e->dpy, e->ctx, type, size, 1, data, &id) != VA_STATUS_SUCCESS) return VA_INVALID_ID;
    return id;
}

static VABufferID misc(VideoEnc *e, VAEncMiscParameterType type, const void *body, uint32_t len) {
    uint32_t tmp[64] = {0};
    memcpy(tmp, &type, sizeof type);
    memcpy((uint8_t *)tmp + offsetof(VAEncMiscParameterBuffer, data), body, len);
    return buffer(e, VAEncMiscParameterBufferType, (uint32_t)offsetof(VAEncMiscParameterBuffer, data) + len, tmp);
}

// Appends one NAL unit with emulation prevention bytes. The start code itself stays as it is.
static size_t escape(uint8_t *out, size_t len, const Bits *w) {
    size_t bytes = w->bits / 8, zeros = 0;
    for (size_t i = 0; i < bytes; i++) {
        if (i >= 4 && zeros >= 2 && w->b[i] <= 3) out[len++] = 3, zeros = 0;
        out[len++] = w->b[i];
        zeros = i >= 4 && w->b[i] == 0 ? zeros + 1 : 0;
    }
    return len;
}

static uint32_t packed(VideoEnc *e, VABufferID *ids, uint32_t n, uint32_t type, uint8_t *data, size_t len) {
    VAEncPackedHeaderParameterBuffer p = {.type = type, .bit_length = (uint32_t)len * 8, .has_emulation_bytes = 1};
    ids[n++] = buffer(e, VAEncPackedHeaderParameterBufferType, sizeof p, &p);
    ids[n++] = buffer(e, VAEncPackedHeaderDataBufferType, (uint32_t)len, data);
    return n;
}

static void quiet(void *ctx, const char *msg) { (void)ctx, (void)msg; }

static bool open_node(VideoEnc *e, const char *node, char *why, size_t n) {
    VAStatus s;
    int major, minor;
    if ((e->fd = open(node, O_RDWR | O_CLOEXEC)) < 0) return snprintf(why, n, "%s: %m", node), false;
    if (!(e->dpy = p_vaGetDisplayDRM(e->fd))) return snprintf(why, n, "%s: no VA driver", node), false;
    p_vaSetInfoCallback(e->dpy, quiet, NULL), p_vaSetErrorCallback(e->dpy, quiet, NULL);
    if ((s = p_vaInitialize(e->dpy, &major, &minor)) != VA_STATUS_SUCCESS) {
        e->dpy = NULL;
        return snprintf(why, n, "%s: %s", node, p_vaErrorStr(s)), false;
    }
    snprintf(e->name, sizeof e->name, "%s", p_vaQueryVendorString(e->dpy));
    VAConfigAttrib a[] = {{VAConfigAttribRTFormat, 0}, {VAConfigAttribRateControl, 0}, {VAConfigAttribEncPackedHeaders, 0}, {VAConfigAttribEncHEVCFeatures, 0},
                          {VAConfigAttribEncHEVCBlockSizes, 0}, {VAConfigAttribMaxPictureWidth, 0}, {VAConfigAttribMaxPictureHeight, 0}};
    if (p_vaGetConfigAttributes(e->dpy, VAProfileHEVCMain, VAEntrypointEncSlice, a, sizeof a / sizeof *a) != VA_STATUS_SUCCESS || !(a[0].value & VA_RT_FORMAT_YUV420))
        return snprintf(why, n, "%s: %s has no HEVC encoder", node, e->name), false;
    e->rc = a[1].value & VA_RC_VBR ? VA_RC_VBR : VA_RC_CBR;
    if (!(a[1].value & e->rc)) return snprintf(why, n, "%s: no rate control", node), false;
    if ((a[5].value != VA_ATTRIB_NOT_SUPPORTED && e->width > a[5].value) || (a[6].value != VA_ATTRIB_NOT_SUPPORTED && e->height > a[6].value))
        return snprintf(why, n, "%s: %ux%u is too large for its encoder", node, e->width, e->height), false;
    const uint32_t need = VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_SLICE;
    if (a[2].value == VA_ATTRIB_NOT_SUPPORTED || (a[2].value & need) != need) return snprintf(why, n, "%s: its driver writes its own headers", node), false;
    if (a[3].value == VA_ATTRIB_NOT_SUPPORTED || a[4].value == VA_ATTRIB_NOT_SUPPORTED) return snprintf(why, n, "%s: its driver is too old", node), false;
    e->feat.value = a[3].value, e->block.value = a[4].value;
    e->ctb_log2 = e->block.bits.log2_max_coding_tree_block_size_minus3 + 3;
    e->min_cb_log2 = e->block.bits.log2_min_luma_coding_block_size_minus3 + 3;
    e->tb_depth = e->block.bits.max_max_transform_hierarchy_depth_inter;
    uint32_t align = 1u << e->ctb_log2;
    e->cw = (e->width + align - 1) & ~(align - 1);
    e->ch = (e->height + 15) & ~15u;

    VAConfigAttrib c[] = {{VAConfigAttribRTFormat, VA_RT_FORMAT_YUV420}, {VAConfigAttribRateControl, e->rc}, {VAConfigAttribEncPackedHeaders, need}};
    if ((s = p_vaCreateConfig(e->dpy, VAProfileHEVCMain, VAEntrypointEncSlice, c, 3, &e->config)) != VA_STATUS_SUCCESS) goto bad;
    VASurfaceAttrib f[2] = {{VASurfaceAttribPixelFormat, VA_SURFACE_ATTRIB_SETTABLE, {VAGenericValueTypeInteger, {.i = VA_FOURCC_NV12}}},
                            {VASurfaceAttribUsageHint, VA_SURFACE_ATTRIB_SETTABLE, {VAGenericValueTypeInteger, {.i = VA_SURFACE_ATTRIB_USAGE_HINT_ENCODER}}}};
    if ((s = p_vaCreateSurfaces(e->dpy, VA_RT_FORMAT_YUV420, e->cw, e->ch, e->input, INPUTS, f, 2)) != VA_STATUS_SUCCESS) goto bad;
    if ((s = p_vaCreateSurfaces(e->dpy, VA_RT_FORMAT_YUV420, e->cw, e->ch, e->recon, RECON, f, 2)) != VA_STATUS_SUCCESS) goto bad;
    if ((s = p_vaCreateContext(e->dpy, e->config, (int)e->cw, (int)e->ch, VA_PROGRESSIVE, e->recon, RECON, &e->ctx)) != VA_STATUS_SUCCESS) goto bad;
    e->coded = buffer(e, VAEncCodedBufferType, e->cw * e->ch * 3 / 2 + 65536, NULL);
    if (e->coded == VA_INVALID_ID) return snprintf(why, n, "%s: out of memory", node), false;
    return true;
bad:
    return snprintf(why, n, "%s: %s", node, p_vaErrorStr(s)), false;
}

static void shut(VideoEnc *e) {
    if (e->dpy) {
        if (e->mapped) p_vaUnmapBuffer(e->dpy, e->coded);
        if (e->coded != VA_INVALID_ID) p_vaDestroyBuffer(e->dpy, e->coded);
        if (e->ctx != VA_INVALID_ID) p_vaDestroyContext(e->dpy, e->ctx);
        if (e->recon[0] != VA_INVALID_ID) p_vaDestroySurfaces(e->dpy, e->recon, RECON);
        if (e->input[0] != VA_INVALID_ID) p_vaDestroySurfaces(e->dpy, e->input, INPUTS);
        if (e->config != VA_INVALID_ID) p_vaDestroyConfig(e->dpy, e->config);
        p_vaTerminate(e->dpy);
    }
    if (e->fd >= 0) close(e->fd);
    free(e->joined);
}

static VideoEnc fresh_enc(uint32_t w, uint32_t h) {
    return (VideoEnc){.fd = -1, .width = w, .height = h, .config = VA_INVALID_ID, .ctx = VA_INVALID_ID, .coded = VA_INVALID_ID, .input = {VA_INVALID_ID}, .recon = {VA_INVALID_ID}};
}

VideoEnc *videnc_open(const char *node, uint32_t w, uint32_t h, char *why, size_t n) {
    if (!load(why, n)) return NULL;
    VideoEnc *e = malloc(sizeof *e);
    if (!e) return NULL;
    snprintf(why, n, "no GPU render node");
    char path[64];
    for (int i = node ? 191 : 128; i < 192; i++) {
        snprintf(path, sizeof path, "/dev/dri/renderD%d", i);
        if (!node && access(path, F_OK)) continue;
        *e = fresh_enc(w, h);
        if (open_node(e, node ? node : path, why, n)) return e;
        shut(e);
    }
    free(e);
    return NULL;
}

void videnc_close(VideoEnc *e) {
    if (!e) return;
    shut(e);
    free(e);
}

const char *videnc_name(const VideoEnc *e) { return e->name; }
void videnc_size(const VideoEnc *e, uint32_t *w, uint32_t *h) { *w = e->cw, *h = e->ch; }

bool videnc_upload(VideoEnc *e, const uint8_t *y, const uint8_t *uv, uint32_t stride) {
    VAImage img;
    uint8_t *map;
    e->in = (e->in + 1) % INPUTS;
    if (p_vaDeriveImage(e->dpy, e->input[e->in], &img) != VA_STATUS_SUCCESS) return false;
    bool ok = img.format.fourcc == VA_FOURCC_NV12 && p_vaMapBuffer(e->dpy, img.buf, (void **)&map) == VA_STATUS_SUCCESS;
    if (ok) {
        for (uint32_t r = 0; r < e->ch; r++) memcpy(map + img.offsets[0] + (size_t)r * img.pitches[0], y + (size_t)r * stride, e->cw);
        for (uint32_t r = 0; r < e->ch / 2; r++) memcpy(map + img.offsets[1] + (size_t)r * img.pitches[1], uv + (size_t)r * stride, e->cw);
        p_vaUnmapBuffer(e->dpy, img.buf);
    }
    p_vaDestroyImage(e->dpy, img.image_id);
    return ok;
}

bool videnc_encode(VideoEnc *e, bool key, uint32_t bps, uint32_t fps, const uint8_t **data, size_t *len) {
    if (e->mapped) p_vaUnmapBuffer(e->dpy, e->coded), e->mapped = false;
    if (key) e->count = 0;
    VABufferID ids[24];
    uint32_t n = 0;
    const VAPictureHEVC none = {VA_INVALID_SURFACE, 0, VA_PICTURE_HEVC_INVALID, {0}};
    VAPictureHEVC cur = {e->recon[e->count % RECON], (int32_t)(e->count & 0xffff), 0, {0}};
    VAPictureHEVC ref = {e->recon[(e->count + RECON - 1) % RECON], (int32_t)((e->count - 1) & 0xffff), VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE, {0}};

    VAEncSequenceParameterBufferHEVC q = {.general_profile_idc = 1, .general_level_idc = 153, .general_tier_flag = 1, .intra_period = 1u << 30, .intra_idr_period = 1u << 30,
        .ip_period = 1, .bits_per_second = bps, .pic_width_in_luma_samples = (uint16_t)e->cw, .pic_height_in_luma_samples = (uint16_t)e->ch,
        .log2_min_luma_coding_block_size_minus3 = (uint8_t)(e->min_cb_log2 - 3), .log2_diff_max_min_luma_coding_block_size = (uint8_t)(e->ctb_log2 - e->min_cb_log2),
        .log2_min_transform_block_size_minus2 = e->block.bits.log2_min_luma_transform_block_size_minus2,
        .log2_diff_max_min_transform_block_size = e->block.bits.log2_max_luma_transform_block_size_minus2 - e->block.bits.log2_min_luma_transform_block_size_minus2,
        .max_transform_hierarchy_depth_inter = (uint8_t)e->tb_depth, .max_transform_hierarchy_depth_intra = (uint8_t)e->tb_depth};
    q.seq_fields.bits.chroma_format_idc = 1;
    q.seq_fields.bits.amp_enabled_flag = e->feat.bits.amp != 0;
    q.seq_fields.bits.sample_adaptive_offset_enabled_flag = e->feat.bits.sao != 0;
    q.seq_fields.bits.sps_temporal_mvp_enabled_flag = e->feat.bits.temporal_mvp != 0;
    q.seq_fields.bits.strong_intra_smoothing_enabled_flag = e->feat.bits.strong_intra_smoothing != 0;
    q.seq_fields.bits.low_delay_seq = 1;
    if (key) ids[n++] = buffer(e, VAEncSequenceParameterBufferType, sizeof q, &q);

    VAEncMiscParameterRateControl rc = {.bits_per_second = bps, .target_percentage = 100, .window_size = 100, .initial_qp = 28, .min_qp = 16, .max_qp = 48};
    rc.rc_flags.bits.disable_frame_skip = 1, rc.rc_flags.bits.disable_bit_stuffing = 1;
    ids[n++] = misc(e, VAEncMiscParameterTypeRateControl, &rc, sizeof rc);
    VAEncMiscParameterFrameRate fr = {.framerate = fps};
    ids[n++] = misc(e, VAEncMiscParameterTypeFrameRate, &fr, sizeof fr);
    // About three frames of buffer: a scene change may cost more, but not a visible stall.
    VAEncMiscParameterHRD hrd = {.buffer_size = bps / 20, .initial_buffer_fullness = bps / 40};
    ids[n++] = misc(e, VAEncMiscParameterTypeHRD, &hrd, sizeof hrd);

    VAEncPictureParameterBufferHEVC p = {.decoded_curr_pic = cur, .coded_buf = e->coded, .collocated_ref_pic_index = 0xff, .pic_init_qp = 26,
        .diff_cu_qp_delta_depth = e->feat.bits.cu_qp_delta ? (uint8_t)(e->ctb_log2 - e->min_cb_log2) : 0, .nal_unit_type = key ? 19 : 1};
    for (int i = 0; i < 15; i++) p.reference_frames[i] = none;
    if (!key) p.reference_frames[0] = ref;
    p.pic_fields.bits.idr_pic_flag = key;
    p.pic_fields.bits.coding_type = key ? 1 : 2;
    p.pic_fields.bits.reference_pic_flag = 1;
    p.pic_fields.bits.sign_data_hiding_enabled_flag = e->feat.bits.sign_data_hiding != 0;
    p.pic_fields.bits.transform_skip_enabled_flag = e->feat.bits.transform_skip != 0;
    p.pic_fields.bits.cu_qp_delta_enabled_flag = e->feat.bits.cu_qp_delta != 0;
    p.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag = 1;
    ids[n++] = buffer(e, VAEncPictureParameterBufferType, sizeof p, &p);

    uint8_t raw[1024];
    if (key) {
        Bits v = {{0}, 0}, q2 = {{0}, 0}, pp = {{0}, 0};
        vps(&v), sps(e, &q2), pps(e, &pp);
        n = packed(e, ids, n, VAEncPackedHeaderSequence, raw, escape(raw, escape(raw, escape(raw, 0, &v), &q2), &pp));
    }
    Bits sh = {{0}, 0};
    slice(e, &sh, key);
    n = packed(e, ids, n, VAEncPackedHeaderSlice, raw, escape(raw, 0, &sh));

    uint32_t ctb = 1u << e->ctb_log2;
    VAEncSliceParameterBufferHEVC s = {.num_ctu_in_slice = ((e->cw + ctb - 1) / ctb) * ((e->ch + ctb - 1) / ctb), .slice_type = key ? 2 : 1, .max_num_merge_cand = 5};
    for (int i = 0; i < 15; i++) s.ref_pic_list0[i] = s.ref_pic_list1[i] = none;
    if (!key) s.ref_pic_list0[0] = ref;
    s.slice_fields.bits.last_slice_of_pic_flag = 1;
    s.slice_fields.bits.slice_sao_luma_flag = s.slice_fields.bits.slice_sao_chroma_flag = e->feat.bits.sao != 0;
    s.slice_fields.bits.slice_loop_filter_across_slices_enabled_flag = 1;
    s.slice_fields.bits.collocated_from_l0_flag = 1;
    ids[n++] = buffer(e, VAEncSliceParameterBufferType, sizeof s, &s);

    bool ok = true;
    for (uint32_t i = 0; i < n; i++) ok &= ids[i] != VA_INVALID_ID;
    ok = ok && p_vaBeginPicture(e->dpy, e->ctx, e->input[e->in]) == VA_STATUS_SUCCESS;
    if (ok) {
        ok = p_vaRenderPicture(e->dpy, e->ctx, ids, (int)n) == VA_STATUS_SUCCESS;
        ok &= p_vaEndPicture(e->dpy, e->ctx) == VA_STATUS_SUCCESS;
    }
    for (uint32_t i = 0; i < n; i++)
        if (ids[i] != VA_INVALID_ID) p_vaDestroyBuffer(e->dpy, ids[i]);
    VACodedBufferSegment *seg;
    if (!ok || p_vaSyncSurface(e->dpy, e->input[e->in]) != VA_STATUS_SUCCESS || p_vaMapBuffer(e->dpy, e->coded, (void **)&seg) != VA_STATUS_SUCCESS) return false;
    e->mapped = true;
    e->count++;
    *data = seg->buf, *len = seg->size;
    if (!seg->next) return seg->size > 0;
    size_t all = 0;
    for (VACodedBufferSegment *i = seg; i; i = i->next) all += i->size;
    if (all > e->joined_len) {
        free(e->joined);
        if (!(e->joined = malloc(e->joined_len = all * 2))) return e->joined_len = 0, false;
    }
    size_t at = 0;
    for (VACodedBufferSegment *i = seg; i; at += i->size, i = i->next) memcpy(e->joined + at, i->buf, i->size);
    *data = e->joined, *len = all;
    return true;
}
