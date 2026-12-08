/* From VSA (github.com/tinaut1986/VSA, src/pkg), the same author: the system installer for the Vita's updater and its helper. */
#ifndef VSA_SHA1_H
#define VSA_SHA1_H

#include <stdint.h>

/* Plain SHA-1 (FIPS 180-1). Only used to fill the package header checksums. */
void sha1(const void *data, uint32_t len, uint8_t out[20]);

#endif
