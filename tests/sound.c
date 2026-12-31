// Joining an active desktop can start the new listener at any audio number.
#include <assert.h>
#include "Sound.h"

static void join(uint32_t first) {
    Sound s;
    sound_init(&s);
    WireAudio packet = {.number = first};
    for (int i = 0; i < AUDIO_FRAMES; i++) {
        packet.pcm[i * 2] = 8192;
        packet.pcm[i * 2 + 1] = -16384;
    }
    // One short alert, immediately followed by the end of playback.
    sound_put(&s, &packet, 1000);
    sound_put(&s, &packet, 2000);
    assert(s.first == first && s.top == first);
    float left[AUDIO_FRAMES], right[AUDIO_FRAMES];
    sound_get(&s, left, right, AUDIO_FRAMES, 3000);
    assert(!s.playing && !s.stalls);
    for (int i = 0; i < AUDIO_FRAMES; i++) assert(!left[i] && !right[i]);
    WireAudio end = {.number = first + 1, .flags = AUDIO_END};
    sound_put(&s, &end, 6000);
    sound_get(&s, left, right, AUDIO_FRAMES, 7000);
    assert(left[150] == 0.25f && right[150] == -0.5f);
    sound_get(&s, left, right, AUDIO_FRAMES, 12000);
    // Clock drift compensation can take a few extra frames to drain.
    sound_get(&s, left, right, AUDIO_FRAMES, 17000);
    assert(!s.playing && !s.stalls);
    // The second copies must not restart the finished alert.
    sound_put(&s, &packet, 18000);
    sound_put(&s, &end, 19000);
    sound_get(&s, left, right, AUDIO_FRAMES, 20000);
    assert(!s.playing && !s.stalls);
    for (int i = 0; i < AUDIO_FRAMES; i++) assert(!left[i] && !right[i]);
}

int main(void) {
    join(1);
    join(12);
    join(SOUND_SLOTS / 2);
    join(1207345);
    return 0;
}
