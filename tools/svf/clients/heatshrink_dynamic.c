#include "heatshrink_encoder.h"
#include "heatshrink_decoder.h"

// Exercise the library's allocation path and its public encode/decode API.
static unsigned char inputs[8][32];
static unsigned char compressed[8][64];
static unsigned char restored[8][32];

static void roundtrip(unsigned index) {
    size_t used = 0;
    size_t produced = 0;
    heatshrink_encoder *encoder = heatshrink_encoder_alloc(8, 4);
    heatshrink_decoder *decoder = heatshrink_decoder_alloc(32, 8, 4);
    if (!encoder || !decoder)
        return;
    heatshrink_encoder_sink(encoder, inputs[index], 32, &used);
    heatshrink_encoder_finish(encoder);
    heatshrink_encoder_poll(encoder, compressed[index], 64, &produced);
    heatshrink_decoder_sink(decoder, compressed[index], produced, &used);
    heatshrink_decoder_finish(decoder);
    heatshrink_decoder_poll(decoder, restored[index], 32, &produced);
    heatshrink_encoder_free(encoder);
    heatshrink_decoder_free(decoder);
}

int main(void) {
    for (unsigned index = 0; index < 8; ++index)
        roundtrip(index);
    return 0;
}
