#ifndef SHA1_H
#define SHA1_H

#include <stdint.h>

/* One-shot SHA-1 (FIPS 180-1). out receives the 20-byte digest. */
void sha1_digest(const uint8_t *data, uint32_t len, uint8_t out[20]);

#endif /* SHA1_H */
