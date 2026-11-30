/* XPLORER + - (c) 2026 cedsaill */
/* XPLORER + - empreinte SHA-256 (FIPS 180-4) */
#ifndef XP_SHA256_H
#define XP_SHA256_H
#include <stddef.h>

/* empreinte de data en hexadecimal minuscule (65 octets avec le zero final) */
void sha256_hex(const unsigned char *data, size_t len, char out[65]);

/* par morceaux (fichier ou disque entier) */
#include <stdint.h>
typedef struct { uint32_t h[8]; uint64_t len; unsigned char buf[64]; unsigned n; } Sha256;
void sha256_init(Sha256 *c);
void sha256_update(Sha256 *c, const unsigned char *p, size_t n);
void sha256_final_hex(Sha256 *c, char out[65]);

#endif
