#ifndef BLE_IRK_H
#define BLE_IRK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BLE_IRK_FINGERPRINT_LEN 9

/* Bluetooth Core Spec 的 ah()：hash = AES-128(IRK, padding(104bit) || prand)
 * 取最低 24 位。irk 与 prand/out 均为大端（MSB 在前）字节序。 */
bool ble_irk_ah(const uint8_t irk[16], const uint8_t prand[3], uint8_t out[3]);

/* NimBLE 的 bond store 保存 SMP 原始小端 IRK；ah() 使用大端序。 */
void ble_irk_reverse(uint8_t out[16], const uint8_t in[16]);

/* 只暴露不可逆指纹，禁止在日志或接口中输出 IRK 原文。 */
void ble_irk_fingerprint(const uint8_t irk[16], char out[BLE_IRK_FINGERPRINT_LEN]);

#ifdef __cplusplus
}
#endif
#endif
