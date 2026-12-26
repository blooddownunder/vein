#pragma once
#include <stdint.h>
// Writes an EDID with one preferred mode. Returns its length, 128 or 256.
int edid_build(uint8_t out[256], uint32_t width, uint32_t height, uint32_t hz);
