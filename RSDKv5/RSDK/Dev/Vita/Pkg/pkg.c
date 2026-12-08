/* From VSA (github.com/tinaut1986/VSA, src/pkg), the same author: the system installer for the Vita's updater and its helper. */
#include "pkg.h"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/promoterutil.h>
#include <psp2/sysmodule.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "PkgLog.h"
#include "sha1.h"

int pkg_read_file(const char *path, void **out)
{
    *out = NULL;
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0)
        return fd;
    int size = (int)sceIoLseek(fd, 0, SCE_SEEK_END);
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    void *buf = size > 0 ? malloc(size) : NULL;
    int n = buf ? sceIoRead(fd, buf, size) : -1;
    sceIoClose(fd);
    if (n != size) {
        free(buf);
        return -1;
    }
    *out = buf;
    return size;
}

int pkg_write_file(const char *path, const void *data, int size)
{
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0)
        return fd;
    int n = sceIoWrite(fd, data, size);
    sceIoClose(fd);
    return n == size ? 0 : -1;
}

int pkg_copy_file(const char *src, const char *dst)
{
    void *data;
    int size = pkg_read_file(src, &data);
    if (size < 0)
        return size;
    int ret = pkg_write_file(dst, data, size);
    free(data);
    return ret;
}

int pkg_remove_tree(const char *path)
{
    SceUID d = sceIoDopen(path);
    if (d < 0)
        return sceIoRemove(path); /* a file, or nothing there */
    SceIoDirent ent;
    char child[512];
    for (;;) {
        memset(&ent, 0, sizeof(ent));
        if (sceIoDread(d, &ent) <= 0)
            break;
        if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0)
            continue;
        snprintf(child, sizeof(child), "%s/%s", path, ent.d_name);
        if (SCE_S_ISDIR(ent.d_stat.st_mode))
            pkg_remove_tree(child);
        else
            sceIoRemove(child);
    }
    sceIoDclose(d);
    return sceIoRmdir(path);
}

/* ---- param.sfo ------------------------------------------------------------ */

static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

int pkg_sfo_string(const void *sfo, int size, const char *key, char *out, int out_size)
{
    const uint8_t *p = sfo;
    if (size < 0x14 || memcmp(p, "\0PSF", 4) != 0)
        return -1;
    uint32_t keys = le32(p + 0x08), data = le32(p + 0x0C), count = le32(p + 0x10);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = p + 0x14 + i * 16;
        if (e + 16 > p + size)
            return -1;
        uint32_t key_off = e[0] | e[1] << 8, len = le32(e + 4), data_off = le32(e + 12);
        if (keys + key_off >= (uint32_t)size || strcmp((const char *)p + keys + key_off, key) != 0)
            continue;
        if (data + data_off + len > (uint32_t)size)
            return -1;
        int n = (int)len < out_size ? (int)len : out_size - 1;
        memcpy(out, p + data + data_off, n);
        out[n] = '\0';
        return 0;
    }
    return -1;
}

int pkg_title_id(const char *dir, char *out, int out_size)
{
    char path[256];
    void *sfo;
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", dir);
    int size = pkg_read_file(path, &sfo);
    if (size < 0)
        return size;
    int ret = pkg_sfo_string(sfo, size, "TITLE_ID", out, out_size);
    free(sfo);
    return ret;
}

/* ---- head.bin ------------------------------------------------------------- */

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/* The 16-byte checksum used in package headers: SHA-1 of the data, its bytes
 * rearranged into a 64-byte block, SHA-1 of that block, first 16 bytes. */
static void pkg_digest(const uint8_t *data, uint32_t len, uint8_t out[16])
{
    uint8_t s[20], b[64], r[20];
    sha1(data, len, s);
    memset(b, 0, sizeof(b));
    memcpy(b + 0, s + 4, 8);
    memcpy(b + 8, s + 4, 8);
    memcpy(b + 16, s + 12, 4);
    b[20] = s[16];
    memcpy(b + 21, s + 1, 3);
    memcpy(b + 24, b + 16, 8);
    sha1(b, sizeof(b), r);
    memcpy(out, r, 16);
}

