#pragma once

#include <stdint.h>

#define F_MODRM         0x00000001
#define F_RELATIVE      0x00000200
#define F_ERROR         0x00001000
#define F_PREFIX_67     0x08000000

typedef struct hde64s {
    uint8_t reserved[14];
    uint8_t modrm_mod;
    uint8_t reserved2;
    uint8_t modrm_rm;
    uint8_t reserved3[8];
    uint32_t flags;
} hde64s;

#ifdef __cplusplus
extern "C" {
#endif
unsigned int hde64_disasm(const void *code, hde64s *state);
#ifdef __cplusplus
}
#endif
