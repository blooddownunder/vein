// Exercise the actual fragment queue and decoder completion path without
// requiring VideoToolbox or an HEVC encoder. Hold completions until requested.
#include <assert.h>
#include "../libs/client/VeinCore.c"

static VeinClient client;
static uint32_t last;
static bool fail;

Decoder *decoder_new(DecodeOut out, void *ctx) { (void)out; return (Decoder *)ctx; }
void decoder_free(Decoder *d) { (void)d; }
bool decoder_push(Decoder *d, uint32_t ticket, bool key, const uint8_t *data, size_t len) {
    assert(d == client.decoder && ticket == last + 1);
    assert(len == 2 && data[0] == key && data[1] == 42);
    last = ticket;
    return !fail;
}

static void mode(uint32_t id, uint16_t width) {
    on_mode(&client, &(WireMode){id, width, 16, 60000}, id * 10);
    assert(!vein_has_picture(&client));
}

static void picture(uint32_t id, uint32_t mode, bool key) {
    uint8_t body[64];
    WireVideo part = {id, 1, 2};
    WireVideoHead h = {.asof = 500, .mode_id = mode, .cols = client.width / 16, .rows = 1, .key = key, .mask = key};
    // Deliver fragments out of order, with one duplicate.
    memcpy(body, &part, sizeof part);
    body[sizeof part] = 42;
    on_video(&client, body, sizeof part + 1);
    on_video(&client, body, sizeof part + 1);
    part.part = 0;
    memcpy(body, &part, sizeof part);
    memcpy(body + sizeof part, &h, sizeof h);
    size_t n = sizeof part + sizeof h;
    if (key) body[n++] = (1u << h.cols) - 1;
    body[n++] = key;
    on_video(&client, body, n);
}

static void show(uint32_t ticket, unsigned tiles) {
    VeinFrame f;
    on_image(&client, ticket, &client);
    assert(vein_has_picture(&client));
    assert(vein_frame_begin(&client, &f));
    assert(f.video == &client && f.video_count == tiles);
    vein_frame_retry(&client);
    // A failed upload must also preserve a video-only change with no tiles.
    VeinFrame retry;
    assert(vein_frame_begin(&client, &retry));
    assert(retry.video == f.video && retry.video_count == tiles);
    assert(retry.x0 == f.x0 && retry.x1 == f.x1 && retry.y0 == f.y0 && retry.y1 == f.y1);
    vein_frame_end(&client);
    assert(!vein_frame_begin(&client, &f));
}