int pkg_make_head_bin(const char *dir, const char *template_path)
{
    char path[256], title[16], content[48];
    void *sfo;
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", dir);
    int sfo_size = pkg_read_file(path, &sfo);
    if (sfo_size < 0) {
        log_line("head.bin: no %s (0x%08X)", path, sfo_size);
        return -1;
    }
    int bad = pkg_sfo_string(sfo, sfo_size, "TITLE_ID", title, sizeof(title)) < 0 || strlen(title) != 9;
    if (pkg_sfo_string(sfo, sfo_size, "CONTENT_ID", content, sizeof(content)) < 0)
        content[0] = '\0';
    free(sfo);
    if (bad) {
        log_line("head.bin: bad TITLE_ID");
        return -1;
    }
    if (!content[0])
        snprintf(content, sizeof(content), "EP9000-%s_00-0000000000000000", title);

    uint8_t *head;
    int size = pkg_read_file(template_path, (void **)&head);
    if (size < 0x100) {
        log_line("head.bin: no template %s (0x%08X)", template_path, size);
        if (size >= 0)
            free(head);
        return -1;
    }

    /* Content ID: 48 bytes at 0x30. */
    memset(head + 0x30, 0, 48);
    memcpy(head + 0x30, content, strlen(content) < 48 ? strlen(content) : 48);

    /* Three checksums, in this order (the last one covers the first). */
    uint32_t len1 = be32(head + 0xD0);
    uint32_t meta_off = be32(head + 0x08), meta_len = be32(head + 0x10), out2 = be32(head + 0xD4);
    uint32_t len3 = be32(head + 0xE8);
    if (len1 + 16 > (uint32_t)size || meta_len < 64 || meta_off + meta_len > (uint32_t)size ||
        out2 + 16 > (uint32_t)size || len3 + 16 > (uint32_t)size) {
        log_line("head.bin: template layout not understood");
        free(head);
        return -1;
    }
    pkg_digest(head, len1, head + len1);
    pkg_digest(head + meta_off, meta_len - 64, head + out2);
    pkg_digest(head, len3, head + len3);

    snprintf(path, sizeof(path), "%s/sce_sys/package", dir);
    sceIoMkdir(path, 0777);
    snprintf(path, sizeof(path), "%s/sce_sys/package/head.bin", dir);
    int ret = pkg_write_file(path, head, size);
    free(head);
    return ret;
}

/* ---- promote -------------------------------------------------------------- */

/* The promoter runs on top of PAF, which needs these load arguments. */
static int load_paf(void)
{
    uint32_t args[6] = { 0x180000, 0xFFFFFFFF, 0xFFFFFFFF, 1, 0xFFFFFFFF, 0xFFFFFFFF };
    int result = -1;
    SceSysmoduleOpt opt = { 16, &result, { -1, -1 } };
    return sceSysmoduleLoadModuleInternalWithArg(SCE_SYSMODULE_INTERNAL_PAF, sizeof(args), args, &opt);
}

static void unload_paf(void)
{
    SceSysmoduleOpt opt;
    memset(&opt, 0, sizeof(opt));
    sceSysmoduleUnloadModuleInternalWithArg(SCE_SYSMODULE_INTERNAL_PAF, 0, NULL, &opt);
}

/* Loads PAF and the promoter, runs fn, unloads. */
static int with_promoter(int (*fn)(const void *), const void *arg)
{
    int ret = load_paf();
    if (ret < 0) {
        log_line("promoter: load PAF 0x%08X", ret);
        return ret;
    }
    ret = sceSysmoduleLoadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL);
    if (ret < 0) {
        log_line("promoter: load 0x%08X", ret);
        unload_paf();
        return ret;
    }
    ret = scePromoterUtilityInit();
    if (ret >= 0) {
        ret = fn(arg);
        scePromoterUtilityExit();
    } else {
        log_line("promoter: init 0x%08X", ret);
    }
    sceSysmoduleUnloadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL);
    unload_paf();
    return ret;
}

static int do_delete(const void *title)
{
    int ret = scePromoterUtilityDeletePkg((const char *)title);
    log_line("uninstall %s: 0x%08X", (const char *)title, ret);
    return ret;
}

int pkg_uninstall(const char *title_id)
{
    return with_promoter(do_delete, title_id);
}

static int do_exists(const void *title)
{
    int res = 0;
    int ret = scePromoterUtilityCheckExist((const char *)title, &res);
    return ret >= 0 ? 1 : 0;
}

int pkg_installed(const char *title_id)
{
    return with_promoter(do_exists, title_id) > 0;
}

int pkg_promote(const char *dir)
{
    int ret = load_paf();
    if (ret < 0) {
        log_line("promote: load PAF 0x%08X", ret);
        return ret;
    }
    ret = sceSysmoduleLoadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL);
    if (ret < 0) {
        log_line("promote: load promoter 0x%08X", ret);
        unload_paf();
        return ret;
    }
    ret = scePromoterUtilityInit();
    if (ret >= 0) {
        ret = scePromoterUtilityPromotePkgWithRif(dir, 1);
        log_line("promote %s: 0x%08X", dir, ret);
        scePromoterUtilityExit();
    } else {
        log_line("promote: init 0x%08X", ret);
    }
    sceSysmoduleUnloadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL);
    unload_paf();
    return ret;
}
