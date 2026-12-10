#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
// The release list is asked for under this name. The repository may be renamed for search engines
// (SonicMania-3DS or SonicMania): GitHub then redirects the old name's API requests, but answers with download
// URLs under the new name. Every name in UPDATE_REPOSITORY_NAMES is accepted in those URLs, so builds that have
// this list keep updating after the rename; older ones do not, so they must be updated before it.
#define UPDATE_REPOSITORY "tinaut1986/RSDKv5-Decompilation"
#define UPDATE_REPOSITORY_NAMES { UPDATE_REPOSITORY, "tinaut1986/SonicMania-3DS", "tinaut1986/SonicMania" }
#define UPDATE_MAX_FILE (32u * 1024u * 1024u)
// Release tags (one version counter for all of them, docs/release-notes/README.md): "vX.Y.Z" ships for every platform,
// "3ds-vX.Y.Z" or "vita-vX.Y.Z" for that one only. A build takes the general tags and its own platform's; another
// platform's tag is not a version for it. Its asset is sonic-mania-<platform>-vX.Y.Z.<cia|3dsx|vpk>.
#if defined(__vita__)
#define UPDATE_PLATFORM "vita"
#else
#define UPDATE_PLATFORM "3ds"
#endif
// The X.Y.Z of a release tag this build takes ("v0.4.15", "3ds-v0.4.15" on the 3DS), or NULL.
const char *Update_TagVersion(const char *tag);
typedef struct UpdateRelease {
  char version[48];
  char notes[12289];
  char url[512];
  char sha256[65];
  uint32_t size;
  bool prerelease;
} UpdateRelease;
// -1: invalid response, 0: no publication in this channel, 1: valid candidate.
int Update_ParseRelease(const char *data, size_t size, bool prerelease,
                        bool homebrew, UpdateRelease *out);
// The channel's newest release out of GitHub's list (/releases): "betas" also counts
// pre-releases, else only stable ones. When `installed` is given and the candidate is
// newer, the notes cover every release of the channel in between, newest first.
// -1: invalid response, 0: nothing in this channel, 1: valid candidate.
int Update_ParseReleases(const char *data, size_t size, bool betas, bool homebrew,
                         const char *installed, UpdateRelease *out);
bool Update_IsNewer(const char *candidate, const char *installed);
bool Update_ValidVersion(const char *version);
bool Update_AllowedDownloadUrl(const char *url);

// First character of a heading line in Update_FormatNotes' output (a release's version when several are listed).
#define UPDATE_NOTES_HEADING '\x01'
unsigned Update_FormatNotes(const char *markdown, char lines[][43], unsigned capacity);
