// Takes what plays on the default output, with PipeWire.
#include "desk.h"
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <string.h>

static struct pw_thread_loop *loop;
static struct pw_stream *stream;
static struct spa_source *again; // tries once more when there was no output to listen to
static uint32_t have, generation;

static void process(void *arg) {
    (void)arg;
    static int16_t pcm[AUDIO_FRAMES * 2];
    uint32_t now = server_media_generation();
    if (generation != now) generation = now, have = 0;
    struct pw_buffer *b = pw_stream_dequeue_buffer(stream);
    if (!b) return;
    const struct spa_data *d = &b->buffer->datas[0];
    const uint8_t *p = d->data;
    if (p && d->chunk->offset <= d->maxsize && d->chunk->size <= d->maxsize - d->chunk->offset) {
        p += d->chunk->offset;
        for (uint32_t left = d->chunk->size / 4; left;) {
            uint32_t k = left < AUDIO_FRAMES - have ? left : AUDIO_FRAMES - have;
            memcpy(pcm + have * 2, p, k * 4);
            p += k * 4, left -= k, have += k;
            if (have == AUDIO_FRAMES) server_sound_for(generation, pcm, 0), have = 0;
        }
    }
    pw_stream_queue_buffer(stream, b);
}

static void state(void *arg, enum pw_stream_state old, enum pw_stream_state now, const char *error) {
    (void)arg;
    if (now == PW_STREAM_STATE_ERROR) {
        static bool said;
        if (!said) said = true, server_say("no sound yet: %s", error ? error : "PipeWire failed");
        struct timespec in = {3, 0};
        if (again) pw_loop_update_timer(pw_thread_loop_get_loop(loop), again, &in, NULL, false);
    }
    if (old == PW_STREAM_STATE_STREAMING && now != old) {
        have = 0;
        server_sound_for(generation, NULL, AUDIO_END);
    }
}

static const struct pw_stream_events events = {.version = PW_VERSION_STREAM_EVENTS, .state_changed = state, .process = process};

void sound_start(void) {
    pw_init(NULL, NULL);
    loop = pw_thread_loop_new("vein-sound", NULL);
    if (!loop || pw_thread_loop_start(loop)) {
        if (loop) pw_thread_loop_destroy(loop);
        loop = NULL;
        server_say("no sound: PipeWire does not run");
    }
}

static void listen_to(bool on) {
    if (stream) pw_stream_destroy(stream), stream = NULL;
    have = 0;
    if (!on) return;
    struct pw_properties *p = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_STREAM_CAPTURE_SINK, "true",
                                                PW_KEY_NODE_NAME, "vein-server", PW_KEY_NODE_DESCRIPTION, "Vein Server", PW_KEY_NODE_LATENCY, "240/48000", NULL);
    stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "Vein", p, &events, NULL);
    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const struct spa_pod *f = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_S16_LE, .rate = AUDIO_RATE, .channels = 2, .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR}));
    if (!stream || pw_stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, &f, 1) < 0) server_say("no sound: PipeWire does not answer");
}

static void retry(void *arg, uint64_t n) {
    (void)arg, (void)n;
    if (stream) listen_to(true);
}

// Called with the server locked, so it only passes the word on.
static int change(struct spa_loop *l, bool async, uint32_t seq, const void *data, size_t size, void *arg) {
    (void)l, (void)async, (void)seq, (void)size, (void)arg;
    if (!again) again = pw_loop_add_timer(pw_thread_loop_get_loop(loop), retry, NULL);
    listen_to(*(const bool *)data);
    return 0;
}

void sound_on(bool on) {
    if (loop) pw_loop_invoke(pw_thread_loop_get_loop(loop), change, 0, &on, sizeof on, false, NULL);
}
