// Host test for main/manifest.c: cc -I../main test_manifest.c ../main/manifest.c -o t && ./t
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "manifest.h"

int main(void) {
    assert(version_newer("2.0.1", "2.0.0") && version_newer("2.1.0", "2.0.9") && version_newer("10.0.0", "9.9.9"));
    assert(!version_newer("2.0.0", "2.0.0") && !version_newer("1.9.9", "2.0.0"));
    assert(!version_newer("2.0", "1.0.0") && !version_newer("2.0.0x", "1.0.0") && !version_newer("", "1.0.0"));
    assert(!version_newer("2.0.0", "1.21"));   // AiXun's "1.21" is not ours: never compared as a version
    assert(!version_newer("999999.0.0", "1.0.0"));   // more than 5 digits: refused

    uint8_t sha[32], m[MANIFEST_LEN];
    for (int i = 0; i < 32; i++) sha[i] = (uint8_t)i;
    manifest_build(sha, 0x00100840, "2.0.1", m);
    assert(memcmp(m, sha, 32) == 0 && m[32] == 0x40 && m[33] == 0x08 && m[34] == 0x10 && m[35] == 0);
    assert(memcmp(m + 36, "2.0.1\0\0\0\0\0\0\0\0\0\0\0", 16) == 0);
    puts("manifest: all passed");
    return 0;
}
