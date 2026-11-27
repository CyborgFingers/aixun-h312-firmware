#include "manifest.h"
#include <string.h>

void manifest_build(const uint8_t sha256[32], uint32_t size, const char version[VERSION_LEN], uint8_t out[MANIFEST_LEN]) {
    memcpy(out, sha256, 32);
    out[32] = (uint8_t)size, out[33] = (uint8_t)(size >> 8), out[34] = (uint8_t)(size >> 16), out[35] = (uint8_t)(size >> 24);
    memset(out + 36, 0, VERSION_LEN);
    size_t n = 0;
    while (n < VERSION_LEN && version[n]) n++;
    memcpy(out + 36, version, n);
}

// "1.2.3" -> v[3]; false unless exactly three dot-separated numbers of up to 5 digits
static bool parse(const char* s, unsigned v[3]) {
    for (int i = 0; i < 3; i++) {
        unsigned x = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 5) x = x * 10 + (unsigned)(*s++ - '0'), digits++;
        if (!digits) return false;
        v[i] = x;
        if (i < 2 && *s++ != '.') return false;
    }
    return *s == 0;
}

bool version_newer(const char* a, const char* b) {
    unsigned x[3], y[3];
    if (!parse(a, x) || !parse(b, y)) return false;
    for (int i = 0; i < 3; i++)
        if (x[i] != y[i]) return x[i] > y[i];
    return false;
}
