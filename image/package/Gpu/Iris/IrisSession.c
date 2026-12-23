/* SPDX-License-Identifier: GPL-2.0-only */
/* From UniXNU QcomIris d037ff9, changed for Pong by notes/next/iris/tools/vendor.py. */
#include "QcomIrisSession.h"

#define EINVAL_ 22
#define ETIMEDOUT_ 60
#define ENOMEM_ 12
#define ENOSPC_ 28
#define ALIGN_UP(x, a) (((x) + (a) - 1) / (a) * (a))
#define HW_RESPONSE_TIMEOUT_MS 1000
#define BIT_DEPTH_8 ((8u << 16) | 8u)
#define BIT_DEPTH_10 ((10u << 16) | 10u)
#define UNSPECIFIED_COLOR_FORMAT 5

/* ---- capability table (iris_hfi_gen2.c inst_fw_cap_sm8550_dec) and its setters (iris_ctrls.c) ---- */
enum setter {SetNone = 0, SetU32Enum, SetU32, SetStage, SetPipe};
struct cap_def {uint8_t id; int64_t min, max, value; uint32_t hfi_id, flags; uint8_t setter;};
#define OUT QcomIrisCapOutputPort
#define IN QcomIrisCapInputPort
#define MENU QcomIrisCapMenu
/* Not in the pinned iris header. The firmware's decoder dispatches set-property by (id - 0x03000100) through a 148-entry table
 * whose entry 0x5b is the handler that logs "HFI_PROP_DECODE_ORDER_OUTPUT: %d" (vpu30_4v), a u32 on the bitstream port. */
#ifndef HFI_PROP_DECODE_ORDER_OUTPUT
#define HFI_PROP_DECODE_ORDER_OUTPUT 0x0300015b
#endif
static const struct cap_def dec_caps[] = {
    {QcomIrisCapProfileH264, 0, 17, 4, HFI_PROP_PROFILE, OUT | MENU, SetU32Enum},
    {QcomIrisCapProfileHevc, 0, 2, 0, HFI_PROP_PROFILE, OUT | MENU, SetU32Enum},
    {QcomIrisCapProfileVp9, 0, 2, 0, HFI_PROP_PROFILE, OUT | MENU, SetU32Enum},
    {QcomIrisCapLevelH264, 0, 19, 18, HFI_PROP_LEVEL, OUT | MENU, SetU32Enum},
    {QcomIrisCapLevelHevc, 0, 12, 11, HFI_PROP_LEVEL, OUT | MENU, SetU32Enum},
    {QcomIrisCapLevelVp9, 0, 11, 11, HFI_PROP_LEVEL, OUT | MENU, SetU32Enum},
    {QcomIrisCapTier, 0, 1, 1, HFI_PROP_TIER, OUT | MENU, SetU32Enum},
    {QcomIrisCapInputBufHostMaxCount, 64, 256, 64, HFI_PROP_BUFFER_HOST_MAX_COUNT, IN, SetU32},
    {QcomIrisCapStage, 1, 2, 2, HFI_PROP_STAGE, 0, SetStage},
    {QcomIrisCapPipe, 0, 0, 0, HFI_PROP_PIPE, 0, SetPipe},
    {QcomIrisCapPoc, 0, 2, 1, HFI_PROP_PIC_ORDER_CNT_TYPE, 0, SetNone},
    {QcomIrisCapCodedFrames, 0, 0, 0, HFI_PROP_CODED_FRAMES, 0, SetNone},
    {QcomIrisCapBitDepth, BIT_DEPTH_8, BIT_DEPTH_10, BIT_DEPTH_8, HFI_PROP_LUMA_CHROMA_BIT_DEPTH, 0, SetNone},
    {QcomIrisCapRapFrame, 0, 1, 1, HFI_PROP_DEC_START_FROM_RAP_FRAME, IN, SetU32},
    /* 1: every picture out as soon as it is decoded (decode order) instead of held back for display order. */
    {QcomIrisCapOutputOrder, 0, 1, 0, HFI_PROP_DECODE_ORDER_OUTPUT, IN, SetU32},
};
#undef OUT
#undef IN
#undef MENU

/* ---- commands ---- */
static int send_packet(struct qcom_iris_session *s, uint32_t session_id, uint32_t type, uint32_t flags, uint32_t port,
                       uint32_t payload_type, const void *payload, uint32_t payload_size)
{
    struct qcom_iris_hfi_writer w;
    qcom_iris_hfi_begin(&w, s->packet, sizeof s->packet, session_id, (*s->header_id)++);
    qcom_iris_hfi_add(&w, type, flags, payload_type, port, (*s->packet_id)++, payload, payload_size);
    if (!w.ok) return -EINVAL_;
    return s->ops->send(s->ops->context, s->packet, qcom_iris_hfi_size(&w));
}
/* iris_hfi_gen2_packet_session_command / _property */
static int command(struct qcom_iris_session *s, uint32_t type, uint32_t flags, uint32_t port, uint32_t payload_type,
                   const void *payload, uint32_t size)
{
    return send_packet(s, s->session_id, type, flags, port, payload_type, payload, size);
}
static int property(struct qcom_iris_session *s, uint32_t type, uint32_t port, uint32_t payload_type, const void *payload, uint32_t size)
{
    return send_packet(s, s->session_id, type, HFI_HOST_FLAGS_NONE, port, payload_type, payload, size);
}
static int property_u32(struct qcom_iris_session *s, uint32_t type, uint32_t port, uint32_t payload_type, uint32_t value)
{
    return property(s, type, port, payload_type, &value, 4);
}

/* iris_hfi_gen2_get_port */
static uint32_t port_of(bool input) {return input ? HFI_PORT_BITSTREAM : HFI_PORT_RAW;}
/* iris_get_port_info */
static uint32_t cap_port(const struct qcom_iris_session *s, enum qcom_iris_cap id)
{
    const uint32_t f = s->caps[id].flags;
    if (f & QcomIrisCapInputPort) return port_of(true);
    if (f & QcomIrisCapOutputPort) return port_of(false);
    return HFI_PORT_NONE;
}
static uint32_t cap_value(const struct qcom_iris_session *s, enum qcom_iris_cap id) {return (uint32_t)s->caps[id].value;}
static bool client_set(const struct qcom_iris_session *s, enum qcom_iris_cap id) {return (s->caps[id].flags & QcomIrisCapClientSet) != 0;}
static bool output_streaming(const struct qcom_iris_session *s) {return s->state == QcomIrisOutputStreaming || s->state == QcomIrisStreaming;}
static bool input_streaming(const struct qcom_iris_session *s) {return s->state == QcomIrisInputStreaming || s->state == QcomIrisStreaming;}

static bool res_is_less_than(uint32_t w, uint32_t h, uint32_t rw, uint32_t rh)
{
    const uint32_t mbs = ((h + 15) / 16) * ((w + 15) / 16), ref = ((rh + 15) / 16) * ((rw + 15) / 16), side = rw > rh ? rw : rh;
    return mbs < ref && w < side && h < side;
}

