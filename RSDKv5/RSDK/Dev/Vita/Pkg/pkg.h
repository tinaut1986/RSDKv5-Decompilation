/* From VSA (github.com/tinaut1986/VSA, src/pkg), the same author: the system installer for the Vita's updater and its helper. */
#ifndef VSA_PKG_H
#define VSA_PKG_H

#ifdef __cplusplus
extern "C" {
#endif

/* Installing an extracted package folder with the system's own installer
 * ("promoter"), the way VitaShell installs VPKs.
 *
 * The folder holds the app's files (eboot.bin, sce_sys/param.sfo, ...). The
 * promoter also wants sce_sys/package/head.bin, a package header. It is made
 * from a template: the head.bin of an app that is already installed (VSA's
 * own, written when it was installed), with the content ID and the three
 * header checksums redone for the new package. On success the promoter moves
 * the folder into ux0:app/<TITLE_ID>. */

/* Reads a whole file into a malloc'd buffer. Returns its size, or < 0. */
int pkg_read_file(const char *path, void **out);
int pkg_write_file(const char *path, const void *data, int size);
int pkg_copy_file(const char *src, const char *dst);
/* Deletes a file or a folder with everything in it. */
int pkg_remove_tree(const char *path);

/* String value of a param.sfo key (TITLE_ID, CONTENT_ID, APP_VER, ...). */
int pkg_sfo_string(const void *sfo, int size, const char *key, char *out, int out_size);
/* TITLE_ID of dir/sce_sys/param.sfo. */
int pkg_title_id(const char *dir, char *out, int out_size);

int pkg_make_head_bin(const char *dir, const char *template_path);
/* Uninstalls an app with the system installer. */
int pkg_uninstall(const char *title_id);
/* 1 if an app with this TITLE_ID is installed. */
int pkg_installed(const char *title_id);
/* Synchronous install of dir. Returns the promoter's result (< 0 on error). */
int pkg_promote(const char *dir);

#ifdef __cplusplus
}
#endif

#endif
