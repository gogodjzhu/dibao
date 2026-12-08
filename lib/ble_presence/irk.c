#include "irk.h"

#include <mbedtls/aes.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <string.h>

bool ble_irk_ah(const uint8_t irk[16], const uint8_t prand[3], uint8_t out[3])
{
    if (!irk || !prand || !out) return false;

    /* r' = padding(104bit) || r(24bit)，r 位于 AES 分组的低 24 位。 */
    uint8_t block[16] = {0};
    uint8_t encrypted[16];
    memcpy(block + 13, prand, 3);

    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    int rc = mbedtls_aes_setkey_enc(&ctx, irk, 128);
    if (rc == 0) rc = mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, block, encrypted);
    mbedtls_aes_free(&ctx);
    if (rc != 0) return false;

    memcpy(out, encrypted + 13, 3);
    return true;
}

void ble_irk_reverse(uint8_t out[16], const uint8_t in[16])
{
    if (!out || !in) return;
    for (size_t i = 0; i < 16; i++) out[i] = in[15 - i];
}

void ble_irk_fingerprint(const uint8_t irk[16], char out[BLE_IRK_FINGERPRINT_LEN])
{
    if (!out) return;
    out[0] = '\0';
    if (!irk) return;

    uint8_t digest[32];
    if (mbedtls_sha256(irk, 16, digest, 0) != 0) return;
    snprintf(out, BLE_IRK_FINGERPRINT_LEN, "%02x%02x%02x%02x",
             digest[0], digest[1], digest[2], digest[3]);
}