static int apply_setter(struct qcom_iris_session *s, enum qcom_iris_cap id)
{
    const struct qcom_iris_cap_value *c = &s->caps[id];
    const uint32_t port = cap_port(s, id);
    switch (c->setter) {
    case SetU32Enum: return property_u32(s, c->hfi_id, port, HFI_PAYLOAD_U32_ENUM, cap_value(s, id));
    case SetU32: return property_u32(s, c->hfi_id, port, HFI_PAYLOAD_U32, cap_value(s, id));
    case SetStage: {
        uint32_t mode = 2;
        if (res_is_less_than(s->src_width, s->src_height, 1280, 720)) mode = 1;
        s->caps[id].value = mode;
        return property_u32(s, c->hfi_id, port, HFI_PAYLOAD_U32, mode);
    }
    case SetPipe: return property_u32(s, c->hfi_id, port, HFI_PAYLOAD_U32, cap_value(s, QcomIrisCapPipe));
    default: return 0;
    }
}
/* the loop of iris_set_properties after the config params: every capability with a setter, errors ignored as there */
static void apply_caps(struct qcom_iris_session *s)
{
    for (unsigned id = 1; id < QcomIrisCapMax; ++id) {
        /* The output order is the firmware's own unless the client asked: nothing is sent for a session that did not. */
        if (id == QcomIrisCapOutputOrder && !client_set(s, QcomIrisCapOutputOrder)) continue;
        if (s->caps[id].valid && s->caps[id].setter) (void)apply_setter(s, (enum qcom_iris_cap)id);
    }
}

void qcom_iris_session_init(struct qcom_iris_session *s, const struct qcom_iris_session_ops *ops, uint32_t *header_id,
                            uint32_t *packet_id, uint32_t session_id, enum qcom_iris_codec codec, uint32_t num_vpp_pipe)
{
    __builtin_memset(s, 0, sizeof *s);
    s->ops = ops;
    s->header_id = header_id;
    s->packet_id = packet_id;
    s->session_id = session_id;
    s->codec = codec;
    s->num_vpp_pipe = num_vpp_pipe;
    s->state = QcomIrisDeinit;
    const struct cap_def *defs = dec_caps;
    for (unsigned i = 0; i < sizeof dec_caps / sizeof dec_caps[0]; ++i) {
        struct qcom_iris_cap_value *c = &s->caps[defs[i].id];
        c->min = defs[i].min; c->max = defs[i].max; c->value = defs[i].value;
        c->hfi_id = defs[i].hfi_id; c->flags = defs[i].flags; c->setter = defs[i].setter; c->valid = 1;
    }
    s->caps[QcomIrisCapPipe].min = s->caps[QcomIrisCapPipe].max = s->caps[QcomIrisCapPipe].value = num_vpp_pipe;
    /* iris_vdec_inst_init defaults: 1280x720 */
    s->src_width = s->dst_width = 1280;
    s->src_height = s->dst_height = 720;
    s->output_min_count = 4;
}

/* ---- internal buffers (iris_buffer.c) ---- */
static struct qcom_iris_buffer_query query(const struct qcom_iris_session *s)
{
    struct qcom_iris_buffer_query q = {0};
    q.codec = s->codec;
    q.src_width = s->src_width; q.src_height = s->src_height;
    q.dst_width = s->dst_width; q.dst_height = s->dst_height;
    q.crop_width = s->crop_width; q.crop_height = s->crop_height;
    q.fw_min_count = s->fw_min_count;
    q.output_min_count = s->output_min_count;
    q.num_vpp_pipe = s->num_vpp_pipe;
    q.ten_bit = s->caps[QcomIrisCapBitDepth].value == BIT_DEPTH_10;
    q.max_mbpf = 138240;
    q.stage = cap_value(s, QcomIrisCapStage);
    return q;
}

/* iris_hfi_gen2_get_port_from_buf_type */
static uint32_t buffer_port(uint32_t type)
{
    switch (type) {
    case QcomIrisBufInput: case QcomIrisBufBin: case QcomIrisBufComv: case QcomIrisBufNonComv: case QcomIrisBufLine: return HFI_PORT_BITSTREAM;
    case QcomIrisBufOutput: case QcomIrisBufDpb: return HFI_PORT_RAW;
    default: return HFI_PORT_NONE;
    }
}
/* iris_hfi_gen2_buf_type_from_driver */
static uint32_t hfi_buffer_type(uint32_t type)
{
    switch (type) {
    case QcomIrisBufInput: return HFI_BUFFER_BITSTREAM;
    case QcomIrisBufOutput: return HFI_BUFFER_RAW;
    case QcomIrisBufBin: return HFI_BUFFER_BIN;
    case QcomIrisBufComv: return HFI_BUFFER_COMV;
    case QcomIrisBufNonComv: return HFI_BUFFER_NON_COMV;
    case QcomIrisBufLine: return HFI_BUFFER_LINE;
    case QcomIrisBufDpb: return HFI_BUFFER_DPB;
    case QcomIrisBufPersist: return HFI_BUFFER_PERSIST;
    default: return 0;
    }
}
static uint32_t driver_buffer_type(uint32_t hfi)
{
    switch (hfi) {
    case HFI_BUFFER_BITSTREAM: return QcomIrisBufInput;
    case HFI_BUFFER_RAW: return QcomIrisBufOutput;
    case HFI_BUFFER_BIN: return QcomIrisBufBin;
    case HFI_BUFFER_COMV: return QcomIrisBufComv;
    case HFI_BUFFER_NON_COMV: return QcomIrisBufNonComv;
    case HFI_BUFFER_LINE: return QcomIrisBufLine;
    case HFI_BUFFER_DPB: return QcomIrisBufDpb;
    case HFI_BUFFER_PERSIST: return QcomIrisBufPersist;
    default: return 0;
    }
}

/* iris_hfi_gen2_session_queue_buffer / _release_buffer */
static int queue_buffer(struct qcom_iris_session *s, uint32_t type, uint32_t index, uint64_t addr, uint32_t size, uint32_t data_offset,
                        uint32_t data_size, uint64_t timestamp, uint32_t flags, bool release)
{
    struct qcom_iris_hfi_buffer b = {0};
    b.type = hfi_buffer_type(type);
    b.index = index;
    b.base_address = addr;
    b.buffer_size = type == QcomIrisBufInput ? ALIGN_UP(size, 256u) : size;
    b.data_offset = data_offset;
    b.data_size = data_size;
    b.flags = flags | HFI_BUF_HOST_FLAGS_CB_NON_SECURE | (release ? HFI_BUF_HOST_FLAG_RELEASE : 0);
    b.timestamp = timestamp;
    if (type == QcomIrisBufComv && !release) {
        /* iris_hfi_gen2_set_num_comv */
        const uint32_t comv = s->fw_min_count ? s->fw_min_count : s->output_min_count;
        const int r = property_u32(s, HFI_PROP_COMV_BUFFER_COUNT, HFI_PORT_BITSTREAM, HFI_PAYLOAD_U32, comv);
        if (r) return r;
    }
    return command(s, HFI_CMD_BUFFER, release ? (HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED) : HFI_HOST_FLAGS_INTR_REQUIRED,
                   buffer_port(type), HFI_PAYLOAD_STRUCTURE, &b, sizeof b);
}

