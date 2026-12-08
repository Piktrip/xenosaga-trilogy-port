/*
 * Xenosaga trilogy launcher: updates (update.c).
 *
 * The release list comes from GitHub's public API (one unauthenticated GET
 * with a generic User-Agent; nothing about the player is sent). A release is
 * downloaded with the bundled curl into <data>/versions/ as a ".partial" file,
 * checked against the size and SHA-256 GitHub lists for it, and only then
 * renamed to its own name. Switching versions copies one of those files next
 * to the running AppImage and renames it over it, after keeping a copy of the
 * one in use, so every version used here can be switched back to. Settings,
 * saves and add-ons live outside the AppImage and are never touched.
 */
#ifndef UPDATE_H
#define UPDATE_H

#include <stddef.h>

#define UP_MAX 40

typedef struct UpRelease {
    char tag[48];           /* v0.1.7 */
    char version[48];       /* 0.1.7 */
    char date[24];          /* 3 Dec 2026 */
    int prerelease;         /* Steam Deck test builds */
    char asset[160];        /* Xenosaga-Trilogy-0.1.7-4c5ef0a-x86_64.AppImage */
    char url[400];
    char sha256[65];        /* "" when GitHub gave none */
    long long size;
    char notes[1400];       /* release notes, Markdown taken out */
} UpRelease;

enum { UP_IDLE, UP_BUSY, UP_DONE, UP_FAILED };

/* data_dir: <data>/versions goes there; curl: the command (bundled wrapper);
 * appimage: the running AppImage ($APPIMAGE, "" when not run from one);
 * version / asset: this build's version and release file name. */
void up_init(const char *data_dir, const char *curl, const char *appimage, const char *version, const char *asset);

const char *up_version(void);       /* this build's version */
const char *up_appimage(void);      /* "" when not running from an AppImage */
int up_version_cmp(const char *a, const char *b);   /* <0, 0, >0; 0.1.5-decktest6 < 0.1.5 < 0.1.6 */

/* The release list: one background check at a time. */
void up_check_start(void);
int up_check_state(void);
const char *up_check_error(void);
int up_releases(const UpRelease **out);     /* newest version first */
/* The newest release newer than this build (test builds only when asked), or NULL. */
const UpRelease *up_newer(int with_tests);

/* Versions kept on this computer: the downloaded releases and the copies of
 * the ones used before. */
int up_have(const char *asset);
int up_local_list(char names[][160], int max);  /* newest file first */
const char *up_active(void);
void up_set_keep(const char *asset);  /* never pruned either (the version played behind this launcher) */
const char *up_path(const char *asset);   /* its file in <data>/versions (static buffer) */
int up_runnable(const char *asset);   /* kept, and an AppImage */
/* "0.1.5-decktest6" out of Xenosaga-Trilogy-0.1.5-decktest6-1a848cf-x86_64.AppImage */
void up_asset_version(const char *asset, char *out, size_t n);        /* in use after the next start (this build or the one switched to) */

/* Downloading one release. */
typedef struct UpDownload {
    int state;              /* UP_BUSY, UP_DONE, UP_FAILED (UP_IDLE: none) */
    long long done, total;
    char msg[300];
} UpDownload;
int up_download_start(const UpRelease *r);  /* 0 = started */
void up_download_status(UpDownload *s);
void up_download_cancel(void);
void up_download_forget(void);              /* back to UP_IDLE after a finished one */

/* Makes the kept version `asset` the AppImage that starts next time; the one
 * in use is kept first. 0 = done; msg says what happened either way. */
int up_activate(const char *asset, char *msg, size_t n);

#endif
