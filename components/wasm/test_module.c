#include <stdint.h>

__attribute__((import_module("infinos"), import_name("object_get")))
extern int object_get(uint32_t, uint32_t, uint32_t, uint32_t);

static const uint8_t object_id[32] = {
    0x70,0xb4,0x01,0x07,0x0c,0x85,0xbc,0x49,
    0xa0,0xca,0xe2,0x00,0x68,0x7d,0xdc,0xdb,
    0x3a,0x7a,0x98,0xe2,0x14,0xed,0x86,0x70,
    0x35,0x53,0xf6,0x30,0xcf,0xe2,0x6a,0xe6
};

static uint8_t data[32];
static uint32_t actual_size;

__attribute__((export_name("run")))
int run(void)
{
    static const uint8_t expected[17] = {
        'I','n','f','i','n','O','S',0,
        'i','m','m','u','t','a','b','l','e'
    };

    uint8_t denied_id[32];

    for (uint32_t i = 0; i < sizeof(data); i++) {
        data[i] = 0xA5;
        denied_id[i] = object_id[i];
    }
    denied_id[0] ^= 1U;
    actual_size = 0xFFFFFFFFU;

    if (object_get((uint32_t)(uintptr_t)denied_id,
                   (uint32_t)(uintptr_t)data, sizeof(data),
                   (uint32_t)(uintptr_t)&actual_size) != -4)
        return -1;

    if (actual_size != 0)
        return -2;

    for (uint32_t i = 0; i < sizeof(data); i++)
        if (data[i] != 0xA5)
            return -3;

    if (object_get((uint32_t)(uintptr_t)object_id,
                   (uint32_t)(uintptr_t)data, sizeof(data),
                   (uint32_t)(uintptr_t)&actual_size) != 0)
        return -4;

    if (actual_size != sizeof(expected))
        return -5;

    for (uint32_t i = 0; i < sizeof(expected); i++)
        if (data[i] != expected[i])
            return -6;

    return 42;
}

__attribute__((export_name("run_bad_id_offset")))
int run_bad_id_offset(void)
{
    return object_get(65536U, 64U, 32U, 128U);
}