static int create_internal(struct qcom_iris_session *s, uint32_t type)
{
    const struct qcom_iris_buffer_query q = query(s);
    const uint32_t size = qcom_iris_buffer_size(&q, (enum qcom_iris_buffer)type), count = qcom_iris_buffer_count(&q, (enum qcom_iris_buffer)type);
    if (!size) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        struct qcom_iris_internal *b = NULL;
        for (unsigned k = 0; k < QcomIrisInternalMax && !b; ++k) if (!s->internal[k].type) b = &s->internal[k];
        if (!b) return -ENOSPC_;
        const int made = s->ops->allocate(s->ops->context, size, &b->device_addr, &b->handle);
        if (made) return made < 0 ? made : -ENOMEM_;   /* the platform's own reason where it gives one */
        b->type = type; b->index = i; b->size = size; b->queued = false; b->pending_release = false;
    }
    return 0;
}
static int queue_internal(struct qcom_iris_session *s, uint32_t type)
{
    for (unsigned k = 0; k < QcomIrisInternalMax; ++k) {
        struct qcom_iris_internal *b = &s->internal[k];
        if (b->type != type || b->queued || b->pending_release) continue;
        if (type == QcomIrisBufDpb && s->state != QcomIrisStreaming) continue;   /* deferred until both sides stream */
        const int r = queue_buffer(s, type, b->index, b->device_addr, b->size, 0, 0, 0, 0, false);
        if (r) return r;
        b->queued = true;
    }
    return 0;
}
static void destroy_internal(struct qcom_iris_session *s, struct qcom_iris_internal *b)
{
    if (b->handle) s->ops->release(s->ops->context, b->handle);
    __builtin_memset(b, 0, sizeof *b);
}
/* iris_release_internal_buffers: queued ones asked back; the firmware's release-done destroys them. */
static int release_internal(struct qcom_iris_session *s, uint32_t type)
{
    for (unsigned k = 0; k < QcomIrisInternalMax; ++k) {
        struct qcom_iris_internal *b = &s->internal[k];
        if (b->type != type || b->pending_release || !b->queued) continue;
        b->pending_release = true;
        const int r = queue_buffer(s, type, b->index, b->device_addr, b->size, 0, 0, 0, 0, true);
        if (r) {b->pending_release = false; return r;}
    }
    return 0;
}
/* iris_destroy_dequeued_internal_buffers */
static void destroy_unqueued(struct qcom_iris_session *s, const uint32_t *types, unsigned n)
{
    for (unsigned k = 0; k < QcomIrisInternalMax; ++k)
        for (unsigned t = 0; t < n; ++t)
            if (s->internal[k].type == types[t] && !s->internal[k].queued) destroy_internal(s, &s->internal[k]);
}

/* sm8450_dec_ip_int_buf_tbl, sm8550_dec_op_int_buf_tbl */
static const uint32_t dec_input_internal[] = {QcomIrisBufBin, QcomIrisBufComv, QcomIrisBufNonComv, QcomIrisBufLine};
static const uint32_t dec_output_internal[] = {QcomIrisBufDpb};
#define COUNT(a) (sizeof (a) / sizeof (a)[0])

static int create_and_queue(struct qcom_iris_session *s, const uint32_t *types, unsigned n)
{
    destroy_unqueued(s, types, n);
    for (unsigned t = 0; t < n; ++t) {const int r = create_internal(s, types[t]); if (r) return r;}
    for (unsigned t = 0; t < n; ++t) {const int r = queue_internal(s, types[t]); if (r) return r;}
    return 0;
}
/* iris_alloc_and_queue_input_int_bufs: at the stream's size, then stage and pipe */
static int renew_input_internal(struct qcom_iris_session *s)
{
    int r = 0;
    destroy_unqueued(s, dec_input_internal, COUNT(dec_input_internal));
    for (unsigned t = 0; t < COUNT(dec_input_internal) && !r; ++t) r = release_internal(s, dec_input_internal[t]);
    for (unsigned t = 0; t < COUNT(dec_input_internal) && !r; ++t) r = create_internal(s, dec_input_internal[t]);
    for (unsigned t = 0; t < COUNT(dec_input_internal) && !r; ++t) r = queue_internal(s, dec_input_internal[t]);
    if (!r) r = apply_setter(s, QcomIrisCapStage);
    if (!r) r = apply_setter(s, QcomIrisCapPipe);
    return r;
}
/* iris_vdec_input_int_bufs_queued: this firmware answers a second set for the same size with an error (0x4000003) */
static bool input_internal_queued(const struct qcom_iris_session *s)
{
    const struct qcom_iris_buffer_query q = query(s);
    for (unsigned t = 0; t < COUNT(dec_input_internal); ++t) {
        const enum qcom_iris_buffer type = (enum qcom_iris_buffer)dec_input_internal[t];
        bool found = !qcom_iris_buffer_size(&q, type) || !qcom_iris_buffer_count(&q, type);   /* VP9 has not every one */
        for (unsigned k = 0; k < QcomIrisInternalMax && !found; ++k) {
            const struct qcom_iris_internal *b = &s->internal[k];
            found = b->type == dec_input_internal[t] && b->queued && !b->pending_release;
        }
        if (!found) return false;
    }
    return true;
}
/* iris_alloc_and_queue_persist_bufs */
static int persist(struct qcom_iris_session *s)
{
    for (unsigned k = 0; k < QcomIrisInternalMax; ++k) if (s->internal[k].type == QcomIrisBufPersist) return 0;
    const int r = create_internal(s, QcomIrisBufPersist);
    return r ? r : queue_internal(s, QcomIrisBufPersist);
}

