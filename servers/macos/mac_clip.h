#pragma once
#include <stdbool.h>
#include <stdint.h>
void mac_clip_start(void);
void mac_clip_on(bool now);
void mac_clip_put(uint32_t kind, uint8_t *data, uint32_t len);
