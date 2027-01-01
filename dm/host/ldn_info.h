// What another player's device says about its network (nn::ldn NetworkInfo, 0x480 bytes), made safe before the game or we read it: no size or count goes beyond its
//   own field, the names end. Every packet that carries one goes through here (hle_zald.c, hle_ldn.c). Test: tests/t_zald_hostile.c
#pragma once
#include <stdint.h>
#include <string.h>

static inline void ldn_info_clean(uint8_t *ni) {
    if (ni[0x26] > 32) ni[0x26] = 32;          // the network name's length, and its end
    ni[0x47] = 0;
    uint8_t *l = ni + 0x50; if (l[0x16] > 8) l[0x16] = 8; if (l[0x17] > 8) l[0x17] = 8;   // players at most, players now
    for (int k = 0; k < 8; k++) { uint8_t *n = l + 0x18 + 0x40 * k; n[0xb] = n[0xb] != 0; if (n[0xb] ? n[0xa] != k : n[0xa] >= 8) n[0xa] = (uint8_t)k; n[0xc + 0x20] = 0; }   // a player's number is their place, the name's last byte
    uint16_t a; memcpy(&a, l + 0x21a, 2); if (a > 0x180) { a = 0x180; memcpy(l + 0x21a, &a, 2); }   // advertise data
}