/* ---- config params (iris_hfi_gen2_session_set_config_params) ---- */
static uint32_t codec_align(const struct qcom_iris_session *s) {return s->codec == QcomIrisCodecH264 ? 16 : 32;}
static uint32_t color_info(const struct qcom_iris_session *s)
{
    uint32_t primaries = HFI_PRIMARIES_RESERVED, transfer = HFI_TRANSFER_RESERVED, matrix = HFI_MATRIX_COEFF_RESERVED;
    uint32_t described = 0, signal = 0, full = 0;
    if (s->color_described) {
        described = 1; signal = 1;
        primaries = s->color_primaries; transfer = s->transfer; matrix = s->matrix;
        full = s->full_range;
    }
    return (matrix & 0xff) | ((transfer << 8) & 0xff00) | ((primaries << 16) & 0xff0000) | ((described << 24) & 0x1000000) |
           ((full << 25) & 0x2000000) | ((UNSPECIFIED_COLOR_FORMAT << 26) & 0x1c000000) | ((signal << 29) & 0x20000000);
}
static int config_param(struct qcom_iris_session *s, uint32_t type, bool input)
{
    const uint32_t port = port_of(input);
    switch (type) {
    case HFI_PROP_BITSTREAM_RESOLUTION: {
        /* As it is, not rounded up again (iris_hfi_get_aligned_resolution): the work memory is made for this size, and the firmware
         * checks it against what is told here. Before the first picture set_format has rounded it; afterwards it is the firmware's
         * own, 2160 lines for 4K HEVC. Told 2176 at the start after a drain, it refused the BIN buffer (0x4000005). The vendor's
         * driver does the same (msm_vdec_set_bitstream_resolution). */
        const uint32_t r = s->src_width << 16 | s->src_height;
        s->src_subcr.bitstream_resolution = r;
        return property_u32(s, type, port, HFI_PAYLOAD_U32, r);
    }
    case HFI_PROP_CROP_OFFSETS: {
        const uint32_t left = s->crop_left, top = s->crop_top;
        const uint32_t right = (input ? s->src_width : s->dst_width) - s->crop_width, bottom = (input ? s->src_height : s->dst_height) - s->crop_height;
        uint32_t payload[2] = {left << 16 | top, right << 16 | bottom};
        s->src_subcr.crop_offsets[0] = payload[0];
        s->src_subcr.crop_offsets[1] = payload[1];
        return property(s, type, port, HFI_PAYLOAD_64_PACKED, payload, 8);
    }
    case HFI_PROP_CODED_FRAMES: s->src_subcr.coded_frames = HFI_BITMASK_FRAME_MBS_ONLY_FLAG;
        return property_u32(s, type, port, HFI_PAYLOAD_U32, HFI_BITMASK_FRAME_MBS_ONLY_FLAG);
    case HFI_PROP_LUMA_CHROMA_BIT_DEPTH:
        s->src_subcr.bit_depth = cap_value(s, QcomIrisCapBitDepth);
        return property_u32(s, type, port, HFI_PAYLOAD_U32, s->src_subcr.bit_depth);
    case HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT: s->src_subcr.fw_min_count = s->output_min_count;
        return property_u32(s, type, port, HFI_PAYLOAD_U32, s->output_min_count);
    case HFI_PROP_PIC_ORDER_CNT_TYPE: s->src_subcr.pic_order_cnt = 0;
        return property_u32(s, type, port, HFI_PAYLOAD_U32, 0);
    case HFI_PROP_SIGNAL_COLOR_INFO: s->src_subcr.color_info = color_info(s);
        return property_u32(s, type, port, HFI_PAYLOAD_32_PACKED, s->src_subcr.color_info);
    case HFI_PROP_PROFILE: case HFI_PROP_LEVEL: {
        enum qcom_iris_cap id;
        const bool profile = type == HFI_PROP_PROFILE;
        switch (s->codec) {
        case QcomIrisCodecHevc: id = profile ? QcomIrisCapProfileHevc : QcomIrisCapLevelHevc; break;
        case QcomIrisCodecVp9: id = profile ? QcomIrisCapProfileVp9 : QcomIrisCapLevelVp9; break;
        default: id = profile ? QcomIrisCapProfileH264 : QcomIrisCapLevelH264; break;
        }
        if (profile) s->src_subcr.profile = cap_value(s, id); else s->src_subcr.level = cap_value(s, id);
        /* iris_hfi_gen2_set_profile / _set_level: the port of the OUTPUT (input) queue */
        return property_u32(s, type, port_of(true), HFI_PAYLOAD_U32_ENUM, cap_value(s, id));
    }
    case HFI_PROP_TIER: {
        s->src_subcr.tier = cap_value(s, QcomIrisCapTier);
        return property_u32(s, type, port_of(true), HFI_PAYLOAD_U32_ENUM, s->src_subcr.tier);
    }
    case HFI_PROP_OPB_ENABLE: return property_u32(s, type, port, HFI_PAYLOAD_U32, 1);   /* NV12 output: split mode */
    case HFI_PROP_COLOR_FORMAT:   /* iris_hfi_gen2_set_colorformat: NV12, or P010 for a 10-bit stream (linear, as NV12) */
        return property_u32(s, type, port, HFI_PAYLOAD_U32_ENUM,
                            s->caps[QcomIrisCapBitDepth].value == BIT_DEPTH_10 ? HFI_COLOR_FMT_P010 : HFI_COLOR_FMT_NV12);
    case HFI_PROP_LINEAR_STRIDE_SCANLINE: {
        const uint32_t stride = s->dst_width, scanline = s->dst_height;
        uint32_t payload[2] = {stride << 16 | scanline, stride << 16 | scanline / 2};
        return property(s, type, port, HFI_PAYLOAD_64_PACKED, payload, 8);
    }
    default: return 0;
    }
}
/* sm8550 config parameter lists (iris_hfi_gen2.c) */
static const uint32_t dec_in_default[] = {HFI_PROP_BITSTREAM_RESOLUTION, HFI_PROP_CROP_OFFSETS, HFI_PROP_LUMA_CHROMA_BIT_DEPTH,
    HFI_PROP_CODED_FRAMES, HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT, HFI_PROP_PIC_ORDER_CNT_TYPE, HFI_PROP_PROFILE, HFI_PROP_LEVEL,
    HFI_PROP_SIGNAL_COLOR_INFO};
static const uint32_t dec_in_hevc[] = {HFI_PROP_BITSTREAM_RESOLUTION, HFI_PROP_CROP_OFFSETS, HFI_PROP_LUMA_CHROMA_BIT_DEPTH,
    HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT, HFI_PROP_PROFILE, HFI_PROP_LEVEL, HFI_PROP_TIER, HFI_PROP_SIGNAL_COLOR_INFO};
static const uint32_t dec_in_vp9[] = {HFI_PROP_BITSTREAM_RESOLUTION, HFI_PROP_CROP_OFFSETS, HFI_PROP_LUMA_CHROMA_BIT_DEPTH,
    HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT, HFI_PROP_PROFILE, HFI_PROP_LEVEL};
static const uint32_t dec_out[] = {HFI_PROP_OPB_ENABLE, HFI_PROP_COLOR_FORMAT, HFI_PROP_LINEAR_STRIDE_SCANLINE};
static const uint32_t dec_sub_in[] = {HFI_PROP_NO_OUTPUT};
static const uint32_t dec_sub_out_avc[] = {HFI_PROP_PICTURE_TYPE, HFI_PROP_CABAC_SESSION};
static const uint32_t dec_sub_out_other[] = {HFI_PROP_PICTURE_TYPE};

static void input_params(const struct qcom_iris_session *s, const uint32_t **list, unsigned *n)
{
    switch (s->codec) {
    case QcomIrisCodecHevc: *list = dec_in_hevc; *n = COUNT(dec_in_hevc); break;
    case QcomIrisCodecVp9: *list = dec_in_vp9; *n = COUNT(dec_in_vp9); break;
    default: *list = dec_in_default; *n = COUNT(dec_in_default); break;
    }
}
static int config_params(struct qcom_iris_session *s, bool input)
{
    const uint32_t *list;
    unsigned n;
    if (input) input_params(s, &list, &n);
    else {list = dec_out; n = COUNT(dec_out);}
    for (unsigned i = 0; i < n; ++i) {const int r = config_param(s, list[i], input); if (r) return r;}
    return 0;
}
/* iris_set_properties */
static int set_properties(struct qcom_iris_session *s, bool input)
{
    const int r = config_params(s, input);
    if (r) return r;
    apply_caps(s);
    return 0;
}

