#include "aes.h"

// Closed-world client for the three public AES modes. Different calls pass
// different contexts and buffers through the same library entry points.
static struct AES_ctx contexts[8];
static unsigned char keys[8][AES_KEYLEN];
static unsigned char ivs[8][AES_BLOCKLEN];
static unsigned char buffers[8][2 * AES_BLOCKLEN];

static void process(unsigned index) {
    struct AES_ctx *context = &contexts[index];
    unsigned char *buffer = buffers[index];
    AES_init_ctx_iv(context, keys[index], ivs[index]);
    AES_ECB_encrypt(context, buffer);
    AES_CBC_encrypt_buffer(context, buffer, 2 * AES_BLOCKLEN);
    AES_CTR_xcrypt_buffer(context, buffer, 2 * AES_BLOCKLEN);
    AES_CBC_decrypt_buffer(context, buffer, 2 * AES_BLOCKLEN);
    AES_ECB_decrypt(context, buffer);
}

int main(void) {
    for (unsigned index = 0; index < 8; ++index)
        process(index);
    return 0;
}
