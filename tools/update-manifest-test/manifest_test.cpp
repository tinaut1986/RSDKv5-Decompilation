// Host test of the updater's release reader (RSDKv5/RSDK/Dev/CTR/UpdateManifest.cpp), built once as the 3DS's and
// once as the Vita's (run.sh): the general tags (vX.Y.Z) reach both, 3ds-vX.Y.Z only the 3DS, vita-vX.Y.Z only the Vita,
// each with its own asset; another platform's release and its notes never show.
#include "RSDK/Dev/CTR/UpdateManifest.hpp"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                       \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static const char *const kDigest = "sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

// One release: its tag, whether it is a pre-release, its assets (file names) and its notes.
static int Release(char *out, size_t cap, const char *tag, bool pre, const char *const *assets, int count, const char *notes)
{
    int n = snprintf(out, cap, "{\"tag_name\":\"%s\",\"draft\":false,\"prerelease\":%s,\"body\":\"<!-- mania-notes -->\\n%s\\n<!-- /mania-notes -->\",\"assets\":[",
                     tag, pre ? "true" : "false", notes);
    for (int i = 0; i < count; i++)
        n += snprintf(out + n, cap - n,
                      "%s{\"name\":\"%s\",\"size\":100000,\"digest\":\"%s\","
                      "\"browser_download_url\":\"https://github.com/" UPDATE_REPOSITORY "/releases/download/%s/%s\"}",
                      i ? "," : "", assets[i], kDigest, tag, assets[i]);
    return n + snprintf(out + n, cap - n, "]}");
}

int main()
{
    static char list[65536];
    int n = snprintf(list, sizeof(list), "[");
    const char *general[]  = { "sonic-mania-3ds-v0.4.14.cia", "sonic-mania-3ds-v0.4.14.3dsx", "sonic-mania-vita-v0.4.14.vpk" };
    const char *own3ds[]   = { "sonic-mania-3ds-v0.4.15.cia", "sonic-mania-3ds-v0.4.15.3dsx" };
    const char *ownVita[]  = { "sonic-mania-vita-v0.4.16.vpk" };
    const char *betaBoth[] = { "sonic-mania-3ds-v0.4.17.cia", "sonic-mania-3ds-v0.4.17.3dsx", "sonic-mania-vita-v0.4.17.vpk" };
    // newest first, as GitHub lists them
    n += Release(list + n, sizeof(list) - n, "v0.4.17", true, betaBoth, 3, "both beta") + 0;
    n += snprintf(list + n, sizeof(list) - n, ",");
    n += Release(list + n, sizeof(list) - n, "vita-v0.4.16", false, ownVita, 1, "vita only");
    n += snprintf(list + n, sizeof(list) - n, ",");
    n += Release(list + n, sizeof(list) - n, "3ds-v0.4.15", false, own3ds, 2, "3ds only");
    n += snprintf(list + n, sizeof(list) - n, ",");
    n += Release(list + n, sizeof(list) - n, "v0.4.14", false, general, 3, "both");
    n += snprintf(list + n, sizeof(list) - n, "]");

    // Tags
    CHECK(Update_TagVersion("v1.2.3") && !strcmp(Update_TagVersion("v1.2.3"), "1.2.3"));
    CHECK(Update_TagVersion(UPDATE_PLATFORM "-v1.2.3") && !strcmp(Update_TagVersion(UPDATE_PLATFORM "-v1.2.3"), "1.2.3"));
#if defined(__vita__)
    CHECK(!Update_TagVersion("3ds-v1.2.3"));
#else
    CHECK(!Update_TagVersion("vita-v1.2.3"));
#endif
    CHECK(!Update_ValidVersion("wiiu-v1.2.3"));
    CHECK(Update_IsNewer(UPDATE_PLATFORM "-v0.4.15", "0.4.14"));

    static UpdateRelease r;
    // Stable channel
    CHECK(Update_ParseReleases(list, n, false, false, "0.4.14", &r) == 1);
#if defined(__vita__)
    CHECK(!strcmp(r.version, "v0.4.16"));
    CHECK(strstr(r.url, "/vita-v0.4.16/sonic-mania-vita-v0.4.16.vpk") != NULL);
    CHECK(strstr(r.notes, "vita only") && !strstr(r.notes, "3ds only"));
#else
    CHECK(!strcmp(r.version, "v0.4.15"));
    CHECK(strstr(r.url, "/3ds-v0.4.15/sonic-mania-3ds-v0.4.15.cia") != NULL);
    CHECK(strstr(r.notes, "3ds only") && !strstr(r.notes, "vita only"));
    CHECK(Update_ParseReleases(list, n, false, true, "0.4.14", &r) == 1 && strstr(r.url, ".3dsx"));
#endif
    CHECK(!r.prerelease);
    // Up to date on the stable channel: nothing newer
    CHECK(Update_ParseReleases(list, n, false, false, "0.4.16", &r) == 1);
    CHECK(!Update_IsNewer(r.version, "0.4.16"));
    // Betas: the general beta wins on both
    CHECK(Update_ParseReleases(list, n, true, false, "0.4.14", &r) == 1);
    CHECK(!strcmp(r.version, "v0.4.17") && r.prerelease);
    CHECK(strstr(r.url, "/v0.4.17/sonic-mania-" UPDATE_PLATFORM "-v0.4.17.") != NULL);
    // A general release from before the platform tags (only v tags, the 3DS asset only) still reads on the 3DS
    static char old[4096];
    int m = snprintf(old, sizeof(old), "[");
    const char *only3ds[] = { "sonic-mania-3ds-v0.4.13.cia" };
    m += Release(old + m, sizeof(old) - m, "v0.4.13", false, only3ds, 1, "old");
    m += snprintf(old + m, sizeof(old) - m, "]");
#if defined(__vita__)
    CHECK(Update_ParseReleases(old, m, false, false, "0.4.14", &r) == 0); // no VPK in it: nothing for the Vita
#else
    CHECK(Update_ParseReleases(old, m, false, false, "0.4.12", &r) == 1 && !strcmp(r.version, "v0.4.13"));
#endif

    printf("%s: %s\n", UPDATE_PLATFORM, failures ? "FAILED" : "all passed");
    return failures != 0;
}