/* iris_hfi_gen2_subscribe_change_param */
static int subscribe_change_param(struct qcom_iris_session *s, bool input)
{
    if ((input && s->ipsc_properties_set) || (!input && s->opsc_properties_set)) return 0;
    const uint32_t *list;
    unsigned n;
    input_params(s, &list, &n);
    uint32_t payload[32] = {HFI_MODE_PORT_SETTINGS_CHANGE};
    for (unsigned i = 0; i < n; ++i) payload[i + 1] = list[i];
    int r = command(s, HFI_CMD_SUBSCRIBE_MODE, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED, port_of(input),
                    HFI_PAYLOAD_U32_ARRAY, payload, (n + 1) * 4);
    if (r) return r;
    if (input) {s->ipsc_properties_set = true; return 0;}
    s->dst_subcr = s->src_subcr;
    const struct qcom_iris_subscription *p = &s->dst_subcr;
    const uint32_t raw = port_of(false);
    for (unsigned i = 0; i < n; ++i) {
        uint32_t v[2] = {0, 0}, size = 4;
        switch (list[i]) {
        case HFI_PROP_BITSTREAM_RESOLUTION: v[0] = p->bitstream_resolution; break;
        case HFI_PROP_CROP_OFFSETS: v[0] = p->crop_offsets[0]; v[1] = p->crop_offsets[1]; size = 8; break;
        case HFI_PROP_CODED_FRAMES: v[0] = p->coded_frames; break;
        case HFI_PROP_LUMA_CHROMA_BIT_DEPTH: v[0] = p->bit_depth; break;
        case HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT: v[0] = p->fw_min_count; break;
        case HFI_PROP_PIC_ORDER_CNT_TYPE: v[0] = p->pic_order_cnt; break;
        case HFI_PROP_SIGNAL_COLOR_INFO: v[0] = p->color_info; break;
        case HFI_PROP_PROFILE: v[0] = p->profile; break;
        case HFI_PROP_LEVEL: v[0] = p->level; break;
        case HFI_PROP_TIER: v[0] = p->tier; break;
        default: continue;
        }
        r = property(s, list[i], raw, size == 8 ? HFI_PAYLOAD_64_PACKED : HFI_PAYLOAD_U32, v, size);
        if (r) return r;
    }
    s->opsc_properties_set = true;
    return 0;
}
/* iris_hfi_gen2_subscribe_property */
static int subscribe_property(struct qcom_iris_session *s, bool input)
{
    const uint32_t *list;
    unsigned n;
    if (input) {list = dec_sub_in; n = COUNT(dec_sub_in);}
    else if (s->codec == QcomIrisCodecH264) {list = dec_sub_out_avc; n = COUNT(dec_sub_out_avc);}
    else {list = dec_sub_out_other; n = COUNT(dec_sub_out_other);}
    uint32_t payload[8] = {HFI_MODE_PROPERTY};
    for (unsigned i = 0; i < n; ++i) payload[i + 1] = list[i];
    return command(s, HFI_CMD_SUBSCRIBE_MODE, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED, port_of(input),
                   HFI_PAYLOAD_U32_ARRAY, payload, (n + 1) * 4);
}
/* iris_hfi_gen2_session_start */
static int session_start(struct qcom_iris_session *s, bool input)
{
    int r = subscribe_change_param(s, input);
    if (!r) r = subscribe_property(s, input);
    if (!r) r = command(s, HFI_CMD_START, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED, port_of(input), HFI_PAYLOAD_NONE,
                        NULL, 0);
    return r;
}
/* iris_hfi_gen2_session_resume_drc and _drain: this firmware takes RESUME without a payload (resume_without_payload), for both */
static int resume(struct qcom_iris_session *s, bool input)
{
    return command(s, HFI_CMD_RESUME, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED, port_of(input), HFI_PAYLOAD_NONE, NULL, 0);
}
static bool change_sub_state(struct qcom_iris_session *s, uint32_t clear, uint32_t set)
{
    if (s->state == QcomIrisError) return true;
    s->sub_state = (s->sub_state | set) & ~clear;
    return true;
}
/* iris_inst_state_change_streamon / _streamoff */
static void streamon(struct qcom_iris_session *s, bool input)
{
    if (input) s->state = s->state == QcomIrisInit ? QcomIrisInputStreaming : s->state == QcomIrisOutputStreaming ? QcomIrisStreaming : QcomIrisError;
    else s->state = s->state == QcomIrisInit ? QcomIrisOutputStreaming : s->state == QcomIrisInputStreaming ? QcomIrisStreaming : QcomIrisError;
}
static void streamoff(struct qcom_iris_session *s, bool input)
{
    if (input) s->state = s->state == QcomIrisInputStreaming ? QcomIrisInit : s->state == QcomIrisStreaming ? QcomIrisOutputStreaming : QcomIrisError;
    else s->state = s->state == QcomIrisOutputStreaming ? QcomIrisInit : s->state == QcomIrisStreaming ? QcomIrisInputStreaming : QcomIrisError;
}

int qcom_iris_session_open(struct qcom_iris_session *s)
{
    if (s->state != QcomIrisDeinit) return -EINVAL_;
    uint32_t codec;
    switch (s->codec) {
    case QcomIrisCodecH264: codec = HFI_CODEC_DECODE_AVC; break;
    case QcomIrisCodecHevc: codec = HFI_CODEC_DECODE_HEVC; break;
    case QcomIrisCodecVp9: codec = HFI_CODEC_DECODE_VP9; break;
    default: return -EINVAL_;
    }
    s->ipsc_properties_set = s->opsc_properties_set = false;
    int r = send_packet(s, 0, HFI_CMD_OPEN, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED, HFI_PORT_NONE, HFI_PAYLOAD_U32,
                        &s->session_id, 4);
    if (r) return r;
    r = property_u32(s, HFI_PROP_CODEC, HFI_PORT_NONE, HFI_PAYLOAD_U32_ENUM, codec);
    if (!r) r = property_u32(s, HFI_PROP_DEC_DEFAULT_HEADER, HFI_PORT_BITSTREAM, HFI_PAYLOAD_U32, 0);
    if (!r) s->state = QcomIrisInit;
    return r;
}

int qcom_iris_session_close(struct qcom_iris_session *s)
{
    int r = 0;
    if (s->state != QcomIrisDeinit) {
        s->responded = false;
        r = command(s, HFI_CMD_CLOSE, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_NON_DISCARDABLE,
                    HFI_PORT_NONE, HFI_PAYLOAD_NONE, NULL, 0);
        if (!r && !s->ops->wait(s->ops->context, s, HW_RESPONSE_TIMEOUT_MS)) r = -ETIMEDOUT_;
    }
    for (unsigned k = 0; k < QcomIrisInternalMax; ++k) if (s->internal[k].type) destroy_internal(s, &s->internal[k]);
    s->state = QcomIrisDeinit;
    return r;
}

int qcom_iris_decoder_set_format(struct qcom_iris_session *s, uint32_t w, uint32_t h)
{
    if (!w || !h || w > 8192 || h > 8192) return -EINVAL_;
    /* iris_vdec_s_fmt: the coded size is kept rounded up to the codec's block (32 for HEVC and VP9, 16 for H.264), the size the
     * firmware is told as the bitstream resolution. Its own internal buffer sizes follow that size: a 3840x2160 HEVC stream's
     * co-located motion vector buffer sized for 2160 lines was refused at the start command ("insufficient memory: calculated
     * 0x1fe0000, assigned 33178112", run121). */
    s->src_width = ALIGN_UP(w, codec_align(s)); s->src_height = ALIGN_UP(h, codec_align(s));
    s->crop_left = s->crop_top = 0; s->crop_width = w; s->crop_height = h;
    s->dst_width = ALIGN_UP(w, 128u); s->dst_height = ALIGN_UP(h, 32u);
    s->output_min_count = qcom_iris_buffer_count(&(struct qcom_iris_buffer_query){.codec = s->codec, .dst_width = s->dst_width,
        .dst_height = s->dst_height}, QcomIrisBufOutput);
    return 0;
}

/* iris_vdec_streamon_input + iris_process_streamon_input */
int qcom_iris_decoder_start_input(struct qcom_iris_session *s)
{
    if (s->state != QcomIrisInit) return -EINVAL_;   /* never while the raw port runs: this firmware then loses a picture buffer */
    s->quiet_psc = false;
    int r = set_properties(s, true);
    if (!r) r = persist(s);
    if (!r) {
        destroy_unqueued(s, dec_input_internal, COUNT(dec_input_internal));
        if (!input_internal_queued(s)) r = create_and_queue(s, dec_input_internal, COUNT(dec_input_internal));
    }
    if (!r) r = session_start(s, true);
    if (r) return r;
    uint32_t set = 0;
    if (s->sub_state & QcomIrisSubInputPause) change_sub_state(s, QcomIrisSubInputPause, 0);
    if ((s->sub_state & (QcomIrisSubDrc | QcomIrisSubDrain | QcomIrisSubFirstIpsc)) && !(s->sub_state & QcomIrisSubInputPause)) {
        r = command(s, HFI_CMD_PAUSE, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED, port_of(true), HFI_PAYLOAD_NONE, NULL, 0);
        if (r) return r;
        set = QcomIrisSubInputPause;
    }
    streamon(s, true);
    change_sub_state(s, 0, set);
    return s->state == QcomIrisError ? -EINVAL_ : 0;
}

