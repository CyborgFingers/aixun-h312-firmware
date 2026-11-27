// What an update is signed over, and which versions may replace which. Plain C: tested on the computer.
//
// manifest = SHA-256 of the image (32) | image size, u32 LE (4) | version, NUL-padded (16)   = 52 bytes
// signature = ECDSA P-256 over SHA-256(manifest), DER, made on the Mac with h312-keys/update_private.pem
//             (tools/sign_image.py). The chip checks it BEFORE it erases anything, and the image's own SHA-256
//             against the manifest after the last byte.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { MANIFEST_LEN = 52, VERSION_LEN = 16 };

void manifest_build(const uint8_t sha256[32], uint32_t size, const char version[VERSION_LEN], uint8_t out[MANIFEST_LEN]);

// True when a is a later "major.minor.patch" than b (numbers only); false if either is not one. Equal is not later:
// an update must move forward, so an old signed image can never be replayed onto a newer one
bool version_newer(const char* a, const char* b);
