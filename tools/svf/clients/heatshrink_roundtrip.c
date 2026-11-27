#include "heatshrink_encoder.h"
#include "heatshrink_decoder.h"

// Static allocation keeps the entire encode/decode call graph visible to SVF.
static heatshrink_encoder encoders[8];
static heatshrink_decoder decoders[8];
static unsigned char inputs[8][32];
static unsigned char compressed[8][64];
static unsigned char restored[8][32];

static void roundtrip(unsigned index) {
    size_t used = 0;
    size_t produced = 0;
    heatshrink_encoder *encoder = &encoders[index];
    heatshrink_decoder *decoder = &decoders[index];
    heatshrink_encoder_reset(encoder);
    heatshrink_decoder_reset(decoder);
    heatshrink_encoder_sink(encoder, inputs[index], 32, &used);
    heatshrink_encoder_finish(encoder);
    heatshrink_encoder_poll(encoder, compressed[index], 64, &produced);
    heatshrink_decoder_sink(decoder, compressed[index], produced, &used);
    heatshrink_decoder_finish(decoder);
    heatshrink_decoder_poll(decoder, restored[index], 32, &produced);
}

int main(void) {
    for (unsigned index = 0; index < 8; ++index)
        roundtrip(index);
    return 0;
}