/* iris_vdec_streamon_output + iris_process_streamon_output */
int qcom_iris_decoder_start_output(struct qcom_iris_session *s, uint32_t output_width, uint32_t output_height)
{
    if (s->state != QcomIrisInputStreaming && s->state != QcomIrisInit) return -EINVAL_;
    if (output_width) s->dst_width = output_width;
    if (output_height) s->dst_height = output_height;
    int r = config_params(s, false);
    if (r) return r;
    const bool first_ipsc = s->sub_state & QcomIrisSubFirstIpsc;
    const bool drain_active = (s->sub_state & QcomIrisSubDrain) && (s->sub_state & QcomIrisSubDrainLast);
    const bool drc_active = (s->sub_state & QcomIrisSubDrc) && (s->sub_state & QcomIrisSubDrcLast);
    destroy_unqueued(s, dec_output_internal, COUNT(dec_output_internal));
    if (drc_active) {
        r = release_internal(s, QcomIrisBufDpb);
        if (r) return r;
    }
    r = create_internal(s, QcomIrisBufDpb);
    if (r) return r;
    uint32_t clear = 0;
    if (drc_active) clear = QcomIrisSubDrc | QcomIrisSubDrcLast;
    else if (drain_active) clear = QcomIrisSubDrain | QcomIrisSubDrainLast;
    if ((first_ipsc || drc_active) && !s->input_resumed_early) {
        r = renew_input_internal(s);
        if (r) return r;
    }
    if (s->state == QcomIrisInputStreaming && (s->sub_state & QcomIrisSubInputPause)) {
        if (s->input_resumed_early) s->input_resumed_early = false;
        else {r = resume(s, true); if (r) return r;}
        clear |= QcomIrisSubInputPause;
    }
    if (s->sub_state & QcomIrisSubFirstIpsc) clear |= QcomIrisSubFirstIpsc;
    r = session_start(s, false);
    if (r) return r;
    if (s->sub_state & QcomIrisSubOutputPause) clear |= QcomIrisSubOutputPause;
    streamon(s, false);
    change_sub_state(s, clear, 0);
    if (s->state == QcomIrisStreaming) r = queue_internal(s, QcomIrisBufDpb);
    return r;
}

int qcom_iris_decoder_drain(struct qcom_iris_session *s)
{
    if (!input_streaming(s) || (s->sub_state & QcomIrisSubDrain)) return -EINVAL_;
    const int r = command(s, HFI_CMD_DRAIN, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_NON_DISCARDABLE,
                          port_of(true), HFI_PAYLOAD_NONE, NULL, 0);
    if (!r) change_sub_state(s, 0, QcomIrisSubDrain);
    return r;
}


/* iris_op_s_ctrl: the value kept as the client's; a dynamic one is sent at once while the session streams. */
int qcom_iris_session_set_cap(struct qcom_iris_session *s, enum qcom_iris_cap id, int64_t value)
{
    if ((unsigned)id >= QcomIrisCapMax || !s->caps[id].valid || value < s->caps[id].min || value > s->caps[id].max) return -EINVAL_;
    s->caps[id].value = value;
    s->caps[id].flags |= QcomIrisCapClientSet;
    if ((input_streaming(s) || output_streaming(s)) && (s->caps[id].flags & QcomIrisCapDynamic) && s->caps[id].setter)
        return apply_setter(s, id);
    return 0;
}

int qcom_iris_session_queue_input(struct qcom_iris_session *s, uint32_t index, uint64_t addr, uint32_t size, uint32_t data_offset,
                                  uint32_t data_size, uint64_t timestamp, uint32_t flags)
{
    if (!input_streaming(s)) return -EINVAL_;
    return queue_buffer(s, QcomIrisBufInput, index, addr, size, data_offset, data_size, timestamp, flags, false);
}
int qcom_iris_session_queue_output(struct qcom_iris_session *s, uint32_t index, uint64_t addr, uint32_t size)
{
    if (!output_streaming(s)) return -EINVAL_;
    return queue_buffer(s, QcomIrisBufOutput, index, addr, size, 0, 0, 0, 0, false);
}

/* iris_hfi_gen2_session_stop + iris_session_streamoff */
int qcom_iris_session_stop(struct qcom_iris_session *s, bool input)
{
    if (input ? !input_streaming(s) : !output_streaming(s)) return -EINVAL_;
    s->responded = false;
    int r = command(s, HFI_CMD_STOP, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_NON_DISCARDABLE,
                    port_of(input), HFI_PAYLOAD_NONE, NULL, 0);
    if (!r && !s->ops->wait(s->ops->context, s, HW_RESPONSE_TIMEOUT_MS)) r = -ETIMEDOUT_;
    if (r) {
        /* iris_kill_session */
        command(s, HFI_CMD_CLOSE, HFI_HOST_FLAGS_RESPONSE_REQUIRED | HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_NON_DISCARDABLE,
                HFI_PORT_NONE, HFI_PAYLOAD_NONE, NULL, 0);
        s->state = QcomIrisError;
        return r;
    }
    streamoff(s, input);
    return 0;
}

/* ---- messages (iris_hfi_gen2_response.c) ---- */
static void fail(struct qcom_iris_session *s, uint32_t code)
{
    if (s->state == QcomIrisError) return;   /* reported once */
    s->state = QcomIrisError;
    s->last_error = code;
    if (s->ops->failed) s->ops->failed(s->ops->context, s, code);
}
void qcom_iris_session_fail(struct qcom_iris_session *s, uint32_t code)
{
    fail(s, code);
    if (s->ops->signal) s->ops->signal(s->ops->context, s);
}

static void frame_flags(const struct qcom_iris_session *s, uint32_t hfi_flags, struct qcom_iris_frame *f)
{
    const uint32_t keyframe = HFI_GEN2_PICTURE_IDR | HFI_GEN2_PICTURE_I | HFI_GEN2_PICTURE_CRA | HFI_GEN2_PICTURE_BLA;
    f->picture_type = s->frame_info.picture_type;
    f->noshow = (s->frame_info.picture_type & HFI_GEN2_PICTURE_NOSHOW) != 0;
    f->error = s->frame_info.data_corrupt || s->frame_info.overflow;
    f->keyframe = !f->noshow && (s->frame_info.picture_type & keyframe);
    f->last = (hfi_flags & (HFI_BUF_FW_FLAG_LAST | HFI_BUF_FW_FLAG_PSC_LAST)) != 0;
}

/* iris_hfi_gen2_handle_output_buffer, the two cases of the older firmware. True: the buffer went back to it, the client sees nothing. */
static bool legacy_output(struct qcom_iris_session *s, struct qcom_iris_hfi_buffer *b)
{
    if (s->quiet_psc && (b->flags & HFI_BUF_FW_FLAG_LAST) && !(s->sub_state & QcomIrisSubDrain)) {
        /* the end of a settings change without a change (quiet_settings_change): the raw port goes on, with this empty buffer again */
        s->quiet_psc = false;
        if (resume(s, false) || queue_buffer(s, QcomIrisBufOutput, b->index, b->base_address, b->buffer_size, b->data_offset, 0, 0, 0, false))
            fail(s, HFI_ERROR_FATAL);
        return true;
    }
    /* it has no PSC_LAST: it ends a real settings change with LAST as well */
    if ((b->flags & HFI_BUF_FW_FLAG_LAST) && (s->sub_state & QcomIrisSubDrc) && !(s->sub_state & QcomIrisSubDrain))
        b->flags = (b->flags & ~HFI_BUF_FW_FLAG_LAST) | HFI_BUF_FW_FLAG_PSC_LAST;
    return false;
}

