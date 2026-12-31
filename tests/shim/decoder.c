// The isolated test display sends exact tiles only.
#include "Decode.h"

Decoder *decoder_new(DecodeOut out, void *ctx) { (void)out; (void)ctx; return NULL; }
void decoder_free(Decoder *d) { (void)d; }
bool decoder_push(Decoder *d, uint32_t p, bool k, const uint8_t *b, size_t n) { (void)d; (void)p; (void)k; (void)b; (void)n; return false; }
