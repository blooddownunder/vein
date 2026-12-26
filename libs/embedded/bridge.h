#pragma once
#include <stdint.h>

typedef struct nv_core nv_core;
nv_core *nv_new(void);
void nv_free(nv_core *);
void nv_reset_video(nv_core *);
int nv_packetize(nv_core *, const uint8_t *, uint32_t, uint32_t, uint32_t,
                 uint32_t, uint32_t, uint32_t, uint64_t, uint32_t);
int nv_set_mode(nv_core *, uint32_t, uint32_t, uint32_t);
int nv_reports(nv_core *, const uint8_t *, uint32_t);
int nv_sound(nv_core *, const uint8_t *, uint32_t);
uint8_t *nv_output(nv_core *);
uint8_t *nv_video_output(nv_core *);
void nv_record(nv_core *, uint32_t, uint32_t);
int nv_missing(nv_core *, const uint8_t *, uint32_t, uint64_t, uint32_t);