int main(void) {
    pthread_mutex_init(&client.mu, NULL);
    pthread_mutex_init(&client.out_mu, NULL);
    client.decoder = decoder_new(on_image, &client);
    mode(1, 32);
    // Lose the entire first picture, then the first KEY. The receive loop
    // must retry even with no further VIDEO datagrams.
    uint64_t due = client.repair_at;
    assert(due);
    repair_video(&client, due - 1);
    assert(!client.key_asked);
    repair_video(&client, due);
    repair_video(&client, due + 199999);
    assert(client.key_asked == due);
    repair_video(&client, due + 200000);
    assert(client.key_asked == due + 200000);
    picture(1, 1, true);
    assert(last == 1 && !vein_has_picture(&client) && !client.repair_at);
    show(1, 2);
    picture(2, 1, false);
    assert(last == 2);
    // Older desktop servers restart at 1. A late completion from the old
    // mode must not draw or count as the first picture of the new mode.
    mode(2, 64);
    picture(1, 2, true);
    on_image(&client, 2, &client);
    assert(last == 3 && !vein_has_picture(&client));
    show(3, 4);
    // HDMI mode changes keep the sequence. Skip missing delta pictures,
    // but allow a complete key far beyond the old reassembly window.
    mode(3, 80);
    picture(87, 3, false);
    assert(last == 3 && !vein_has_picture(&client));
    picture(88, 3, true);
    show(4, 5);
    picture(90, 3, false);
    assert(last == 4 && client.repair_at);
    picture(89, 3, false);
    assert(last == 6 && !client.repair_at);
    show(6, 5);
    VeinFrame f;
    on_image(&client, 5, &client);
    on_image(&client, 5, NULL);
    assert(!vein_frame_begin(&client, &f) && !client.key_wanted);
    picture(160, 3, false);
    assert(last == 6);
    picture(161, 3, true);
    show(7, 5);
    fail = true;
    picture(162, 3, false);
    fail = false;
    picture(140, 3, true); // late key within the normal reassembly ring
    picture(163, 3, false);
    assert(last == 8 && client.repair_at);
    picture(164, 3, true);
    show(9, 5);
    // The decoder has fallen more than a ring behind.
    for (int i = 0; i < PICTURES; i++) picture(165 + i, 3, false);
    on_image(&client, 9, &client);
    assert(!vein_frame_begin(&client, &f));
    show(9 + PICTURES, 5);
    // Discard an obsolete mode and a failed asynchronous decode. The next
    // valid key cancels the outstanding recovery request.
    mode(4, 48);
    picture(1, 3, true);
    assert(last == 9 + PICTURES && !vein_has_picture(&client));
    picture(2, 4, true);
    picture(3, 4, false);
    on_image(&client, last - 1, NULL);
    on_image(&client, last, &client); // depends on a failed picture
    assert(client.key_wanted && !vein_has_picture(&client));
    picture(4, 4, false);
    assert(last == 11 + PICTURES);
    picture(5, 4, true);
    on_image(&client, last - 1, NULL);
    assert(!client.key_wanted);
    show(12 + PICTURES, 3);
    // A very large, incomplete picture cannot make each queue slot keep
    // a maximum-size buffer. A subsequent key must still be usable.
    mode(5, 32);
    uint8_t piece[sizeof(WireVideo) + 1] = {0};
    WireVideo part = {1, 1, UINT16_MAX};
    memcpy(piece, &part, sizeof part);
    on_video(&client, piece, sizeof piece);
    assert(client.pic[1].cap == 0);
    for (int i = 0; i < PICTURES; i++) {
        part = (WireVideo){(uint32_t)i + 2, 1, PART_BUDGET / 16 + 1};
        memcpy(piece, &part, sizeof part);
        on_video(&client, piece, sizeof piece);
        uint32_t used = 0;
        for (int j = 0; j < PICTURES; j++) used += client.pic[j].cap;
        assert(used <= PART_BUDGET);
    }
    picture(80, 5, true);
    show(13 + PICTURES, 2);
    // Only the first fragment of the next picture survives. With no newer
    // picture to reveal the gap, this still needs a repair deadline.
    part = (WireVideo){81, 1, 2};
    memcpy(piece, &part, sizeof part);
    on_video(&client, piece, sizeof piece);
    assert(client.repair_at && !client.key_asked);
    repair_video(&client, client.repair_at);
    assert(client.key_asked);
    picture(82, 5, true);
    assert(!client.repair_at);
    show(14 + PICTURES, 2);
    // Desktop-only modes need no IDR, even on an idle screen.
    mode(6, 16);
    client.have_tiles = true;
    repair_video(&client, client.repair_at + 1000000);
    assert(!client.key_asked);
    client.picture = client.show = true;
    client.fb[0] = 97;
    for (int i = 0; i < 3; i++) {
        assert(vein_frame_begin(&client, &f));
        assert(f.x1 == 16 && f.y1 == 16 && f.pixels[0] == 97 && !f.video);
        vein_frame_retry(&client);
    }
    assert(vein_frame_begin(&client, &f));
    vein_frame_end(&client);
    assert(!vein_frame_begin(&client, &f));
    client.dirty = (vein_Dirty){2, 3, 8, 9};
    client.show = true;
    assert(vein_frame_begin(&client, &f));
    vein_frame_retry(&client);
    mode(7, 32);
    assert(!vein_frame_begin(&client, &f)); // a resize supersedes the retry
    clear_pictures(&client);
    for (int i = 0; i < PICTURES; i++) free(client.submitted[i].mask);
    free(client.mask);
    free(client.fb);
    free(client.seen);
    free(client.covers);
    free(client.owner);
    pthread_mutex_destroy(&client.mu);
    pthread_mutex_destroy(&client.out_mu);
    return 0;
}