static void handle_buffer(struct qcom_iris_session *s, const struct qcom_iris_hfi_packet *p)
{
    if (p->payload_info == HFI_PAYLOAD_NONE) return;
    if (!qcom_iris_hfi_payload_valid(p)) {fail(s, HFI_ERROR_FATAL); return;}
    /* packets are 4-byte aligned in the queue; the buffer descriptor holds 64-bit fields */
    struct qcom_iris_hfi_buffer copy;
    __builtin_memcpy(&copy, p->payload, sizeof copy);
    struct qcom_iris_hfi_buffer *b = &copy;
    const uint32_t type = driver_buffer_type(b->type);
    if (!type) return;
    if ((p->port == HFI_PORT_NONE && b->type != HFI_BUFFER_PERSIST) ||
        (p->port != HFI_PORT_BITSTREAM && p->port != HFI_PORT_RAW && b->type != HFI_BUFFER_PERSIST))
        return;
    if (type == QcomIrisBufOutput && legacy_output(s, b)) return;
    struct qcom_iris_frame f = {0};
    f.index = b->index;
    f.device_addr = b->base_address;
    f.data_offset = b->data_offset;
    f.data_size = b->data_size;
    f.timestamp = b->timestamp;
    f.hfi_flags = b->flags;
    if (type == QcomIrisBufInput) {
        frame_flags(s, b->flags, &f);
        if (s->ops->input_done) s->ops->input_done(s->ops->context, s, &f);
        return;
    }
    if (type == QcomIrisBufOutput) {
        if (b->flags & HFI_BUF_FW_FLAG_LAST) {
            if (!(s->sub_state & QcomIrisSubDrainLast) && (s->sub_state & QcomIrisSubDrain))
                change_sub_state(s, 0, QcomIrisSubDrainLast | QcomIrisSubOutputPause);
        }
        if (b->flags & HFI_BUF_FW_FLAG_PSC_LAST) {
            if (!(s->sub_state & QcomIrisSubDrcLast) && (s->sub_state & QcomIrisSubDrc) && (s->sub_state & QcomIrisSubInputPause) &&
                !(s->sub_state & QcomIrisSubFirstIpsc))
                change_sub_state(s, 0, QcomIrisSubDrcLast | QcomIrisSubOutputPause);
        }
        frame_flags(s, b->flags, &f);
        if (!f.data_size && !f.noshow && s->state == QcomIrisStreaming && !(b->flags & (HFI_BUF_FW_FLAG_LAST | HFI_BUF_FW_FLAG_PSC_LAST))) {
            /* A hidden picture of VP9 (show_frame 0) comes back empty, and this firmware does not mark it as such. */
            if (s->codec == QcomIrisCodecVp9 && !f.error) f.noshow = true;
            else f.error = true;
        }
        if (s->ops->output_done) s->ops->output_done(s->ops->context, s, &f);
        return;
    }
    /* iris_hfi_gen2_handle_release_internal_buffer */
    for (unsigned k = 0; k < QcomIrisInternalMax; ++k) {
        struct qcom_iris_internal *in = &s->internal[k];
        if (in->type && in->device_addr == b->base_address) {destroy_internal(s, in); break;}
    }
}

/* iris_hfi_gen2_read_input_subcr_params */
static void read_params(struct qcom_iris_session *s)
{
    const struct qcom_iris_subscription *p = &s->src_subcr;
    const uint32_t width = (p->bitstream_resolution & HFI_BITMASK_BITSTREAM_WIDTH) >> 16, height = p->bitstream_resolution & HFI_BITMASK_BITSTREAM_HEIGHT;
    s->caps[QcomIrisCapBitDepth].value = p->bit_depth == BIT_DEPTH_8 ? BIT_DEPTH_8 : BIT_DEPTH_10;
    s->src_width = width;
    s->src_height = height;
    s->dst_width = ALIGN_UP(width, 128u);
    s->dst_height = ALIGN_UP(height, 32u);
    s->crop_top = p->crop_offsets[0] & 0xffff;
    s->crop_left = (p->crop_offsets[0] >> 16) & 0xffff;
    s->crop_height = height - (p->crop_offsets[1] & 0xffff) - s->crop_top;
    s->crop_width = width - ((p->crop_offsets[1] >> 16) & 0xffff) - s->crop_left;
    switch (s->codec) {
    case QcomIrisCodecHevc: s->caps[QcomIrisCapProfileHevc].value = p->profile; s->caps[QcomIrisCapLevelHevc].value = p->level; s->caps[QcomIrisCapTier].value = p->tier; break;
    case QcomIrisCodecVp9: s->caps[QcomIrisCapProfileVp9].value = p->profile; s->caps[QcomIrisCapLevelVp9].value = p->level; break;
    default: s->caps[QcomIrisCapProfileH264].value = p->profile; s->caps[QcomIrisCapLevelH264].value = p->level; break;
    }
    s->caps[QcomIrisCapPoc].value = p->pic_order_cnt;
    s->fw_min_count = p->fw_min_count;
    const struct qcom_iris_buffer_query q = query(s);
    s->output_min_count = qcom_iris_buffer_count(&q, QcomIrisBufOutput);
}
/* iris_hfi_gen2_legacy_quiet_psc: this firmware also reports the settings that are in use already, for instance after a seek, and
 * then waits for RESUME on both ports. The client has nothing to change, so it is not told. */
static bool quiet_settings_change(struct qcom_iris_session *s)
{
    if (s->state != QcomIrisStreaming || (s->sub_state & (QcomIrisSubDrc | QcomIrisSubDrain | QcomIrisSubInputPause | QcomIrisSubOutputPause))) return false;
    const uint32_t width = s->dst_width, height = s->dst_height, count = s->output_min_count;
    const uint32_t left = s->crop_left, top = s->crop_top, crop_width = s->crop_width, crop_height = s->crop_height;
    read_params(s);
    if (s->dst_width != width || s->dst_height != height || s->output_min_count > count || s->crop_left != left || s->crop_top != top ||
        s->crop_width != crop_width || s->crop_height != crop_height || resume(s, true)) return false;
    s->quiet_psc = true;
    return true;
}
static void settings_change(struct qcom_iris_session *s)
{
    read_params(s);
    const struct qcom_iris_subscription *p = &s->src_subcr;
    const bool supported = (p->bit_depth == BIT_DEPTH_8 || p->bit_depth == BIT_DEPTH_10) && (p->coded_frames & HFI_BITMASK_FRAME_MBS_ONLY_FLAG);
    const struct qcom_iris_buffer_query q = query(s);
    struct qcom_iris_stream_info info = {0};
    info.coded_width = s->src_width; info.coded_height = s->src_height;
    info.crop_left = s->crop_left; info.crop_top = s->crop_top; info.crop_width = s->crop_width; info.crop_height = s->crop_height;
    info.output_width = s->dst_width; info.output_height = s->dst_height;
    info.output_size = qcom_iris_buffer_size(&q, QcomIrisBufOutput);
    info.output_min_count = s->output_min_count;
    info.bit_depth = p->bit_depth; info.color_info = p->color_info; info.profile = p->profile; info.level = p->level;
    info.supported = supported;   /* 8-bit as NV12, 10-bit as P010 */
    if (!supported) fail(s, HFI_ERROR_STREAM_UNSUPPORTED);
    if (s->ops->settings_change) s->ops->settings_change(s->ops->context, s, &info);
}

