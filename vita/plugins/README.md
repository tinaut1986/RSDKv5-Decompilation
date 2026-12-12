# NoTrpDrm

`NoTrpDrm.suprx` is Rinnegatamante's NoTrpDrm v1.1, unchanged, from
<https://github.com/Rinnegatamante/NoTrpDrm/releases/tag/v.1.1>
(SHA-256 `b1860a0df2b74909bae2ec1d3cd4dd53a3ab0466d4da0d3d7e993eb4b64f8d27`). It is licensed under the
GNU Lesser General Public License v3.0; its source is in that repository.

The VPK carries it as `app0:plugins/NoTrpDrm.suprx`. When the trophies cannot be used, the game offers once to install
it (`RSDKv5/RSDK/Dev/Vita/VitaTrophies.cpp`): it copies it to `ur0:tai/` and adds it under `*main` in taiHEN's config
(`ux0:tai/config.txt` when there is one, `ur0:tai/config.txt` otherwise), keeping a copy of that file as
`config_pre_notrpdrm.txt` next to it.
