# Release notes

One file per tag, named after the full tag (`v0.5.1.md`, `3ds-v0.5.2.md`, `vita-v0.5.0.md`). The release workflow
(`.github/workflows/build-release.yml`) copies it into the GitHub release body between `<!-- mania-notes -->` markers,
and the consoles' updaters show it (UPDATES tab) before the player installs.

## Tags: one version counter, three kinds

| Tag | Ships | Release page holds |
|---|---|---|
| `vX.Y.Z` | both platforms | the 3DS CIA (and the video converter) and the Vita VPK |
| `3ds-vX.Y.Z` | the 3DS only | the CIA and the video converter |
| `vita-vX.Y.Z` | the PS Vita only | the VPK |

All three share **one** version counter, as in `../mzm`: a number is used once, by whichever kind of tag needs it
(`vita-v0.5.0`, then `v0.5.1`, then `3ds-v0.5.2`). Each platform's updater takes the general tags and its own and
never sees the other's (`Update_TagVersion` in `RSDKv5/RSDK/Dev/CTR/UpdateManifest.cpp`; host test
`tools/update-manifest-test/run.sh`), so a Vita-only release is never offered to a 3DS and its notes never show there.
A platform's version numbers therefore have gaps; that is expected. `tools/version.sh` reads all three kinds.

A general release's notes are read on both consoles: say which platform a line is about when it is not both
("- Vita: ...").

3DS builds up to v0.4.13 only know `vX.Y.Z` tags (they skip the others) and look for `sonic-mania-3ds-vX.Y.Z.cia`:
the Vita's first beta took `vita-v0.5.0`, so the next 3DS release must be a general tag (`v0.5.1`) for them to hear
of it. (`vita-v0.4.14` is a tag without a release: its build failed in CI.)

- 3 to 6 short lines, each starting with `- `. Plain text for the player, in English, under ~2.5 KB. The updater
  draws it in a 42-column text view: no tables, links or images.
- A **stable** release lists everything since the previous *stable* tag, betas included. A **beta** lists only what
  is new since the previous tag.
- Written when the tag is made and merged before the tag exists.