/* iris_hfi_gen2_init_src_change_param: the defaults the firmware's property packets then overwrite */
static void init_src_change_param(struct qcom_iris_session *s)
{
    struct qcom_iris_subscription *p = &s->src_subcr;
    p->bitstream_resolution = s->src_width << 16 | s->src_height;
    p->crop_offsets[0] = s->crop_left << 16 | s->crop_top;
    p->crop_offsets[1] = (s->src_width - s->crop_width) << 16 | (s->src_height - s->crop_height);
    p->fw_min_count = s->output_min_count;
    p->color_info = color_info(s) & ~(0x1000000u | 0x20000000u);
    switch (s->codec) {
    case QcomIrisCodecHevc: p->profile = cap_value(s, QcomIrisCapProfileHevc); p->level = cap_value(s, QcomIrisCapLevelHevc); p->tier = cap_value(s, QcomIrisCapTier); break;
    case QcomIrisCodecVp9: p->profile = cap_value(s, QcomIrisCapProfileVp9); p->level = cap_value(s, QcomIrisCapLevelVp9); break;
    default: p->profile = cap_value(s, QcomIrisCapProfileH264); p->level = cap_value(s, QcomIrisCapLevelH264); break;
    }
    p->pic_order_cnt = cap_value(s, QcomIrisCapPoc);
    p->bit_depth = cap_value(s, QcomIrisCapBitDepth);
    p->coded_frames = HFI_BITMASK_FRAME_MBS_ONLY_FLAG;
}

static void handle_property(struct qcom_iris_session *s, const struct qcom_iris_hfi_packet *p)
{
    if (p->flags & HFI_FW_FLAGS_INFORMATION) return;
    if (p->size < sizeof *p + 4) return;
    const uint32_t v = p->payload[0];
    struct qcom_iris_subscription *c = &s->src_subcr;
    switch (p->type) {
    case HFI_PROP_BITSTREAM_RESOLUTION: c->bitstream_resolution = v; break;
    case HFI_PROP_CROP_OFFSETS: if (p->size >= sizeof *p + 8) {c->crop_offsets[0] = v; c->crop_offsets[1] = p->payload[1];} break;
    case HFI_PROP_LUMA_CHROMA_BIT_DEPTH: c->bit_depth = v; break;
    case HFI_PROP_CODED_FRAMES: c->coded_frames = v; break;
    case HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT: c->fw_min_count = v; break;
    case HFI_PROP_PIC_ORDER_CNT_TYPE: c->pic_order_cnt = v; break;
    case HFI_PROP_SIGNAL_COLOR_INFO: c->color_info = v; break;
    case HFI_PROP_PROFILE: c->profile = v; break;
    case HFI_PROP_LEVEL: c->level = v; break;
    case HFI_PROP_TIER: c->tier = v; break;
    case HFI_PROP_PICTURE_TYPE: s->frame_info.picture_type = v; break;
    case HFI_PROP_NO_OUTPUT: s->frame_info.no_output = true; break;
    default: break;
    }
}

static void handle_command(struct qcom_iris_session *s, const struct qcom_iris_hfi_packet *p)
{
    switch (p->type) {
    case HFI_CMD_CLOSE:
        if (!(p->flags & HFI_FW_FLAGS_SUCCESS)) s->state = QcomIrisError;
        s->responded = true;
        if (s->ops->signal) s->ops->signal(s->ops->context, s);
        break;
    case HFI_CMD_STOP:
        /* iris_hfi_gen2_handle_session_stop: the raw port pauses the CAPTURE side, the bitstream port the OUTPUT side */
        if (p->port == HFI_PORT_RAW) change_sub_state(s, 0, QcomIrisSubOutputPause);
        else if (p->port == HFI_PORT_BITSTREAM) change_sub_state(s, 0, QcomIrisSubInputPause);
        s->responded = true;
        if (s->ops->signal) s->ops->signal(s->ops->context, s);
        break;
    case HFI_CMD_BUFFER: handle_buffer(s, p); break;
    case HFI_CMD_SETTINGS_CHANGE:
        if (p->port != HFI_PORT_BITSTREAM || s->state == QcomIrisError) break;
        if (s->sub_state & QcomIrisSubDrc) break;
        if (quiet_settings_change(s)) break;
        /* iris_inst_sub_state_change_drc */
        if (s->state == QcomIrisInputStreaming || s->state == QcomIrisInit) change_sub_state(s, 0, QcomIrisSubFirstIpsc | QcomIrisSubInputPause);
        else change_sub_state(s, 0, QcomIrisSubDrc | QcomIrisSubInputPause);
        settings_change(s);
        if ((s->sub_state & QcomIrisSubDrc) && s->state != QcomIrisError) {
            /* iris_hfi_gen2_legacy_resume_input: only a resumed input lets this firmware hand out the last pictures of the old size */
            if (renew_input_internal(s) || resume(s, true)) fail(s, HFI_ERROR_FATAL);
            else s->input_resumed_early = true;
        }
        break;
    case HFI_CMD_DRAIN:
        if (!(p->flags & HFI_FW_FLAGS_SUCCESS)) {fail(s, HFI_ERROR_FATAL); break;}
        if (s->sub_state & QcomIrisSubDrain) change_sub_state(s, 0, QcomIrisSubInputPause);
        break;
    default: break;
    }
}

static void handle_info(struct qcom_iris_session *s, const struct qcom_iris_hfi_packet *p)
{
    switch (p->type) {
    case HFI_INFO_DATA_CORRUPT: s->frame_info.data_corrupt = true; break;
    case HFI_INFO_BUFFER_OVERFLOW: s->frame_info.overflow = true; break;
    case HFI_INFO_HFI_FLAG_DRAIN_LAST:
        if (!(s->sub_state & QcomIrisSubDrainLast) && (s->sub_state & QcomIrisSubDrain))
            change_sub_state(s, 0, QcomIrisSubDrainLast | QcomIrisSubOutputPause);
        break;
    case HFI_INFO_HFI_FLAG_PSC_LAST:
        if (!(s->sub_state & QcomIrisSubDrcLast) && (s->sub_state & QcomIrisSubDrc) && (s->sub_state & QcomIrisSubInputPause) &&
            !(s->sub_state & QcomIrisSubFirstIpsc))
            change_sub_state(s, 0, QcomIrisSubDrcLast | QcomIrisSubOutputPause);
        break;
    default: break;
    }
}

/* iris_hfi_gen2_handle_session_response: settings-change defaults first, then the packets by range: errors, information,
 * properties, commands. */
void qcom_iris_session_handle(struct qcom_iris_session *s, const void *message)
{
    __builtin_memset(&s->frame_info, 0, sizeof s->frame_info);
    for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(message, NULL); p; p = qcom_iris_hfi_next(message, p))
        if (p->type == HFI_CMD_SETTINGS_CHANGE && p->port == HFI_PORT_BITSTREAM) {init_src_change_param(s); break;}
    /* The firmware's own error packet names the reason; a command's answer flagged as a session error only names the command.
     * The error packet is taken first, so the client hears the reason. */
    for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(message, NULL); p; p = qcom_iris_hfi_next(message, p))
        if (p->type > HFI_SESSION_ERROR_BEGIN && p->type < HFI_SESSION_ERROR_END) {fail(s, p->type); break;}
    static const struct {uint32_t begin, end; uint8_t kind;} range[] = {
        {HFI_SESSION_ERROR_BEGIN, HFI_SESSION_ERROR_END, 0}, {HFI_INFORMATION_BEGIN, HFI_INFORMATION_END, 1},
        {HFI_PROP_BEGIN, HFI_PROP_END, 2}, {HFI_CMD_BEGIN, HFI_CMD_END, 3},
    };
    for (unsigned r = 0; r < sizeof range / sizeof range[0]; ++r) {
        for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(message, NULL); p; p = qcom_iris_hfi_next(message, p)) {
            if (p->flags & HFI_FW_FLAGS_SESSION_ERROR) fail(s, p->type);
            if (p->type <= range[r].begin || p->type >= range[r].end) continue;
            switch (range[r].kind) {
            case 0: fail(s, p->type); break;
            case 1: handle_info(s, p); break;
            case 2: handle_property(s, p); break;
            case 3: handle_command(s, p); break;
            }
        }
    }
}
