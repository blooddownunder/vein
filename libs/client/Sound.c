#include "Sound.h"
#include <math.h>
#include <string.h>

#define LEAST 1920.0 // 40 ms
#define MOST 9600.0  // 200 ms

void sound_init(Sound *s) {
    memset(s, 0, sizeof *s);
    s->mu = OS_UNFAIR_LOCK_INIT;
    s->target = 2880;
}

void sound_put(Sound *s, const WireAudio *a, uint64_t now) {
    if (!a->number) return;
    os_unfair_lock_lock(&s->mu);
    // A new listener may join mid-stream. Only count sound received since
    // joining, even if the first packet number is within half a ring of 0.
    int32_t delta = (int32_t)(a->number - s->top);
    if (!s->top || delta > SOUND_SLOTS / 2 || delta < -100000) {
        s->playing = false, s->dry = 0;
        s->first = s->top = a->number;
        s->calm = now;
    }
    if (s->dry && (int32_t)(a->number - s->top) > 0) {
        // The pause is over. Next time, have enough waiting to outlast one like it.
        if (now - s->dry < 400000) s->target = fmin(MOST, s->target + (double)(now - s->dry) * 0.048 + AUDIO_FRAMES);
        s->dry = 0, s->calm = now;
    }
    if ((int32_t)(a->number - s->first) >= 0 && s->top - a->number + SOUND_SLOTS / 2 < SOUND_SLOTS + SOUND_SLOTS / 2) {
        s->slot[a->number % SOUND_SLOTS] = *a;
        if ((int32_t)(a->number - s->top) > 0) s->top = a->number;
    }
    os_unfair_lock_unlock(&s->mu);
}

static float frame(const Sound *s, uint64_t i, int ch) {
    uint32_t number = (uint32_t)(i / AUDIO_FRAMES);
    const WireAudio *a = &s->slot[number % SOUND_SLOTS];
    return a->number == number ? a->pcm[i % AUDIO_FRAMES * 2 + (uint32_t)ch] / 32768.0f : 0;
}

void sound_get(Sound *s, float *left, float *right, uint32_t n, uint64_t now) {
    float *out[2] = {left, right};
    os_unfair_lock_lock(&s->mu);
    double end = ((double)s->top + 1) * AUDIO_FRAMES;
    if (!s->playing && s->top && s->first <= s->top) {
        double have = end - (double)s->first * AUDIO_FRAMES;
        // A sound shorter than the wait still plays, once its end is here.
        if (have >= s->target || (s->slot[s->top % SOUND_SLOTS].flags & AUDIO_END)) {
            s->playing = true;
            s->at = have > s->target ? end - s->target : (double)s->first * AUDIO_FRAMES;
            s->level = end - s->at;
            s->gain = 0;
        }
    }
    double step = 1;
    if (s->playing) {
        double have = end - s->at;
        if (have > s->target + MOST) s->at = end - s->target, s->level = s->target, s->gain = 0;
        s->level += (have - s->level) * 0.02;
        // The two clocks never agree. Below 0.4% nobody hears the correction.
        double off = s->level - s->target;
        if (fabs(off) > AUDIO_FRAMES) step += fmax(-0.004, fmin(0.004, off / AUDIO_RATE));
        if (now - s->calm > 60000000 && s->target > LEAST) s->target = fmax(LEAST, s->target - AUDIO_FRAMES), s->calm = now;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (s->playing && s->at + 2 >= end) {
            s->playing = false;
            if (!(s->slot[s->top % SOUND_SLOTS].flags & AUDIO_END)) {
                s->dry = now;
                s->stalls++;
            }
            s->first = s->top + 1;
        }
        if (!s->playing) {
            // Fades out from where it stopped, because a jump clicks.
            for (int ch = 0; ch < 2; ch++) out[ch][i] = s->last[ch] *= 0.97f;
            continue;
        }
        uint64_t k = (uint64_t)s->at;
        float f = (float)(s->at - (double)k);
        for (int ch = 0; ch < 2; ch++) {
            float b = frame(s, k, ch), v = b;
            if (f > 0) {
                float a = frame(s, k - 1, ch), c = frame(s, k + 1, ch), d = frame(s, k + 2, ch);
                v = b + 0.5f * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a)));
            }
            out[ch][i] = s->last[ch] = v * s->gain;
        }
        if (s->gain < 1) s->gain = fminf(1, s->gain + 1.0f / 128);
        s->at += step;
    }
    os_unfair_lock_unlock(&s->mu);
}
