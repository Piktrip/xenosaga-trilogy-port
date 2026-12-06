/*
 * Xenosaga trilogy PC ports: the settings launcher.
 *
 * One launcher for every episode: a game picker (Episode I, Episode II,
 * Episode III, still an early port), the disc image(s) of each game (remembered per
 * game), and the options. For Episode I it also finds the disc image,
 * copies the few loose files the game opens by name, converts the disc's
 * movies and streams into mods/Original once (convert.c), and shows the
 * options (renderer, fullscreen, widescreen, internal resolution). Launch
 * starts the game with them as environment variables. Gamepad (SDL game
 * controller), keyboard and mouse all work everywhere.
 *
 *   xenosaga-launcher [--auto] [--game=ep1|ep2|ep3] [disc.iso...] [-- game command...]
 *
 * --auto starts the last-played game at once with the saved settings when
 * nothing needs doing. The games are xenosaga1 / xenosaga2 next to the launcher
 * (XENO_LAUNCHER_BIN_DIR overrides); "-- loader args..." are put in front of
 * the game's path (the AppImage's own 32-bit loader).
 *
 * Saves: memory card 1 (memcard0) is shared by all episodes, like a real PS2
 * card; autosaves (autosaves/ep1, ep2, ep3) and Mod Options defaults
 * (ep1/mod-options.dat, ep2/...) are per game.
 *
 * Environment (all optional): XENO_PC_MODS_DIR (mods folder), XENO_PC_DATA_DIR
 * (saves, extracted files, logs), XENO_LAUNCHER_CONFIG_DIR (settings),
 * XENO_FFMPEG (the ffmpeg command), XENO_LAUNCHER_NOTE (a line shown under the
 * renderer choice, e.g. the AppImage's missing-32-bit-GL-driver hint).
 */
#include <SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "launcher.h"
#include "addons.h"
#include "mcimport.h"
#include "update.h"

#ifndef XL_VERSION
#define XL_VERSION "0.0.0-dev"
#endif
#ifndef XL_ASSET
#define XL_ASSET "Xenosaga-Trilogy-dev-x86_64.AppImage"
#endif

#define VW 1280
#define VH 720

/* ---- settings ---- */

typedef struct GameSet {
    int gl, widescreen, scale;
    int movies_disc;            /* Episode I: play the movies from the disc, no copy in mods/Original */
    char disc[2][LP_PATH];
} GameSet;

typedef struct Settings {
    int game;                   /* 0 = Episode I, 1 = Episode II (2 = III, not yet) */
    int fullscreen;
    /* updates.ini (its own file: older versions rewrite trilogy.ini without these) */
    int up_check;               /* look for a new version when the launcher opens */
    int up_tests;               /* list the Steam Deck test versions too */
    char up_play[160];          /* an older kept version whose game Launch starts ("" = this one) */
    GameSet g[3];
} Settings;

typedef struct GameInfo {
    const char *title, *roman, *id, *bin;
    int discs, available;
    const char *boot[2], *name[2];
} GameInfo;

static const GameInfo games[3] = {
    { "Episode I", "EPISODE I", "ep1", "xenosaga1", 1, 1, { "SLUS_204.69", NULL },
      { "Xenosaga Episode I (USA, SLUS-20469)", NULL } },
    { "Episode II", "EPISODE II", "ep2", "xenosaga2", 2, 1, { "SLUS_208.92", "SLUS_211.33" },
      { "Xenosaga Episode II disc 1 (USA, SLUS-20892)", "Xenosaga Episode II disc 2 (USA, SLUS-21133)" } },
    { "Episode III", "EPISODE III", "ep3", "xenosaga3", 2, 1, { "SLUS_213.89", "SLUS_214.17" },
      { "Xenosaga Episode III disc 1 (USA, SLUS-21389)", "Xenosaga Episode III disc 2 (USA, SLUS-21417)" } },
};

static Settings set;
#define G (set.g[set.game])
#define GI (games[set.game])
/* G.disc[disc_slot] of the old single-game launcher: the chosen game's first disc */
static char theatre_pak[LP_PATH];   /* XENO_PC_THEATRE_PAK at start-up (Episode I only) */
static char conf_dir[LP_PATH], conf_file[LP_PATH], data_dir[LP_PATH], mods_dir[LP_PATH], mods_root[LP_PATH];
static char extract_dir[LP_PATH], ffmpeg_cmd[LP_PATH], log_path[LP_PATH], exe_dir[LP_PATH], bin_dir[LP_PATH];

static void chomp(char *v)
{
    size_t n = strlen(v);

    while (n && (v[n - 1] == '\n' || v[n - 1] == '\r'))
        v[--n] = 0;
}

/* key=value; "ep2.disc1" style keys for the per-game settings. */
static void setting(const char *k, const char *v)
{
    if (!strcmp(k, "game")) {
        for (int i = 0; i < 3; i++)
            if (!strcmp(v, games[i].id) && games[i].available)
                set.game = i;
        return;
    }
    if (!strcmp(k, "fullscreen")) {
        set.fullscreen = atoi(v) != 0;
        return;
    }

    for (int i = 0; i < 3; i++) {
        size_t n = strlen(games[i].id);
        GameSet *g = &set.g[i];

        if (strncmp(k, games[i].id, n) || k[n] != '.')
            continue;
        k += n + 1;
        if (!strcmp(k, "renderer"))
            g->gl = strcmp(v, "software") != 0;
        else if (!strcmp(k, "widescreen"))
            g->widescreen = atoi(v) != 0;
        else if (!strcmp(k, "scale"))
            g->scale = atoi(v);
        else if (!strcmp(k, "movies"))
            g->movies_disc = !strcmp(v, "disc");
        else if (!strcmp(k, "disc1"))
            snprintf(g->disc[0], LP_PATH, "%s", v);
        else if (!strcmp(k, "disc2"))
            snprintf(g->disc[1], LP_PATH, "%s", v);
    }
}

static int read_ini(const char *path, const char *prefix)
{
    FILE *f = fopen(path, "r");
    char line[LP_PATH + 64], key[96];

    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');

        if (!eq)
            continue;
        *eq = 0;
        chomp(eq + 1);
        /* the Episode I launcher's launcher.ini: plain keys, disc= */
        if (prefix && !strcmp(line, "disc"))
            snprintf(key, sizeof(key), "%s.disc1", prefix);
        else if (prefix && strcmp(line, "fullscreen"))
            snprintf(key, sizeof(key), "%s.%s", prefix, line);
        else
            snprintf(key, sizeof(key), "%s", line);
        setting(key, eq + 1);
    }
    fclose(f);
    return 1;
}

static void load_settings(void)
{
    char p[LP_PATH + 64];

    memset(&set, 0, sizeof(set));
    set.fullscreen = 1;
    for (int i = 0; i < 3; i++) {
        set.g[i].gl = 1;
        set.g[i].widescreen = 1;
        set.g[i].scale = 0;     /* chosen from the display below */
    }
    if (read_ini(conf_file, NULL))
        return;
    /* first run of the trilogy launcher: take over the Episode I launcher's
     * settings (left in place, so an older AppImage still finds them) and the
     * Episode II test build's remembered discs */
    snprintf(p, sizeof(p), "%s%clauncher.ini", conf_dir, LP_SEP);
    read_ini(p, "ep1");
    {
        char d[LP_PATH], *slash;
        FILE *f;

        snprintf(d, sizeof(d), "%s", conf_dir);
        slash = strrchr(d, LP_SEP);
        if (slash) {
            snprintf(p, sizeof(p), "%.*s%cxenosaga2-pc%cdiscs", (int)(slash - d), d, LP_SEP, LP_SEP);
            if ((f = fopen(p, "r")) != NULL) {
                for (int k = 0; k < 2 && fgets(d, sizeof(d), f); k++) {
                    chomp(d);
                    if (lp_isfile(d))
                        snprintf(set.g[1].disc[k], LP_PATH, "%s", d);
                }
                fclose(f);
            }
        }
    }
}

/* Controller layout: the game's own setting (pc/src/pc_buttons.c), kept in
 * controller.txt in the data folder, which the Mod Options page also writes. */
static int pad_layout = -1;
static const char *const pad_ids[3] = { "ps", "xbox", "switch" };
static const char *const pad_names[3] = { "PlayStation", "Xbox", "Nintendo Switch" };

static void pad_path(char *out, size_t n)
{
    snprintf(out, n, "%s%ccontroller.txt", data_dir, LP_SEP);
}

static int pad_get(void)
{
    if (pad_layout < 0) {
        char path[LP_PATH + 32], line[32] = "";
        FILE *f;
        int i;

        pad_layout = 0;
        pad_path(path, sizeof(path));
        if ((f = fopen(path, "r")) != NULL) {
            if (fgets(line, sizeof(line), f))
                for (i = 0; i < 3; i++)
                    if (!strncmp(line, pad_ids[i], strlen(pad_ids[i])))
                        pad_layout = i;
            fclose(f);
        }
    }
    return pad_layout;
}

static void pad_save(void)
{
    char path[LP_PATH + 32];
    FILE *f;

    lp_mkdirs(data_dir);
    pad_path(path, sizeof(path));
    if ((f = fopen(path, "w")) != NULL) {
        fprintf(f, "%s\n", pad_ids[pad_get()]);
        fclose(f);
    }
}

static void save_settings(void)
{
    char tmp[LP_PATH + 8];
    FILE *f;

    lp_mkdirs(conf_dir);
    snprintf(tmp, sizeof(tmp), "%s.new", conf_file);
    if (!(f = fopen(tmp, "w")))
        return;
    fprintf(f, "game=%s\nfullscreen=%d\n", games[set.game].id, set.fullscreen);
    for (int i = 0; i < 3; i++) {
        const GameSet *g = &set.g[i];

        fprintf(f, "%s.renderer=%s\n%s.widescreen=%d\n%s.scale=%d\n%s.disc1=%s\n%s.disc2=%s\n", games[i].id,
                g->gl ? "gl" : "software", games[i].id, g->widescreen, games[i].id, g->scale, games[i].id,
                g->disc[0], games[i].id, g->disc[1]);
        if (i == 0)
            fprintf(f, "%s.movies=%s\n", games[i].id, g->movies_disc ? "disc" : "copy");
    }
    fclose(f);
    lp_replace(tmp, conf_file);
}

static int updates_off(void);

static void up_settings_path(char *out, size_t n)
{
    snprintf(out, n, "%s%cupdates.ini", conf_dir, LP_SEP);
}

static void load_up_settings(void)
{
    char p[LP_PATH + 32], line[300];
    FILE *f;

    set.up_check = 1;
    set.up_tests = 0;
    set.up_play[0] = 0;
    up_settings_path(p, sizeof(p));
    if (!(f = fopen(p, "r")))
        return;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');

        if (!eq)
            continue;
        *eq = 0;
        chomp(eq + 1);
        if (!strcmp(line, "check"))
            set.up_check = atoi(eq + 1) != 0;
        else if (!strcmp(line, "tests"))
            set.up_tests = atoi(eq + 1) != 0;
        else if (!strcmp(line, "play") && !strchr(eq + 1, '/') && eq[1] != '.')
            snprintf(set.up_play, sizeof(set.up_play), "%s", eq + 1);
    }
    fclose(f);
}

static void save_up_settings(void)
{
    char p[LP_PATH + 32], tmp[LP_PATH + 40];
    FILE *f;

    lp_mkdirs(conf_dir);
    up_settings_path(p, sizeof(p));
    snprintf(tmp, sizeof(tmp), "%s.new", p);
    if (!(f = fopen(tmp, "w")))
        return;
    fprintf(f, "check=%d\ntests=%d\nplay=%s\n", set.up_check, set.up_tests, set.up_play);
    fclose(f);
    lp_replace(tmp, p);
}

/* ---- drawing ---- */

static SDL_Window *win;
static SDL_Renderer *ren;
static float ui, ox, oy;        /* virtual 1280x720 -> window pixels */

typedef struct Col { Uint8 r, g, b, a; } Col;
static const Col C_TEXT = { 238, 242, 250, 255 }, C_DIM = { 169, 179, 200, 255 }, C_FAINT = { 111, 122, 145, 255 };
static Col C_ACCENT = { 98, 210, 255, 255 };    /* the chosen episode's colour (theme()) */
static Col C_ACCENT_INK = { 3, 20, 29, 255 };   /* text on an accent fill */
static const Col C_WARN = { 255, 191, 102, 255 }, C_BAD = { 255, 120, 120, 255 };
static const Col C_GOOD = { 123, 227, 162, 255 };
static const Col C_PANEL = { 10, 14, 24, 190 }, C_LINE = { 255, 255, 255, 31 };

/* ---- text: Inter and Cormorant Garamond, rasterized at the size they are
 * shown (stb_truetype), so every window size gets glyphs drawn 1:1. ---- */

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/stb_truetype.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "third_party/stb_image.h"
#pragma GCC diagnostic pop
#include "assets.h"

/* text()'s style argument: 0 Inter, 1 Inter SemiBold, 2 Inter Bold, 3 the title face */
enum { F_REG, F_SEMI, F_BOLD, F_TITLE, F_COUNT };
static stbtt_fontinfo fonts[F_COUNT];

typedef struct Glyph { unsigned int cp; short x, y, w, h, ox, oy; float adv; } Glyph;
typedef struct Face { int font, px; float scale; Glyph *g; int ng, cap; } Face;

#define ATLAS 2048
#define MAX_FACES 40
static Face faces[MAX_FACES];
static int nfaces;
static SDL_Texture *glyph_tex;
static int pack_x, pack_y, pack_row;    /* shelf packer in glyph_tex */
static float faces_ui;                  /* the ui scale the cache was made for */
static Uint8 coverage_lut[256];

static void fonts_init(void)
{
    static const unsigned char *const data[F_COUNT] = { asset_inter, asset_inter_semi, asset_inter_bold, asset_title };

    for (int i = 0; i < F_COUNT; i++)
        stbtt_InitFont(&fonts[i], data[i], stbtt_GetFontOffsetForIndex(data[i], 0));
    /* light text on a dark ground reads thin with linear coverage */
    for (int i = 0; i < 256; i++)
        coverage_lut[i] = (Uint8)(powf(i / 255.0f, 0.82f) * 255 + 0.5f);
}

static void faces_flush(void)
{
    for (int i = 0; i < nfaces; i++)
        free(faces[i].g);
    nfaces = 0;
    pack_x = pack_y = pack_row = 0;
    if (!glyph_tex) {
        glyph_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, ATLAS, ATLAS);
        SDL_SetTextureBlendMode(glyph_tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(glyph_tex, SDL_ScaleModeNearest);
    }
}

static Face *face(int font, float size)
{
    int px = (int)(size * (ui > 0 ? ui : 1) + 0.5f);

    if (px < 6)
        px = 6;
    if (ui != faces_ui) {               /* window resized: other pixel sizes now */
        faces_flush();
        faces_ui = ui;
    }
    for (int i = 0; i < nfaces; i++)
        if (faces[i].font == font && faces[i].px == px)
            return &faces[i];
    if (nfaces == MAX_FACES)
        faces_flush();
    faces[nfaces] = (Face){ font, px, stbtt_ScaleForMappingEmToPixels(&fonts[font], (float)px), NULL, 0, 0 };
    return &faces[nfaces++];
}

static const Glyph *glyph(Face *f, unsigned int cp)
{
    static Uint8 rgba[256 * 256 * 4], mono[256 * 256];
    const stbtt_fontinfo *fi = &fonts[f->font];
    int gi, adv, lsb, x0, y0, x1, y1, w, h;
    Glyph *g;

    for (int i = 0; i < f->ng; i++)
        if (f->g[i].cp == cp)
            return &f->g[i];
    gi = stbtt_FindGlyphIndex(fi, (int)cp);
    if (!gi && cp != ' ')
        gi = stbtt_FindGlyphIndex(fi, '?');
    if (f->ng == f->cap) {
        Glyph *n = realloc(f->g, sizeof(*n) * (f->cap ? f->cap * 2 : 64));

        if (!n)
            return NULL;
        f->g = n;
        f->cap = f->cap ? f->cap * 2 : 64;
    }
    g = &f->g[f->ng];
    stbtt_GetGlyphHMetrics(fi, gi, &adv, &lsb);
    stbtt_GetGlyphBitmapBox(fi, gi, f->scale, f->scale, &x0, &y0, &x1, &y1);
    w = x1 - x0;
    h = y1 - y0;
    *g = (Glyph){ cp, 0, 0, (short)w, (short)h, (short)x0, (short)y0, adv * f->scale };
    if (w > 0 && h > 0 && w <= 254 && h <= 254) {
        if (pack_x + w + 1 > ATLAS) {
            pack_x = 0;
            pack_y += pack_row + 1;
            pack_row = 0;
        }
        if (pack_y + h + 1 > ATLAS) {   /* full: start over (the caller's face stays valid) */
            for (int i = 0; i < nfaces; i++)
                faces[i].ng = 0;
            pack_x = pack_y = pack_row = 0;
            g = &f->g[0];
            *g = (Glyph){ cp, 0, 0, (short)w, (short)h, (short)x0, (short)y0, adv * f->scale };
        }
        stbtt_MakeGlyphBitmap(fi, mono, w, h, w, f->scale, f->scale, gi);
        for (int i = 0; i < w * h; i++) {
            rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = 255;
            rgba[4 * i + 3] = coverage_lut[mono[i]];
        }
        SDL_UpdateTexture(glyph_tex, &(SDL_Rect){ pack_x, pack_y, w, h }, rgba, w * 4);
        g->x = (short)pack_x;
        g->y = (short)pack_y;
        pack_x += w + 1;
        if (h > pack_row)
            pack_row = h;
    } else {
        g->w = g->h = 0;
    }
    return &f->g[f->ng++];
}

static unsigned int next_cp(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned int c = *p++;

    if (c >= 0xC0 && c < 0xE0 && *p) {
        c = (c & 0x1F) << 6 | (*p++ & 0x3F);
    } else if (c >= 0xE0 && c < 0xF0 && p[0] && p[1]) {
        c = (c & 0x0F) << 12 | (p[0] & 0x3F) << 6 | (p[1] & 0x3F);
        p += 2;
    }
    *s = (const char *)p;
    return c;
}

static int style_font(int bold) { return bold < 0 || bold >= F_COUNT ? F_REG : bold; }

/* Width of s at size (virtual pixels). */
static float text_w(const char *s, float size, int bold)
{
    Face *f = face(style_font(bold), size);
    float w = 0;

    while (*s) {
        const Glyph *g = glyph(f, next_cp(&s));

        if (g)
            w += g->adv;
    }
    return w / (ui > 0 ? ui : 1);
}

enum { LEFT, CENTER, RIGHT };

/* Draws s with its top at y (virtual); returns the width. The baseline sits
 * a little more than one em below y, as the Noto atlas of the old launcher
 * placed it, so every screen keeps its layout. */
static float text(float x, float y, float size, int bold, Col c, int align, const char *s)
{
    int font = style_font(bold);
    Face *f = face(font, size);
    float w = text_w(s, size, bold), pen, base;

    if (align == CENTER)
        x -= w / 2;
    else if (align == RIGHT)
        x -= w;
    pen = ox + x * ui;
    base = floorf(oy + (y + size * (font == F_TITLE ? 0.92f : 1.0f)) * ui + 0.5f);
    SDL_SetTextureColorMod(glyph_tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(glyph_tex, c.a);
    while (*s) {
        const Glyph *g = glyph(f, next_cp(&s));

        if (!g)
            continue;
        if (g->w > 0) {
            SDL_Rect src = { g->x, g->y, g->w, g->h };
            SDL_Rect dst = { (int)floorf(pen + 0.5f) + g->ox, (int)base + g->oy, g->w, g->h };

            SDL_RenderCopy(ren, glyph_tex, &src, &dst);
        }
        pen += g->adv;
    }
    return w;
}

/* ---- pictures: the episodes' key art, and a blurred copy for the screens
 * behind the start page ---- */

static SDL_Texture *art[3], *art_blur[3];
static int art_w[3], art_h[3];
static int bg_home;             /* background() draws the start page's sharp key art */

static void box_blur(Uint8 *p, int w, int h, int r)
{
    Uint8 *tmp = malloc((size_t)w * h * 3);

    if (!tmp)
        return;
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++)                     /* rows into tmp */
            for (int c = 0; c < 3; c++) {
                int sum = 0;

                for (int x = -r; x <= r; x++)
                    sum += p[(y * w + (x < 0 ? 0 : x >= w ? w - 1 : x)) * 3 + c];
                for (int x = 0; x < w; x++) {
                    int a = x - r, b = x + r + 1;

                    tmp[(y * w + x) * 3 + c] = (Uint8)(sum / (2 * r + 1));
                    sum += p[(y * w + (b >= w ? w - 1 : b)) * 3 + c] - p[(y * w + (a < 0 ? 0 : a)) * 3 + c];
                }
            }
        for (int x = 0; x < w; x++)                     /* columns back into p */
            for (int c = 0; c < 3; c++) {
                int sum = 0;

                for (int y = -r; y <= r; y++)
                    sum += tmp[((y < 0 ? 0 : y >= h ? h - 1 : y) * w + x) * 3 + c];
                for (int y = 0; y < h; y++) {
                    int a = y - r, b = y + r + 1;

                    p[(y * w + x) * 3 + c] = (Uint8)(sum / (2 * r + 1));
                    sum += tmp[((b >= h ? h - 1 : b) * w + x) * 3 + c] - tmp[((a < 0 ? 0 : a) * w + x) * 3 + c];
                }
            }
    }
    free(tmp);
}

static void art_init(void)
{
    static const unsigned char *const data[3] = { asset_art_ep1, asset_art_ep2, asset_art_ep3 };
    static const int len[3] = { asset_art_ep1_len, asset_art_ep2_len, asset_art_ep3_len };

    for (int i = 0; i < 3; i++) {
        int w, h, n;
        Uint8 *p = stbi_load_from_memory(data[i], len[i], &w, &h, &n, 3);

        if (!p)
            continue;
        if (!games[i].available)        /* an episode still to come: faded */
            for (int k = 0; k < w * h; k++) {
                Uint8 *q = p + 3 * k;
                int l = (q[0] * 3 + q[1] * 6 + q[2]) / 10;

                for (int c = 0; c < 3; c++)
                    q[c] = (Uint8)((q[c] * 35 + l * 65) / 100 * 85 / 100);
            }
        art[i] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STATIC, w, h);
        if (art[i]) {
            SDL_UpdateTexture(art[i], NULL, p, w * 3);
            SDL_SetTextureScaleMode(art[i], SDL_ScaleModeBest);
        }
        art_w[i] = w;
        art_h[i] = h;
        {   /* quarter size, blurred: drawn stretched it stays smooth */
            int bw = w / 4, bh = h / 4;
            Uint8 *b = malloc((size_t)bw * bh * 3);

            if (b) {
                for (int y = 0; y < bh; y++)
                    for (int x = 0; x < bw; x++)
                        for (int c = 0; c < 3; c++) {
                            int s = 0;

                            for (int yy = 0; yy < 4; yy++)
                                for (int xx = 0; xx < 4; xx++)
                                    s += p[((y * 4 + yy) * w + x * 4 + xx) * 3 + c];
                            b[(y * bw + x) * 3 + c] = (Uint8)(s / 16);
                        }
                box_blur(b, bw, bh, 6);
                art_blur[i] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STATIC, bw, bh);
                if (art_blur[i]) {
                    SDL_UpdateTexture(art_blur[i], NULL, b, bw * 3);
                    SDL_SetTextureScaleMode(art_blur[i], SDL_ScaleModeBest);
                }
                free(b);
            }
        }
        stbi_image_free(p);
    }
}

/* The chosen episode's accent colour. */
static void theme(void);

/* Word-wrapped text in a column of width w; returns the height used. */
static float wrap_max_y = 1e9f;    /* text_wrap stops above this line (long release notes) */
static int wrap_dry;             /* text_wrap only measures */

/* Wraps at spaces, or after a '/' (paths), or anywhere in a word too long for the line. */
static float text_wrap(float x, float y, float w, float size, Col c, const char *s)
{
    char line[512];
    float y0 = y, lh = size * 1.35f;

    while (*s && y + lh <= wrap_max_y) {
        int n = 0, cut = -1;

        while (s[n] && s[n] != '\n' && n < (int)sizeof(line) - 1) {
            line[n] = s[n];
            line[n + 1] = 0;
            if (n > 0 && text_w(line, size, 0) > w) {
                if (cut <= 0)
                    cut = n;            /* nothing to break at: break here */
                n = cut;
                break;
            }
            if (s[n] == ' ')
                cut = n;
            else if (s[n] == '/' && n > 0)
                cut = n + 1;
            n++;
        }
        line[n] = 0;
        if (!wrap_dry)
            text(x, y, size, 0, c, LEFT, line);
        y += lh;
        s += n;
        if (*s == '\n' || *s == ' ')
            s++;
    }
    return y - y0;
}

static void fill(float x, float y, float w, float h, Col c)
{
    SDL_FRect r = { ox + x * ui, oy + y * ui, w * ui, h * ui };

    SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
    SDL_RenderFillRectF(ren, &r);
}

static void tri(float x, float y, float s, int right, Col c)
{
    SDL_Vertex v[3];
    SDL_Color col = { c.r, c.g, c.b, c.a };
    float d = right ? 1 : -1;

    v[0].position.x = ox + (x - d * s * 0.5f) * ui;
    v[0].position.y = oy + (y - s * 0.6f) * ui;
    v[1].position.x = ox + (x - d * s * 0.5f) * ui;
    v[1].position.y = oy + (y + s * 0.6f) * ui;
    v[2].position.x = ox + (x + d * s * 0.5f) * ui;
    v[2].position.y = oy + y * ui;
    for (int i = 0; i < 3; i++) {
        v[i].color = col;
        v[i].tex_coord.x = v[i].tex_coord.y = 0;
    }
    SDL_RenderGeometry(ren, NULL, v, 3, NULL, 0);
}

static void disc_shape(float cx, float cy, float r, Col c)
{
    /* a filled circle (button glyphs) */
    SDL_Vertex v[3 * 24];
    SDL_Color col = { c.r, c.g, c.b, c.a };

    for (int i = 0; i < 24; i++) {
        float a0 = (float)i / 24 * 6.2831853f, a1 = (float)(i + 1) / 24 * 6.2831853f;

        v[3 * i].position.x = ox + cx * ui;
        v[3 * i].position.y = oy + cy * ui;
        v[3 * i + 1].position.x = ox + (cx + cosf(a0) * r) * ui;
        v[3 * i + 1].position.y = oy + (cy + sinf(a0) * r) * ui;
        v[3 * i + 2].position.x = ox + (cx + cosf(a1) * r) * ui;
        v[3 * i + 2].position.y = oy + (cy + sinf(a1) * r) * ui;
        for (int k = 0; k < 3; k++) {
            v[3 * i + k].color = col;
            v[3 * i + k].tex_coord.x = v[3 * i + k].tex_coord.y = 0;
        }
    }
    SDL_RenderGeometry(ren, NULL, v, 72, NULL, 0);
}

/* A rounded rectangle's outline, clockwise from the top-left corner's start:
 * 4 corners of RR_SEG + 1 points each. */
#define RR_SEG 6
static int rr_path(float x, float y, float w, float h, float r, SDL_FPoint *p)
{
    static const float cx[4] = { 0, 1, 1, 0 }, cy[4] = { 0, 0, 1, 1 };
    int n = 0;

    if (r > w / 2)
        r = w / 2;
    if (r > h / 2)
        r = h / 2;
    if (r < 0)
        r = 0;
    for (int k = 0; k < 4; k++) {
        float ccx = x + (cx[k] ? w - r : r), ccy = y + (cy[k] ? h - r : r);
        float a0 = 3.14159265f * (1.0f + 0.5f * k);

        for (int i = 0; i <= RR_SEG; i++) {
            float a = a0 + 1.5707963f * i / RR_SEG;

            p[n].x = ox + (ccx + cosf(a) * r) * ui;
            p[n].y = oy + (ccy + sinf(a) * r) * ui;
            n++;
        }
    }
    return n;
}

static void vtx(SDL_Vertex *v, SDL_FPoint p, Col c)
{
    v->position = p;
    v->color = (SDL_Color){ c.r, c.g, c.b, c.a };
    v->tex_coord.x = v->tex_coord.y = 0;
}

static void rfill(float x, float y, float w, float h, float r, Col c)
{
    SDL_FPoint p[4 * (RR_SEG + 1)];
    SDL_Vertex v[3 * 4 * (RR_SEG + 1)];
    SDL_FPoint mid = { ox + (x + w / 2) * ui, oy + (y + h / 2) * ui };
    int n = rr_path(x, y, w, h, r, p), k = 0;

    for (int i = 0; i < n; i++) {
        vtx(&v[k++], mid, c);
        vtx(&v[k++], p[i], c);
        vtx(&v[k++], p[(i + 1) % n], c);
    }
    SDL_RenderGeometry(ren, NULL, v, k, NULL, 0);
}

/* An outline t thick, drawn outside the rectangle (focus rings). */
static void rring(float x, float y, float w, float h, float r, float t, Col c)
{
    SDL_FPoint a[4 * (RR_SEG + 1)], b[4 * (RR_SEG + 1)];
    SDL_Vertex v[6 * 4 * (RR_SEG + 1)];
    int n = rr_path(x - t, y - t, w + 2 * t, h + 2 * t, r + t, a), k = 0;

    rr_path(x, y, w, h, r, b);
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;

        vtx(&v[k++], a[i], c);
        vtx(&v[k++], a[j], c);
        vtx(&v[k++], b[i], c);
        vtx(&v[k++], b[i], c);
        vtx(&v[k++], a[j], c);
        vtx(&v[k++], b[j], c);
    }
    SDL_RenderGeometry(ren, NULL, v, k, NULL, 0);
}

/* A rectangle in window pixels from colour a to colour b, left to right
 * (vertical = 0) or top to bottom. */
static void grad_px(float x, float y, float w, float h, Col a, Col b, int vertical)
{
    SDL_Vertex v[4];
    int idx[6] = { 0, 1, 2, 2, 1, 3 };

    vtx(&v[0], (SDL_FPoint){ x, y }, a);
    vtx(&v[1], (SDL_FPoint){ x + w, y }, vertical ? a : b);
    vtx(&v[2], (SDL_FPoint){ x, y + h }, vertical ? b : a);
    vtx(&v[3], (SDL_FPoint){ x + w, y + h }, b);
    SDL_RenderGeometry(ren, NULL, v, 4, idx, 6);
}

/* The panels and focus of the new look. */
static void panel(float x, float y, float w, float h)
{
    rfill(x, y, w, h, 14, C_PANEL);
    rring(x, y, w, h, 14, 1.0f / (ui > 0 ? ui : 1), C_LINE);
}

static void focus_ring(float x, float y, float w, float h, float r)
{
    rring(x, y, w, h, r, 2.5f, C_ACCENT);
}

/* The selection of a list row (every screen's lists). */
static void sel_bar(float x, float y, float w, float h)
{
    rfill(x, y, w, h, 10, (Col){ 255, 255, 255, 26 });
    focus_ring(x, y, w, h, 10);
}

static void art_cover(SDL_Texture *t, int tw, int th, int w, int h)
{
    float s = (float)w / tw > (float)h / th ? (float)w / tw : (float)h / th;
    SDL_FRect d = { 0, 0, tw * s, th * s };

    d.x = (w - d.w) * 0.70f;            /* keep the subject, right of centre, in view */
    d.y = (h - d.h) * 0.5f;
    SDL_RenderCopyF(ren, t, NULL, &d);
}

static void background(void)
{
    int w, h, g = set.game;

    theme();
    SDL_GetRendererOutputSize(ren, &w, &h);
    ui = (float)w / VW < (float)h / VH ? (float)w / VW : (float)h / VH;
    ox = (w - VW * ui) / 2;
    oy = (h - VH * ui) / 2;
    SDL_SetRenderDrawColor(ren, 5, 7, 13, 255);
    SDL_RenderClear(ren);
    if (bg_home && art[g]) {
        Col dark = { 4, 6, 12, 245 }, mid = { 4, 6, 12, 200 }, clear = { 4, 6, 12, 0 };

        art_cover(art[g], art_w[g], art_h[g], w, h);
        /* the left third stays quiet for the text, the bottom for the tiles and hints */
        grad_px(0, 0, w * 0.36f, h, dark, mid, 0);
        grad_px(w * 0.36f, 0, w * 0.30f + 1, h, mid, clear, 0);
        grad_px(0, h * 0.62f, w, h * 0.38f + 1, (Col){ 4, 6, 12, 0 }, (Col){ 4, 6, 12, 235 }, 1);
    } else if (art_blur[g]) {
        art_cover(art_blur[g], art_w[g] / 4, art_h[g] / 4, w, h);
        SDL_SetRenderDrawColor(ren, 4, 6, 12, 200);
        SDL_RenderFillRect(ren, NULL);
    }
    bg_home = 0;                        /* one frame at a time: the start page asks each frame */
}

static void theme(void)
{
    static const Col acc[3] = { { 98, 210, 255, 255 }, { 255, 138, 76, 255 }, { 232, 207, 148, 255 } };
    static const Col ink[3] = { { 3, 20, 29, 255 }, { 31, 10, 2, 255 }, { 29, 22, 6, 255 } };

    C_ACCENT = acc[set.game];
    C_ACCENT_INK = ink[set.game];
}

/* ---- input ---- */

enum { A_NONE, A_UP, A_DOWN, A_LEFT, A_RIGHT, A_OK, A_BACK, A_START, A_QUIT };
static int using_pad;           /* last input came from a gamepad: show its buttons */
enum { PAD_XBOX, PAD_PS, PAD_SWITCH };
static int pad_kind;            /* the last controller used: its button pictures */
static int shoulder;            /* the last Left/Right came from LB/RB, Q/E or Page Up/Down */
static char dropped_file[LP_PATH];  /* a file dropped on the window (add-on pack) */

typedef struct Hit { SDL_FRect r; int row; } Hit;
static Hit hits[64];
static int nhits;
static int mouse_row = -1, mouse_side;  /* side: -1 left part of a value row, +1 right */

static void hit(float x, float y, float w, float h, int row)
{
    if (nhits < 64) {
        hits[nhits].r.x = ox + x * ui;
        hits[nhits].r.y = oy + y * ui;
        hits[nhits].r.w = w * ui;
        hits[nhits].r.h = h * ui;
        hits[nhits++].row = row;
    }
}

static int hit_at(int mx, int my, int *side)
{
    for (int i = 0; i < nhits; i++) {
        SDL_FRect *r = &hits[i].r;

        if (mx >= r->x && mx < r->x + r->w && my >= r->y && my < r->y + r->h) {
            *side = mx < r->x + r->w * 0.62f ? 0 : (mx < r->x + r->w * 0.81f ? -1 : 1);
            return hits[i].row;
        }
    }
    return -1;
}

static SDL_GameController *pads[8];
static int held_dir;            /* A_UP.. held on a pad (d-pad or stick) */
static Uint32 held_next;

static void open_pad(int index)
{
    for (int i = 0; i < 8; i++)
        if (!pads[i]) {
            pads[i] = SDL_GameControllerOpen(index);
            return;
        }
}

static int stick_dir(void)
{
    for (int i = 0; i < 8; i++) {
        int x, y;

        if (!pads[i])
            continue;
        x = SDL_GameControllerGetAxis(pads[i], SDL_CONTROLLER_AXIS_LEFTX);
        y = SDL_GameControllerGetAxis(pads[i], SDL_CONTROLLER_AXIS_LEFTY);
        if (abs(y) > 20000 && abs(y) > abs(x))
            return y < 0 ? A_UP : A_DOWN;
        if (abs(x) > 20000)
            return x < 0 ? A_LEFT : A_RIGHT;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_UP))
            return A_UP;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_DOWN))
            return A_DOWN;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_LEFT))
            return A_LEFT;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_RIGHT))
            return A_RIGHT;
    }
    return A_NONE;
}

static void toggle_fullscreen(void);

/* Next action, or A_NONE after waiting up to timeout ms. Mouse clicks come
 * back as A_OK / A_LEFT / A_RIGHT with mouse_row set. */
static int script_action(void);

static int poll_action_once(int timeout);

/* Quitting sticks: every screen then sees A_QUIT until the launcher is out
 * of all of them, whichever of them would only have closed itself. */
static int poll_action(int timeout)
{
    static int quitting;
    int a;

    if (quitting) {
        SDL_Delay(10);
        return A_QUIT;
    }
    a = poll_action_once(timeout);
    quitting = a == A_QUIT;
    return a;
}

static int poll_action_once(int timeout)
{
    SDL_Event e;
    Uint32 now;
    int d;

    shoulder = 0;
    d = script_action();
    if (d >= 0) {
        SDL_Delay(d == A_NONE ? 300 : 30);
        while (SDL_PollEvent(&e))
            ;
        return d;
    }

    if (held_dir != A_NONE && timeout > 30)
        timeout = 30;           /* a held direction repeats without new events */
    if (SDL_WaitEventTimeout(&e, timeout)) {
        do {
            switch (e.type) {
            case SDL_QUIT:
                return A_QUIT;
            case SDL_DROPFILE:
                if (e.drop.file) {
                    snprintf(dropped_file, sizeof(dropped_file), "%s", e.drop.file);
                    SDL_free(e.drop.file);
                }
                return A_NONE;
            case SDL_CONTROLLERDEVICEADDED:
                open_pad(e.cdevice.which);
                break;
            case SDL_CONTROLLERDEVICEREMOVED:
                for (int i = 0; i < 8; i++)
                    if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == e.cdevice.which) {
                        SDL_GameControllerClose(pads[i]);
                        pads[i] = NULL;
                    }
                break;
            case SDL_CONTROLLERBUTTONDOWN: {
                SDL_GameController *gc = SDL_GameControllerFromInstanceID(e.cbutton.which);
                SDL_GameControllerType t = gc ? SDL_GameControllerGetType(gc) : SDL_CONTROLLER_TYPE_UNKNOWN;

                using_pad = 1;
                pad_kind = t == SDL_CONTROLLER_TYPE_PS3 || t == SDL_CONTROLLER_TYPE_PS4 || t == SDL_CONTROLLER_TYPE_PS5
                               ? PAD_PS
                           : t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO ? PAD_SWITCH : PAD_XBOX;
                switch (e.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_A: return A_OK;
                case SDL_CONTROLLER_BUTTON_B: return A_BACK;
                case SDL_CONTROLLER_BUTTON_START: return A_START;
                case SDL_CONTROLLER_BUTTON_DPAD_UP: held_dir = A_UP; held_next = SDL_GetTicks() + 400; return A_UP;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: held_dir = A_DOWN; held_next = SDL_GetTicks() + 400; return A_DOWN;
                case SDL_CONTROLLER_BUTTON_DPAD_LEFT: held_dir = A_LEFT; held_next = SDL_GetTicks() + 400; return A_LEFT;
                case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: held_dir = A_RIGHT; held_next = SDL_GetTicks() + 400; return A_RIGHT;
                case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: shoulder = -1; return A_LEFT;
                case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: shoulder = 1; return A_RIGHT;
                }
                break;
            }
            case SDL_CONTROLLERAXISMOTION:
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX || e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
                    d = stick_dir();
                    if (d != held_dir) {
                        held_dir = d;
                        held_next = SDL_GetTicks() + 400;
                        if (d != A_NONE) {
                            using_pad = 1;
                            return d;
                        }
                    }
                }
                break;
            case SDL_KEYDOWN:
                using_pad = 0;
                switch (e.key.keysym.sym) {
                case SDLK_UP: case SDLK_w: return A_UP;
                case SDLK_DOWN: case SDLK_s: return A_DOWN;
                case SDLK_LEFT: case SDLK_a: return A_LEFT;
                case SDLK_RIGHT: case SDLK_d: return A_RIGHT;
                case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                    if (e.key.keysym.sym == SDLK_RETURN && (e.key.keysym.mod & KMOD_ALT)) {
                        toggle_fullscreen();
                        return A_NONE;
                    }
                    return A_OK;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: return A_BACK;
                case SDLK_q: case SDLK_PAGEUP: shoulder = -1; return A_LEFT;
                case SDLK_e: case SDLK_PAGEDOWN: shoulder = 1; return A_RIGHT;
                case SDLK_F11: toggle_fullscreen(); return A_NONE;
                }
                break;
            case SDL_MOUSEMOTION: {
                int side, r = hit_at(e.motion.x, e.motion.y, &side);

                using_pad = 0;
                if (r >= 0) {
                    mouse_row = r;
                    return A_NONE;
                }
                break;
            }
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    int r = hit_at(e.button.x, e.button.y, &mouse_side);

                    using_pad = 0;
                    if (r >= 0) {
                        mouse_row = r;
                        return mouse_side < 0 ? A_LEFT : mouse_side > 0 ? A_RIGHT : A_OK;
                    }
                } else if (e.button.button == SDL_BUTTON_RIGHT) {
                    return A_BACK;
                }
                break;
            case SDL_MOUSEWHEEL:
                using_pad = 0;
                return e.wheel.y > 0 ? A_UP : A_DOWN;
            case SDL_WINDOWEVENT:
                return A_NONE;          /* redraw */
            }
        } while (SDL_PollEvent(&e));
    }
    now = SDL_GetTicks();
    if (held_dir != A_NONE) {
        if (stick_dir() != held_dir) {
            held_dir = A_NONE;
        } else if ((Sint32)(now - held_next) >= 0) {
            held_next = now + 110;
            return held_dir;
        }
    }
    return A_NONE;
}

static void toggle_fullscreen(void)
{
    set.fullscreen = !set.fullscreen;
    SDL_SetWindowFullscreen(win, set.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

#define ROW_X 72
#define ROW_W 700

/* ---- the controller's buttons in the hint bar ---- */

static const char *footer_lr;   /* LB/RB label in the hint bar, NULL = none */

/* A button picture centred at cx, cy (virtual); kind: 0 confirm, 1 back,
 * 2 start, 3 previous, 4 next. Returns its width. */
static float button_glyph(float x, float cy, int kind)
{
    static const char *const keys[5] = { "Enter", "Esc", "Enter", "Q", "E" };
    static const char *const xb[5] = { "A", "B", "\xe2\x89\xa1", "LB", "RB" };
    static const char *const ps[5] = { "", "", "Options", "L1", "R1" };
    static const char *const sw[5] = { "B", "A", "+", "L", "R" };
    Col cap = { 255, 255, 255, 40 };
    const char *k;
    float w;

    if (!using_pad) {
        k = keys[kind];
        w = text_w(k, 14, 1) + 16;
        if (w < 28)
            w = 28;
        rfill(x, cy - 13, w, 26, 6, cap);
        text(x + w / 2, cy - 9, 14, 1, C_TEXT, CENTER, k);
        return w;
    }
    k = pad_kind == PAD_PS ? ps[kind] : pad_kind == PAD_SWITCH ? sw[kind] : xb[kind];
    if (kind <= 1) {            /* face buttons: a round cap */
        rfill(x, cy - 13, 26, 26, 13, cap);
        if (pad_kind == PAD_PS && kind == 0) {
            text(x + 13, cy - 13, 22, 1, C_TEXT, CENTER, "\xc3\x97");
        } else if (pad_kind == PAD_PS) {
            rring(x + 8, cy - 5, 10, 10, 5, 2, C_TEXT);
        } else {
            text(x + 13, cy - 9, 14, 2, C_TEXT, CENTER, k);
        }
        return 26;
    }
    if (kind == 2 && pad_kind == PAD_XBOX) {    /* the Menu button: three lines */
        rfill(x, cy - 13, 26, 26, 13, cap);
        for (int i = -1; i <= 1; i++)
            rfill(x + 8, cy - 1 + i * 4.5f, 10, 2, 1, C_TEXT);
        return 26;
    }
    w = text_w(k, 13, 2) + 14;
    rfill(x, cy - 13, w, 26, 6, cap);
    text(x + w / 2, cy - 8, 13, 2, C_TEXT, CENTER, k);
    return w;
}

/* The hint bar: the buttons that do something here. */
static void footer(const char *ok, const char *back, const char *start)
{
    float x = ROW_X, cy = VH - 28;
    struct { int kind; const char *label; } b[5] = { { 0, ok }, { 1, back }, { 3, footer_lr }, { 2, start } };

    {   /* the bar spans the window, also beside the 16:9 area */
        int ww, wh;
        SDL_FRect bar;

        SDL_GetRendererOutputSize(ren, &ww, &wh);
        bar = (SDL_FRect){ 0, oy + (VH - 56) * ui, (float)ww, wh - (oy + (VH - 56) * ui) };
        SDL_SetRenderDrawColor(ren, 4, 6, 12, 150);
        SDL_RenderFillRectF(ren, &bar);
        bar.h = 1;
        SDL_SetRenderDrawColor(ren, C_LINE.r, C_LINE.g, C_LINE.b, C_LINE.a);
        SDL_RenderFillRectF(ren, &bar);
    }
    for (int i = 0; i < 4; i++) {
        if (!b[i].label)
            continue;
        if (b[i].kind == 2 && !using_pad)
            continue;           /* Start has no key of its own */
        x += button_glyph(x, cy, b[i].kind) + 4;
        if (b[i].kind == 3)
            x += button_glyph(x, cy, 4) + 4;
        x += 6;
        text(x, cy - 10, 16, 0, C_DIM, LEFT, b[i].label);
        x += text_w(b[i].label, 16, 0) + 28;
    }
}

static void header(const char *sub)
{
    char t[64];

    snprintf(t, sizeof(t), "Xenosaga %s", GI.title);
    text(ROW_X, 34, 46, F_TITLE, C_TEXT, LEFT, t);
    text(ROW_X + 2, 92, 17, 0, C_DIM, LEFT, sub);
}

/* Testing: XENO_LAUNCHER_SHOT_DIR=<dir> saves every shown frame as
 * <dir>/launcher-NNNN.bmp; XENO_LAUNCHER_SCRIPT="down,down,ok,..." feeds
 * actions (up down left right ok back start wait) one per frame. */
static int shot_n;

static void present(void)
{
    const char *dir = getenv("XENO_LAUNCHER_SHOT_DIR");

    if (dir && *dir) {
        int w, h;
        SDL_Surface *s;

        SDL_GetRendererOutputSize(ren, &w, &h);
        s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
        if (s && SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch) == 0) {
            char p[LP_PATH];

            snprintf(p, sizeof(p), "%s/launcher-%04d.bmp", dir, shot_n++);
            SDL_SaveBMP(s, p);
        }
        SDL_FreeSurface(s);
    }
    SDL_RenderPresent(ren);
}

static char script_word[32];    /* the last token script_action read (ct_capture: pad:/key:) */

static int script_action(void)
{
    static const char *pos;
    static const struct { const char *name; int act; } names[] = {
        { "up", A_UP }, { "down", A_DOWN }, { "left", A_LEFT }, { "right", A_RIGHT }, { "ok", A_OK },
        { "back", A_BACK }, { "start", A_START }, { "wait", A_NONE }, { "quit", A_QUIT } };
    char word[32];
    int n = 0;

    if (!pos)
        pos = getenv("XENO_LAUNCHER_SCRIPT");
    if (!pos || !*pos)
        return -1;
    while (*pos && *pos != ',' && n < 31)
        word[n++] = *pos++;
    word[n] = 0;
    snprintf(script_word, sizeof(script_word), "%s", word);
    if (*pos == ',')
        pos++;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcmp(word, names[i].name))
            return names[i].act;
    /* testing the shoulder buttons and each controller's button pictures */
    if (!strcmp(word, "lb") || !strcmp(word, "rb")) {
        shoulder = word[0] == 'l' ? -1 : 1;
        return shoulder < 0 ? A_LEFT : A_RIGHT;
    }
    if (!strcmp(word, "xbox") || !strcmp(word, "ps") || !strcmp(word, "switch")) {
        using_pad = 1;
        pad_kind = word[0] == 'x' ? PAD_XBOX : word[0] == 'p' ? PAD_PS : PAD_SWITCH;
    }
    return A_NONE;
}

/* ---- the disc ---- */

static int disc_ok_for(int game, int slot, const char *path, char *err, size_t errsize)
{
    Disc d;

    disc_expect_file = games[game].boot[slot];
    disc_expect_name = games[game].name[slot];
    if (!path[0]) {
        snprintf(err, errsize, "No disc image chosen yet.");
        return 0;
    }
    if (disc_open(&d, path, err, errsize) != 0)
        return 0;
    disc_close(&d);
    return 1;
}

static int disc_slot;           /* the disc being chosen: 0 = disc 1, 1 = disc 2 */

static int disc_ok(const char *path, char *err, size_t errsize)
{
    return disc_ok_for(set.game, disc_slot, path, err, errsize);
}

static const char *base_name(const char *p)
{
    const char *b = p;

    for (; *p; p++)
        if (*p == '/' || *p == '\\')
            b = p + 1;
    return b;
}

static int has_iso_ext(const char *name)
{
    size_t n = strlen(name);

    return n > 4 && (name[n - 4] == '.') && tolower((unsigned char)name[n - 3]) == 'i' &&
           tolower((unsigned char)name[n - 2]) == 's' && tolower((unsigned char)name[n - 1]) == 'o';
}

static char cands[8][LP_PATH];
static int ncands;

static void scan_dir(const char *dir, int depth)
{
    LpDirEnt *e;
    int n = lp_list_dir(dir, &e);
    char path[LP_PATH], err[128];

    for (int i = 0; i < n && ncands < 8; i++) {
        snprintf(path, sizeof(path), "%s%c%s", dir, LP_SEP, e[i].name);
        if (e[i].is_dir && depth > 0)
            scan_dir(path, depth - 1);
        else if (!e[i].is_dir && has_iso_ext(e[i].name) && lp_filesize(path) > (1LL << 30)) {
            int dup = 0;

            for (int k = 0; k < ncands; k++)
                dup |= strcmp(cands[k], path) == 0;
            if (!dup && disc_ok(path, err, sizeof(err)))
                snprintf(cands[ncands++], LP_PATH, "%s", path);
        }
    }
    free(e);
}

static void scan_discs(void)
{
    char d[LP_PATH];
    const char *app = getenv("APPIMAGE");
    static const char *const sub[] = { "Games", "Downloads", "Desktop", "Documents", "ROMs", "roms", "Emulation" };

    ncands = 0;
    if (app && *app) {
        snprintf(d, sizeof(d), "%s", app);
        if (strrchr(d, '/'))
            *strrchr(d, '/') = 0;
        scan_dir(d, 1);
    }
    scan_dir(exe_dir, 1);
    scan_dir(lp_home(), 0);
    for (size_t i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
        snprintf(d, sizeof(d), "%s%c%s", lp_home(), LP_SEP, sub[i]);
        scan_dir(d, 2);
    }
}

/* The file browser; returns 1 with path set when an .iso was picked. */
static int browse_archives;     /* the browser picks an add-on (.zip/.7z) instead of a disc */
static int browse_cards;        /* ... or a PCSX2 memory card (file or folder) or a .psu save */
static char browse_start[LP_PATH];
static char last_addon_dir[LP_PATH];

static int browse(char *path, size_t size)
{
    char dir[LP_PATH], err[160] = "";
    LpDirEnt *ents = NULL;
    int n = 0, sel = 0, top = 0, places = 0;

    if (browse_cards) {
        snprintf(dir, sizeof(dir), "%s", browse_start[0] && lp_isdir(browse_start) ? browse_start : lp_home());
    } else if (browse_archives) {
        if (last_addon_dir[0] && lp_isdir(last_addon_dir))
            snprintf(dir, sizeof(dir), "%s", last_addon_dir);
        else {
            snprintf(dir, sizeof(dir), "%s%cDownloads", lp_home(), LP_SEP);
            if (!lp_isdir(dir))
                snprintf(dir, sizeof(dir), "%s", lp_home());
        }
    } else if (G.disc[disc_slot][0]) {
        snprintf(dir, sizeof(dir), "%s", G.disc[disc_slot]);
        if (strrchr(dir, LP_SEP))
            *strrchr(dir, LP_SEP) = 0;
    } else {
        snprintf(dir, sizeof(dir), "%s", lp_home());
    }
reload:
    free(ents);
    ents = NULL;
    if (places) {
        n = lp_roots(&ents);
    } else {
        LpDirEnt *all;
        int m = lp_list_dir(dir, &all), k = 0;

        if (m < 0) {
            places = 1;
            goto reload;
        }
        ents = calloc((size_t)m + 2, sizeof(LpDirEnt));
        snprintf(ents[k].name, sizeof(ents[k].name), "..");
        ents[k++].is_dir = 2;
        for (int i = 0; i < m; i++)
            if (all[i].is_dir || (browse_cards      ? mc_card_name(all[i].name)
                                  : browse_archives ? addon_is_archive(all[i].name)
                                                    : has_iso_ext(all[i].name)))
                ents[k++] = all[i];
        free(all);
        n = k;
    }
    sel = top = 0;
    mouse_row = -1;
    for (;;) {
        const int rows = 9;
        int act;

        background();
        nhits = 0;
        header(browse_cards ? "Choose a PCSX2 memory card or save"
               : browse_archives ? "Choose an add-on pack (.zip or .7z)"
               : GI.discs > 1 ? (disc_slot ? "Choose your disc 2 image" : "Choose your disc 1 image") : "Choose your disc image");
        text(72, 160, 22, 0, C_DIM, LEFT, places ? "Places" : dir);
        if (sel < top)
            top = sel;
        if (sel >= top + rows)
            top = sel - rows + 1;
        for (int i = top; i < n && i < top + rows; i++) {
            float y = 200 + (i - top) * 48;
            char label[300];

            if (i == sel)
                sel_bar(64, y - 4, 820, 46);
            if (ents[i].is_dir == 2)
                snprintf(label, sizeof(label), "\xe2\x86\x90 Up one folder");
            else
                snprintf(label, sizeof(label), "%s%s", ents[i].name, ents[i].is_dir ? "/" : "");
            text(84, y + 4, 25, i == sel, ents[i].is_dir ? C_TEXT : C_ACCENT, LEFT, label);
            hit(64, y - 4, 820, 46, i);
        }
        if (n == 0)
            text(84, 204, 24, 0, C_FAINT, LEFT, "(nothing here)");
        text_wrap(920, 200, 300, 20, C_DIM,
                  browse_cards ? "Pick a memory card file (.ps2, .mcd, .bin), a folder memory card (open it), "
                                 "or a single exported save (.psu)."
                  : browse_archives ? "Pick an add-on pack: HD textures, movies, music or screens in a .zip or .7z. "
                                    "Folders, .zip and .7z files are shown."
                                  : "Pick the .iso of your own disc. Folders and .iso files are shown.");
        if (!places) {
            rfill(920, 330, 300, 46, 12, (Col){ 255, 255, 255, sel == n ? 34 : 16 });
            if (sel == n)
                focus_ring(920, 330, 300, 46, 12);
            text(1070, 340, 22, 0, C_TEXT, CENTER, "Places\xe2\x80\xa6");
            hit(920, 330, 300, 46, n);
        }
        if (err[0])
            text_wrap(920, 400, 300, 20, C_BAD, err);
        footer("Open", "Back", NULL);
        present();
        act = poll_action(500);
        if (mouse_row >= 0 && mouse_row <= n)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel > 0 ? sel - 1 : sel; break;
        case A_DOWN: sel = sel < n - 1 + !places ? sel + 1 : sel; break;
        case A_LEFT: sel = sel - rows > 0 ? sel - rows : 0; break;
        case A_RIGHT: sel = sel + rows < n ? sel + rows : (n ? n - 1 : 0); break;
        case A_QUIT: free(ents); return -1;
        case A_BACK:
            if (places) {
                free(ents);
                return 0;
            }
            if (strlen(dir) > 1 && strrchr(dir, LP_SEP)) {
                char *s = strrchr(dir, LP_SEP);

                if (s == dir)
                    s[1] = 0;
                else
                    *s = 0;
#ifdef _WIN32
                if (strlen(dir) == 2 && dir[1] == ':')
                    strcat(dir, "\\");
#endif
            } else {
                places = 1;
            }
            goto reload;
        case A_OK:
            if (!places && sel == n) {
                places = 1;
                goto reload;
            }
            if (sel >= n)
                break;
            if (places) {
                snprintf(dir, sizeof(dir), "%s", ents[sel].name);
                places = 0;
                goto reload;
            }
            if (ents[sel].is_dir == 2) {
                act = A_BACK;
                if (strrchr(dir, LP_SEP) && strlen(dir) > 1) {
                    char *s = strrchr(dir, LP_SEP);

                    if (s == dir)
                        s[1] = 0;
                    else
                        *s = 0;
#ifdef _WIN32
                    if (strlen(dir) == 2 && dir[1] == ':')
                        strcat(dir, "\\");
#endif
                } else {
                    places = 1;
                }
                goto reload;
            }
            {
                char p[LP_PATH];
                size_t dl = strlen(dir);

                snprintf(p, sizeof(p), "%s%s%s", dir, (dl && dir[dl - 1] == LP_SEP) ? "" : (char[]){ LP_SEP, 0 },
                         ents[sel].name);
                if (ents[sel].is_dir && browse_cards && mc_is_folder_card(p)) {
                    snprintf(path, size, "%s", p);
                    free(ents);
                    return 1;
                }
                if (ents[sel].is_dir) {
                    snprintf(dir, sizeof(dir), "%s", p);
                    goto reload;
                }
                if (browse_archives || browse_cards) {
                    snprintf(path, size, "%s", p);
                    if (browse_archives)
                        snprintf(last_addon_dir, sizeof(last_addon_dir), "%s", dir);
                    free(ents);
                    return 1;
                }
                if (disc_ok(p, err, sizeof(err))) {
                    snprintf(path, size, "%s", p);
                    free(ents);
                    return 1;
                }
            }
            break;
        }
    }
}


static const char *disc_hint(void)
{
    static char h[300];

    snprintf(h, sizeof(h), "Xenosaga %s runs from an image (.iso) of your own disc%s: %s. It is remembered for next time.",
             GI.title, GI.discs > 1 ? "s" : "", GI.name[disc_slot]);
    return h;
}

/* The disc screen: found images, Browse, Back. Returns 1 when G.disc[disc_slot] is good. */
static int choose_disc(const char *why)
{
    int sel = 0;
    char err[200];

    snprintf(err, sizeof(err), "%s", why ? why : "");
    background();
    header("Looking for your disc image\xe2\x80\xa6");
    present();
    scan_discs();
    for (;;) {
        int n = ncands + 2, act;

        background();
        nhits = 0;
        header(GI.discs > 1 ? (disc_slot ? "Choose your disc 2 image" : "Choose your disc 1 image") : "Choose your disc image");
        text_wrap(72, 160, 780, 22, C_DIM,
                  disc_hint());
        for (int i = 0; i < n; i++) {
            float y = 240 + i * 56;
            const char *label = i < ncands ? base_name(cands[i]) : i == ncands ? "Browse for the .iso\xe2\x80\xa6" : "Back";

            if (i == sel)
                sel_bar(64, y - 6, 820, 52);
            text(84, y + 2, 26, i == sel, i < ncands ? C_ACCENT : C_TEXT, LEFT, label);
            hit(64, y - 6, 820, 52, i);
        }
        if (sel < ncands)
            text_wrap(920, 240, 300, 19, C_DIM, cands[sel]);
        if (!ncands)
            text_wrap(920, 240, 300, 20, C_DIM, "No matching disc image found in your home, Games, Downloads or Desktop folders.");
        if (err[0])
            text_wrap(72, 600, 1100, 21, C_BAD, err);
        footer("Select", "Back", NULL);
        present();
        act = poll_action(1000);
        if (mouse_row >= 0 && mouse_row < n)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel ? sel - 1 : n - 1; break;
        case A_DOWN: sel = (sel + 1) % n; break;
        case A_QUIT: case A_BACK: return 0;
        case A_OK:
            if (sel < ncands) {
                snprintf(G.disc[disc_slot], sizeof(G.disc[disc_slot]), "%s", cands[sel]);
                return 1;
            }
            if (sel == ncands) {
                char p[LP_PATH];
                int r = browse(p, sizeof(p));

                if (r < 0)
                    return 0;
                if (r == 1) {
                    snprintf(G.disc[disc_slot], sizeof(G.disc[disc_slot]), "%s", p);
                    return 1;
                }
                break;
            }
            return 0;
        }
    }
}

/* ---- setup ---- */

static Conv *conv;
static int setup_state;         /* 0 nothing to do, 1 converting, 2 done this run, 3 failed */
static char setup_msg[300];
static Uint32 setup_start;

static int read_source(const char *dir, char *out, size_t size)
{
    char p[LP_PATH];
    FILE *f;
    size_t n;

    snprintf(p, sizeof(p), "%s%c.source", dir, LP_SEP);
    if (!(f = fopen(p, "r")))
        return 0;
    n = fread(out, 1, size - 1, f);
    fclose(f);
    out[n] = 0;
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r'))
        out[--n] = 0;
    return 1;
}

/* The disc's media files the first-time setup converts: all of them, or only
 * the music when the movies play from the disc. Both the setup screen and
 * --auto go through here, so they agree on when the setup is done. */
static int setup_media(DiscFile *files, int n)
{
    int k = 0;

    if (n <= 0 || !G.movies_disc)
        return n;
    for (int i = 0; i < n; i++) {
        if (files[i].kind == MEDIA_MOVIE || files[i].kind == MEDIA_MOVIE_IPU) {
            char p[LP_PATH], part[LP_PATH + 16];

            /* a copy cut short when this was switched off mid-way */
            snprintf(p, sizeof(p), "%s%cOriginal%cmovies%c%s.mp4", mods_dir, LP_SEP, LP_SEP, LP_SEP,
                     files[i].name);
            snprintf(part, sizeof(part), "%s.part", p);
            lp_remove(part);
            snprintf(part, sizeof(part), "%s.ads.part", p);
            lp_remove(part);
            continue;
        }
        files[k++] = files[i];
    }
    return k;
}

/* Copies the loose files when needed and plans the conversion. Returns 0 on success. */
static int prepare(char *err, size_t errsize)
{
    Disc d;
    char src[LP_PATH] = "";
    DiscFile *files;
    int n;

    conv_free(conv);
    conv = NULL;
    setup_state = 0;
    setup_msg[0] = 0;
    if (set.game != 0)
        return 0;               /* only Episode I copies loose files and converts media */
    disc_slot = 0;
    disc_expect_file = games[0].boot[0];
    disc_expect_name = games[0].name[0];
    if (disc_open(&d, G.disc[disc_slot], err, errsize) != 0)
        return -1;
    if (!read_source(extract_dir, src, sizeof(src)) || strcmp(src, G.disc[disc_slot]) != 0) {
        char p[LP_PATH];
        FILE *f;

        background();
        header("Reading the game files from the disc\xe2\x80\xa6");
        present();
        if (disc_extract_loose(&d, extract_dir, err, errsize) != 0) {
            disc_close(&d);
            return -1;
        }
        snprintf(p, sizeof(p), "%s%c.source", extract_dir, LP_SEP);
        if ((f = fopen(p, "w"))) {
            fprintf(f, "%s\n", G.disc[disc_slot]);
            fclose(f);
        }
    }
    n = disc_media(&d, &files);
    disc_close(&d);
    n = setup_media(files, n);
    if (n <= 0) {
        snprintf(err, errsize, "No movies or music found on the disc image.");
        return -1;
    }
    conv = conv_plan(G.disc[disc_slot], files, n, mods_dir, ffmpeg_cmd, log_path);
    free(files);
    if (!conv) {
        snprintf(err, errsize, "Out of memory.");
        return -1;
    }
    if (conv_missing(conv) > 0) {
        if (!conv_ffmpeg_works(ffmpeg_cmd)) {
            setup_state = 3;
            snprintf(setup_msg, sizeof(setup_msg),
                     "ffmpeg was not found, so the movies and music could not be converted. "
                     "The game still plays them from the disc.");
            return 0;
        }
        setup_state = 1;
        setup_start = SDL_GetTicks();
        conv_start(conv, lp_cpus() >= 8 ? 4 : lp_cpus() >= 4 ? 3 : 2);
    }
    return 0;
}

static void mods_readme(void)
{
    char p[LP_PATH];
    FILE *f;
    static const char *const sub[] = { "Original", "Replacements", "Replacements/movies", "Replacements/music",
                                       "Replacements/textures" };

    for (size_t i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
        char s[64];

        snprintf(s, sizeof(s), "%s", sub[i]);
        for (char *c = s; *c; c++)
            if (*c == '/')
                *c = LP_SEP;
        snprintf(p, sizeof(p), "%s%c%s", mods_dir, LP_SEP, s);
        lp_mkdirs(p);
    }
    snprintf(p, sizeof(p), "%s%cREADME.txt", mods_dir, LP_SEP);
    if (lp_isfile(p) || !(f = fopen(p, "w")))
        return;
    fputs("Xenosaga Episode I (PC port): mods folder (Episode II uses ../ep2)\n"
          "\n"
          "Original/      Made by the launcher the first time it runs: the disc's movies\n"
          "               (movies/<NAME>.mp4) and streamed music and voices\n"
          "               (music/<name>.ogg). The game plays these. Edit or upscale\n"
          "               copies, but put your versions in Replacements/.\n"
          "Replacements/  Your files. The game looks here first, then in Original/,\n"
          "               then on the disc.\n"
          "  movies/      <NAME>.mp4 (or .mkv .webm .mov .m4v .avi), named like the\n"
          "               file in Original/movies (e.g. 10OP.mp4).\n"
          "  music/       <name>.flac (or .ogg .wav .opus .mp3 .m4a): streams named like\n"
          "               Original/music (e.g. s191000.flac), sequenced music by its\n"
          "               SMD name (BATTLE1.flac; the game's log names each one).\n"
          "               <name>.loop next to it may hold loop points in seconds.\n"
          "  textures/    An HD texture pack for SLUS-20469 (PCSX2 format: the pack's\n"
          "               \"replacements\" folder contents; subfolders are fine).\n"
          "\n"
          "Delete a file in Original/ and the launcher converts it again next time.\n", f);
    fclose(f);
}

/* ---- options ---- */

enum { R_GAME, R_RENDERER, R_DISPLAY, R_WIDE, R_SCALE, R_PAD, R_MOVIES, R_ADDONS, R_SAVES, R_DISC1, R_DISC2, R_LAUNCH,
       R_QUIT, R_COUNT };
#define ROW_STEP 41
static float row_h = 38;        /* height of a row's highlight */

static const char *scale_tag(int k)
{
    static const char *const t[] = { "", "native", "720p", "1080p", "1440p", "3K", "4K" };

    return k >= 1 && k <= 6 ? t[k] : "";
}

static char disc_err[2][200];  /* why each disc of the chosen game is not usable ("" = fine) */

static void check_discs(void)
{
    for (int k = 0; k < 2; k++) {
        disc_err[k][0] = 0;
        if (k < GI.discs && !disc_ok_for(set.game, k, G.disc[k], disc_err[k], sizeof(disc_err[k])))
            if (!G.disc[k][0])
                snprintf(disc_err[k], sizeof(disc_err[k]), "Not chosen yet.");
    }
}

/* Disc 1 must be usable; disc 2 is asked for only when the story reaches it. */
static int launch_ready(void) { return !disc_err[0][0] && (set.game != 0 || setup_state != 1); }

static void draw_setup_panel(float x, float y, float w)
{
    ConvStatus s;
    char line[200];
    float bar;

    if (set.game != 0 || !conv || setup_state == 0)
        return;
    if (setup_state == 3) {
        text(x, y, 24, 1, C_WARN, LEFT, "Setup incomplete");
        text_wrap(x, y + 36, w, 19, C_DIM, setup_msg);
        return;
    }
    conv_status(conv, &s);
    text(x, y, 24, 1, setup_state == 1 ? C_TEXT : C_GOOD, LEFT,
         setup_state == 1 ? "First-time setup" : "Setup complete \xe2\x9c\x93");
    bar = (float)s.fraction;
    fill(x, y + 40, w, 14, (Col){ 30, 38, 60, 255 });
    fill(x, y + 40, w * bar, 14, setup_state == 1 ? C_ACCENT : C_GOOD);
    if (G.movies_disc)
        snprintf(line, sizeof(line), "Movies: disc");
    else
        snprintf(line, sizeof(line), "Movies %d / %d", s.movies_done, s.movies_total);
    text(x, y + 66, 19, 0, C_DIM, LEFT, line);
    snprintf(line, sizeof(line), "Music %d / %d", s.music_done, s.music_total);
    text(x + w, y + 66, 19, 0, C_DIM, RIGHT, line);
    if (setup_state == 1) {
        Uint32 el = (SDL_GetTicks() - setup_start) / 1000;

        if (s.fraction > 0.03 && el > 3) {
            int left = (int)(el / s.fraction - el);

            snprintf(line, sizeof(line), "%d%%  \xc2\xb7  about %d:%02d left", (int)(s.fraction * 100), left / 60,
                     left % 60);
        } else {
            snprintf(line, sizeof(line), "%d%%", (int)(s.fraction * 100));
        }
        text(x, y + 94, 19, 0, C_DIM, LEFT, line);
        text_wrap(x, y + 126, w, 18, C_FAINT,
                  G.movies_disc ? "Converting the disc's streamed music and voices (Ogg) into the mods folder. "
                                  "This happens once; Launch unlocks when it is done."
                                : "Converting the disc's movies and streamed music and voices into the mods folder. "
                                  "This happens once; Launch unlocks when it is done.");
    } else if (s.failed) {
        snprintf(line, sizeof(line), "%d file(s) could not be converted; the game plays those from the disc. "
                 "Details: %s", s.failed, log_path);
        text_wrap(x, y + 94, w, 18, C_WARN, line);
    } else {
        text_wrap(x, y + 94, w, 18, C_FAINT, mods_dir);
    }
}

static const char *row_help(int r)
{
    static char h[400];

    switch (r) {
    case R_GAME:
        return "Choose the episode. Each one keeps its own disc images and options; all of them share "
               "memory card 1, like a real PS2, and keep their own autosaves."
               " Episode III is an early port: the story, fields and first battles play, but expect bugs.";
    case R_RENDERER:
        return G.gl ? "OpenGL draws on the graphics card: sharp at high resolutions and fast. Recommended."
                    : "Software draws on the processor, exactly like the PS2 at its own resolution. "
                      "Use it if OpenGL does not start.";
    case R_MOVIES:
        return G.movies_disc
                   ? "Nothing is copied: the game plays the movies from the disc image. Movies copied "
                     "before stay in mods/Original/movies until you delete them."
                   : "Copies the disc's movies to the mods folder once (about 5.7 GB). \"From the disc\" "
                     "skips that to save space.";
    case R_DISPLAY:
        return "Fullscreen fills the screen. In the game, F11 or Alt+Enter switches between the two.";
    case R_WIDE:
        return G.widescreen ? "16:9: the game shows more to the sides instead of stretching."
                            : "4:3: the original picture, with bars at the sides.";
    case R_SCALE:
        return G.gl ? "How many times the PS2's 512x448 picture is drawn. Pick the one matching your screen; "
                      "higher is sharper but needs a faster graphics card."
                    : "Only for the OpenGL renderer.";
    case R_PAD:
        return "Left/Right: the button icons shown in the game, and A to confirm / B to cancel on Xbox and Switch "
               "controllers (all episodes; also in the game's Mod Options). Press to remap any button for this "
               "episode, controller and keyboard.";
    case R_DISC1:
    case R_DISC2: {
        int k = r == R_DISC2;

        snprintf(h, sizeof(h), "%s%s%s", G.disc[k][0] ? G.disc[k] : GI.name[k], disc_err[k][0] ? "\n" : "",
                 disc_err[k]);
        return h;
    }
    case R_ADDONS:
        return "Install HD textures, upscaled movies, music or title screens from a .zip or .7z pack, or remove "
               "one. Dropping a pack on this window works too.";
    case R_SAVES:
        return "Bring your saves over from PCSX2: the launcher finds PCSX2's memory cards (file and folder cards, "
               "also Flatpak, EmuDeck and RetroDECK) and copies the Xenosaga saves onto memory card 1. PCSX2's "
               "cards are only read, never changed.";
    case R_LAUNCH:
        if (disc_err[0][0])
            return GI.discs > 1 ? "Choose the disc 1 image first." : "Choose the disc image first.";
        return launch_ready() ? "Start the game with these settings. They are remembered."
                              : "Waiting for the first-time setup to finish.";
    case R_QUIT:
        return "Close the launcher.";
    }
    return "";
}

/* A settings row: label left, value right, ‹ › when Left/Right change it. */
static void value_row(int r, int sel, float y, const char *label, const char *value, int enabled)
{
    Col lc = enabled ? C_TEXT : C_FAINT, vc = enabled ? C_TEXT : C_FAINT;
    float vx = ROW_X + ROW_W - 20, h = row_h;
    int is_disc = r == R_DISC1 || r == R_DISC2;

    if (is_disc && disc_err[r == R_DISC2][0] && enabled)
        vc = r == R_DISC2 ? C_WARN : C_BAD;
    if (r == sel)
        sel_bar(ROW_X, y, ROW_W, h);
    else
        rfill(ROW_X, y, ROW_W, h, 10, (Col){ 255, 255, 255, 10 });
    text(ROW_X + 20, y + h / 2 - 11, 19, 1, lc, LEFT, label);
    if (value) {
        char fit[256];
        float room = ROW_W - 80 - text_w(label, 19, 1);
        int arrows = enabled && !is_disc;
        Col ac = r == sel ? C_ACCENT : C_FAINT;

        snprintf(fit, sizeof(fit), "%s", value);
        while (strlen(fit) > 4 && text_w(fit, 18, 0) > room)        /* too long: cut, end with ... */
            memcpy(fit + strlen(fit) - 4, "...", 4);
        if (arrows) {
            float w = text_w(fit, 18, 0);

            text(vx, y + h / 2 - 12, 20, 1, ac, RIGHT, "\xe2\x80\xba");
            text(vx - 22, y + h / 2 - 10, 18, 0, vc, RIGHT, fit);
            text(vx - 34 - w, y + h / 2 - 12, 20, 1, ac, RIGHT, "\xe2\x80\xb9");
        } else {
            text(vx, y + h / 2 - 10, 18, 0, vc, RIGHT, fit);
        }
    }
    hit(ROW_X, y, ROW_W, h, r);
}

static const char *const game_sub[3] = { "Der Wille zur Macht", "Jenseits von Gut und B\xc3\xb6se",
                                         "Also sprach Zarathustra" };

static void addons_screen(void);
static int updates_screen(void);
static void saves_screen(void);
static void controls_screen(void);
static int ct_custom(int game);
static void ct_path(int game, char *out, size_t n);
static void install_addon(const char *archive);

static int clamp_scale(int s) { return s < 1 ? 1 : s > 6 ? 6 : s; }

static void default_scale(void);

static void switch_game(int g, char *err, size_t errsize)
{
    if (g < 0 || g > 2 || !games[g].available || g == set.game)
        return;
    set.game = g;
    default_scale();
    check_discs();
    if (!disc_err[0][0])
        prepare(err, errsize);
    else {
        conv_free(conv);
        conv = NULL;
        setup_state = 0;
    }
}

/* RecompLauncher installs and updates the port itself and forbids a
 * self-update under it (RECOMPLAUNCHER=1): no update check, no Updates screen. */
static int updates_off(void)
{
    const char *e = getenv("RECOMPLAUNCHER");

    return e && *e && strcmp(e, "0");
}

static int row_visible(int r)
{
    if (r == R_SCALE && !G.gl)
        return 0;
    if (r == R_DISC2 && GI.discs < 2)
        return 0;
    if (r == R_MOVIES && set.game != 0)
        return 0;
    return 1;
}

/* ---- small line icons (the start page's tiles) ---- */

static void icon(int kind, float x, float y, Col c)
{
    float t = 2.0f;

    switch (kind) {
    case 0:     /* settings: a ring with a dot */
        rring(x + 5, y + 5, 16, 16, 8, t, c);
        rfill(x + 10, y + 10, 6, 6, 3, c);
        for (int i = 0; i < 8; i++) {
            float a = i * 0.785398f, cx = x + 13 + cosf(a) * 12.5f, cy = y + 13 + sinf(a) * 12.5f;

            rfill(cx - 2, cy - 2, 4, 4, 2, c);
        }
        break;
    case 1:     /* controller */
        rring(x + 1, y + 6, 24, 14, 7, t, c);
        rfill(x + 6, y + 12, 6, 2, 1, c);
        rfill(x + 8, y + 10, 2, 6, 1, c);
        rfill(x + 17, y + 10, 3, 3, 1.5f, c);
        rfill(x + 20, y + 13, 3, 3, 1.5f, c);
        break;
    case 2:     /* memory card */
        rring(x + 6, y + 2, 15, 22, 2, t, c);
        rfill(x + 9, y + 15, 9, 2, 1, c);
        rfill(x + 9, y + 19, 6, 2, 1, c);
        break;
    default:    /* add-on: a box */
        rring(x + 3, y + 5, 20, 17, 2, t, c);
        rfill(x + 3, y + 10, 20, 2, 0, c);
        rfill(x + 11, y + 10, 4, 6, 1, c);
        break;
    }
}

/* ---- the settings, in sections ---- */

enum { T_GRAPHICS, T_DISPLAY, T_CONTROLLER, T_DISCS, T_COUNT };
static const char *const tab_names[T_COUNT] = { "Graphics", "Display", "Controller", "Discs & movies" };
static const int tab_rows[T_COUNT][3] = {
    { R_RENDERER, R_SCALE, -1 }, { R_DISPLAY, R_WIDE, -1 }, { R_PAD, -1, -1 }, { R_DISC1, R_DISC2, R_MOVIES } };

static const char *row_value(int r, char *v, size_t n)
{
    switch (r) {
    case R_RENDERER: return G.gl ? "OpenGL (graphics card)" : "Software (processor)";
    case R_DISPLAY: return set.fullscreen ? "Fullscreen" : "Window";
    case R_WIDE: return G.widescreen ? "On  (16:9)" : "Off  (4:3)";
    case R_SCALE:
        snprintf(v, n, "%dx  \xc2\xb7  %d\xc3\x97%d  \xc2\xb7  %s", G.scale, 512 * G.scale, 448 * G.scale,
                 scale_tag(G.scale));
        return v;
    case R_PAD:
        snprintf(v, n, "%s buttons%s", pad_names[pad_get()], ct_custom(set.game) ? "  \xc2\xb7  custom" : "");
        return v;
    case R_MOVIES: return G.movies_disc ? "From the disc" : "Copy to the mods folder";
    case R_DISC1: return G.disc[0][0] ? base_name(G.disc[0]) : "Choose\xe2\x80\xa6";
    case R_DISC2: return G.disc[1][0] ? base_name(G.disc[1]) : "Choose\xe2\x80\xa6";
    }
    return "";
}

static const char *row_label(int r)
{
    switch (r) {
    case R_RENDERER: return "Renderer";
    case R_DISPLAY: return "Display";
    case R_WIDE: return "Widescreen";
    case R_SCALE: return "Internal resolution";
    case R_PAD: return "Button pictures";
    case R_MOVIES: return "Movies";
    case R_DISC1: return GI.discs > 1 ? "Disc 1 image" : "Disc image";
    case R_DISC2: return "Disc 2 image";
    }
    return "";
}

static int row_enabled(int r)
{
    if (r == R_SCALE)
        return G.gl;
    return 1;
}

/* Left/Right/OK on a settings row. */
static void row_change(int sel, int act, char *err, size_t errsize)
{
    int d = act == A_LEFT ? -1 : 1;

    switch (sel) {
    case R_RENDERER: G.gl = !G.gl; break;
    case R_DISPLAY: toggle_fullscreen(); break;
    case R_WIDE: G.widescreen = !G.widescreen; break;
    case R_PAD:
        if (act == A_OK)
            controls_screen();
        else {
            pad_layout = (pad_get() + d + 3) % 3;
            pad_save();
        }
        break;
    case R_MOVIES:
        G.movies_disc = !G.movies_disc;
        save_settings();
        if (!disc_err[0][0])
            prepare(err, errsize);
        break;
    case R_SCALE:
        if (act == A_OK)
            G.scale = G.scale % 6 + 1;
        else
            G.scale = clamp_scale(G.scale + d);
        break;
    case R_DISC1:
    case R_DISC2:
        if (act != A_OK)
            break;
        {
            char old[LP_PATH];

            disc_slot = sel == R_DISC2;
            snprintf(old, sizeof(old), "%s", G.disc[disc_slot]);
            if (choose_disc(disc_err[disc_slot][0] && G.disc[disc_slot][0] ? disc_err[disc_slot] : NULL)) {
                if (set.game == 0 && prepare(err, errsize) != 0) {
                    snprintf(G.disc[disc_slot], LP_PATH, "%s", old);
                    prepare(err, errsize);
                }
            } else {
                snprintf(G.disc[disc_slot], LP_PATH, "%s", old);
            }
            disc_slot = 0;
            check_discs();
            save_settings();
        }
        break;
    }
}

static void settings_screen(int tab)
{
    int sel = -1, act;
    const char *note = getenv("XENO_LAUNCHER_NOTE");
    char err[200], v[160];

    for (;;) {
        int rows[3], n = 0;
        float y = 196;

        for (int k = 0; k < 3 && tab_rows[tab][k] >= 0; k++)
            if (row_visible(tab_rows[tab][k]))
                rows[n++] = tab_rows[tab][k];
        if (sel < 0 || sel >= n)
            sel = 0;
        row_h = 52;

        background();
        nhits = 0;
        header("Settings");
        /* the sections, LB/RB or Q/E between them */
        {
            float x = ROW_X;

            for (int t = 0; t < T_COUNT; t++) {
                float w = text_w(tab_names[t], 16, 1) + 32;

                if (t == tab)
                    rfill(x, 136, w, 38, 19, (Col){ 255, 255, 255, 30 });
                text(x + w / 2, 145, 16, 1, t == tab ? C_TEXT : C_DIM, CENTER, tab_names[t]);
                hit(x, 136, w, 38, 200 + t);
                x += w + 6;
            }
        }
        for (int i = 0; i < n; i++, y += row_h + 8)
            value_row(rows[i], rows[sel], y, row_label(rows[i]), row_value(rows[i], v, sizeof(v)),
                      row_enabled(rows[i]));
        /* help for the focused row */
        {
            int r = rows[sel], disc_row = r == R_DISC1 || r == R_DISC2;
            float px = 812, pw = VW - 72 - px, hy = 0;

            for (int pass = 0; pass < 2; pass++) {    /* measure, then draw in a panel that fits */
                float top = 196;

                wrap_dry = !pass;
                if (pass)
                    panel(px, top, pw, hy - top + 26);
                hy = top + 24;
                if (pass)
                    text(px + 24, hy - 4, 19, 1, C_TEXT, LEFT, row_label(r));
                hy += 34;
                hy += text_wrap(px + 24, hy, pw - 48, 16, C_DIM, row_help(r));
                if (r == R_RENDERER && note && *note)
                    hy += 10 + text_wrap(px + 24, hy + 10, pw - 48, 15, C_WARN, note);
                if (disc_row)
                    hy += 10 + text_wrap(px + 24, hy + 10, pw - 48, 15, C_FAINT, "Press to choose another disc image.");
                if (r == R_DISC2 && disc_err[1][0])
                    hy += 10 + text_wrap(px + 24, hy + 10, pw - 48, 15, C_FAINT,
                                         "Disc 2 is only needed when the story reaches it; you can add it later.");
            }
            wrap_dry = 0;
        }
        footer_lr = "Section";
        footer(rows[sel] == R_PAD ? "Remap buttons" : (rows[sel] == R_DISC1 || rows[sel] == R_DISC2) ? "Choose" : "Change",
               "Back", NULL);
        footer_lr = NULL;
        present();

        act = poll_action(setup_state == 1 ? 250 : 1000);
        if (dropped_file[0]) {
            char f[LP_PATH];

            snprintf(f, sizeof(f), "%s", dropped_file);
            dropped_file[0] = 0;
            if (addon_is_archive(f))
                install_addon(f);
            continue;
        }
        if (mouse_row >= 200 && mouse_row < 200 + T_COUNT) {    /* a section tab */
            if (act == A_OK || act == A_LEFT || act == A_RIGHT)
                tab = mouse_row - 200, sel = 0;
            mouse_row = -1;
            mouse_side = 0;
            continue;
        }
        if (mouse_row >= 0)
            for (int i = 0; i < n; i++)
                if (rows[i] == mouse_row) {
                    sel = i;
                    if ((rows[i] == R_DISC1 || rows[i] == R_DISC2) && (act == A_LEFT || act == A_RIGHT))
                        act = A_OK;             /* a click anywhere on a disc row chooses */
                }
        mouse_row = -1;
        if ((act == A_LEFT || act == A_RIGHT) && shoulder) {
            tab = (tab + (act == A_LEFT ? -1 : 1) + T_COUNT) % T_COUNT;
            sel = 0;
            continue;
        }
        mouse_side = 0;
        switch (act) {
        case A_QUIT:
            SDL_PushEvent(&(SDL_Event){ .type = SDL_QUIT });
            return;
        case A_BACK:
            return;
        case A_UP:
            sel = (sel + n - 1) % n;
            break;
        case A_DOWN:
            sel = (sel + 1) % n;
            break;
        case A_LEFT:
        case A_RIGHT:
        case A_OK:
            if (row_enabled(rows[sel]))
                row_change(rows[sel], act, err, sizeof(err));
            break;
        }
    }
}

/* ---- the start page ---- */

enum { H_PLAY, H_TILE0, H_TILE1, H_TILE2, H_TILE3, H_QUIT, H_UPDATE };

static void chip(float *x, float y, Col dot, const char *dim, const char *strong)
{
    float w = 22 + (dot.a ? 14 : 0) + (dim ? text_w(dim, 15, 0) : 0) + (strong ? text_w(strong, 15, 1) : 0) +
              (dim && strong ? 6 : 0);
    float tx = *x + 11;

    rfill(*x, y, w, 32, 8, (Col){ 255, 255, 255, 20 });
    if (dot.a) {
        rfill(tx, y + 12.5f, 7, 7, 3.5f, dot);
        tx += 14;
    }
    if (dim) {
        text(tx, y + 6, 15, 0, C_DIM, LEFT, dim);
        tx += text_w(dim, 15, 0) + 6;
    }
    if (strong)
        text(tx, y + 6, 15, 1, C_TEXT, LEFT, strong);
    *x += w + 8;
}

/* Top right, left of Quit: this version, or the new one when there is one.
 * Returns its left edge. */
static float version_pill(float right, int focus)
{
    const UpRelease *nw = up_newer(set.up_tests);
    char v[96], pv[64];
    Col dot = { 0 }, fg = focus ? C_TEXT : C_DIM;
    float w, h = 38, x, tx;

    if (nw) {
        snprintf(v, sizeof(v), "Version %s is out", nw->version);
        dot = C_GOOD;
        fg = C_TEXT;
    } else if (set.up_play[0]) {
        up_asset_version(set.up_play, pv, sizeof(pv));
        snprintf(v, sizeof(v), "Playing version %s", pv);
        dot = C_WARN;
    } else if (up_check_state() == UP_BUSY) {
        snprintf(v, sizeof(v), "Version %s  \xc2\xb7  checking\xe2\x80\xa6", up_version());
    } else {
        snprintf(v, sizeof(v), "Version %s", up_version());
    }
    w = text_w(v, 16, 1) + 40 + (dot.a ? 15 : 0);
    x = right - w;
    rfill(x, 28, w, h, 19, focus ? (Col){ 40, 46, 60, 220 } : nw ? (Col){ 20, 52, 38, 200 } : (Col){ 8, 10, 18, 160 });
    if (focus)
        focus_ring(x, 28, w, h, 19);
    else
        rring(x, 28, w, h, 19, 1.0f / (ui > 0 ? ui : 1), nw ? (Col){ C_GOOD.r, C_GOOD.g, C_GOOD.b, 90 } : C_LINE);
    tx = x + 20;
    if (dot.a) {
        rfill(tx, 28 + h / 2 - 3.5f, 7, 7, 3.5f, dot);
        tx += 15;
    }
    text(tx, 37, 16, 1, fg, LEFT, v);
    hit(x, 28, w, h, 300 + H_UPDATE);
    return x;
}

/* Returns 1 to launch, 0 to quit, 2 to restart (another version was switched to). */
static int options(void)
{
    int focus = H_PLAY, act, view = set.game;   /* view: the episode shown (Episode III only shown) */
    char v[160], err[200];

    if (!launch_ready() && disc_err[0][0])
        focus = H_PLAY;
    for (;;) {
        int locked = !games[view].available, ready = !locked && launch_ready();
        int need_disc = !locked && disc_err[0][0];
        int preparing = !locked && !ready && !need_disc && set.game == 0 && setup_state == 1;
        static const char *const tile_t[4] = { "Settings", "Controls", "Saves", "Add-ons" };
        char tile_s[4][96];
        float y;

        if (setup_state == 1) {
            ConvStatus s;

            conv_status(conv, &s);
            if (s.finished) {
                setup_state = 2;
                if (s.failed)
                    snprintf(setup_msg, sizeof(setup_msg), "%d failed", s.failed);
            }
        }
        if (focus == H_UPDATE && updates_off())
            focus = H_QUIT;
        if (locked && focus != H_QUIT && focus != H_UPDATE)
            focus = H_QUIT;
        {   /* the start page shows the viewed episode's picture and colour */
            int keep = set.game;

            set.game = view;
            bg_home = 1;
            background();
            set.game = keep;
        }
        nhits = 0;

        /* episodes across the top */
        {
            float x = ROW_X + 40;

            button_glyph(ROW_X, 46, 3);
            for (int i = 0; i < 3; i++) {
                float w = text_w(game_sub[i], 14, 0);
                const char *roman = games[i].roman + 8;     /* "EPISODE I" -> "I" */

                if (w < 60)
                    w = 60;
                text(x + w / 2, 26, 17, 2, i == view ? C_TEXT : C_DIM, CENTER, roman);
                text(x + w / 2, 48, 14, 0, i == view ? C_TEXT : C_FAINT, CENTER, game_sub[i]);
                if (i == view)
                    rfill(x, 72, w, 3, 1.5f, C_ACCENT);
                hit(x - 8, 20, w + 16, 60, 100 + i);
                x += w + 34;
            }
            button_glyph(x - 6, 46, 4);
            /* Quit, top right */
            {
                float qw = 96, qx = VW - 72 - qw;

                rfill(qx, 28, qw, 38, 19, focus == H_QUIT ? (Col){ 40, 46, 60, 220 } : (Col){ 8, 10, 18, 160 });
                if (focus == H_QUIT)
                    focus_ring(qx, 28, qw, 38, 19);
                else
                    rring(qx, 28, qw, 38, 19, 1.0f / (ui > 0 ? ui : 1), C_LINE);
                text(qx + qw / 2, 37, 16, 1, focus == H_QUIT ? C_TEXT : C_DIM, CENTER, "Quit");
                hit(qx, 28, qw, 38, 300 + H_QUIT);
                if (!updates_off())
                    version_pill(qx - 10, focus == H_UPDATE);
            }
        }

        /* the episode */
        y = 214;
        snprintf(v, sizeof(v), "Xenosaga %s", games[view].title);
        text(ROW_X, y, 17, 1, C_ACCENT, LEFT, v);
        text(ROW_X - 3, y + 26, 74, F_TITLE, C_TEXT, LEFT, game_sub[view]);
        y += 26 + 88;
        {
            float cx = ROW_X;

            if (locked) {
                chip(&cx, y, C_WARN, "Port in the works", NULL);
            } else {
                if (view == 2)
                    chip(&cx, y, C_WARN, "Early port", NULL);
                if (need_disc)
                    chip(&cx, y, C_WARN, GI.discs > 1 ? "Disc 1 missing" : "Disc missing", NULL);
                else
                    chip(&cx, y, C_GOOD, GI.discs > 1 && !G.disc[1][0] ? "Disc 1 ready" : GI.discs > 1 ? "Discs ready"
                                                                                               : "Disc ready", NULL);
                if (G.gl)
                    snprintf(v, sizeof(v), "%dx \xc2\xb7 %s \xc2\xb7 %s", G.scale, scale_tag(G.scale),
                             G.widescreen ? "16:9" : "4:3");
                else
                    snprintf(v, sizeof(v), "Software \xc2\xb7 %s", G.widescreen ? "16:9" : "4:3");
                chip(&cx, y, (Col){ 0 }, NULL, v);
                chip(&cx, y, (Col){ 0 }, pad_names[pad_get()], NULL);
            }
        }
        y += 54;
        /* Play */
        {
            const char *label = locked ? "Not available yet" : need_disc ? "Choose the disc image" : "Play";
            float bw, bh = 60;

            if (preparing) {
                ConvStatus s;

                conv_status(conv, &s);
                snprintf(v, sizeof(v), "Preparing\xe2\x80\xa6 %d%%", (int)(s.fraction * 100));
                label = v;
            }
            bw = text_w(label, 21, 2) + (ready ? 92 : 64);
            if (ready || need_disc)
                rfill(ROW_X, y, bw, bh, 14, C_ACCENT);
            else
                rfill(ROW_X, y, bw, bh, 14, (Col){ 255, 255, 255, 30 });
            if (focus == H_PLAY && !locked)
                focus_ring(ROW_X, y, bw, bh, 14);
            if (ready) {    /* a play triangle */
                SDL_Vertex t[3];
                Col ic = C_ACCENT_INK;

                vtx(&t[0], (SDL_FPoint){ ox + (ROW_X + 28) * ui, oy + (y + 19) * ui }, ic);
                vtx(&t[1], (SDL_FPoint){ ox + (ROW_X + 28) * ui, oy + (y + 41) * ui }, ic);
                vtx(&t[2], (SDL_FPoint){ ox + (ROW_X + 47) * ui, oy + (y + 30) * ui }, ic);
                SDL_RenderGeometry(ren, NULL, t, 3, NULL, 0);
            }
            text(ROW_X + (ready ? 62 : 32), y + 17, 21, 2, ready || need_disc ? C_ACCENT_INK : C_DIM, LEFT, label);
            hit(ROW_X, y, bw, bh, 300 + H_PLAY);
            y += bh + 14;
        }
        /* under Play: the disc, or why it cannot start */
        if (locked)
            text_wrap(ROW_X, y, 560, 16, C_DIM,
                      "Episode III appears here as soon as its port exists, with its own discs and settings.");
        else if (need_disc)
            text_wrap(ROW_X, y, 560, 16, C_DIM, disc_err[0]);
        else {
            snprintf(v, sizeof(v), "%s%s%s", base_name(G.disc[0]), GI.discs > 1 && G.disc[1][0] ? "  +  " : "",
                     GI.discs > 1 && G.disc[1][0] ? base_name(G.disc[1]) : "");
            text(ROW_X, y, 16, 0, C_DIM, LEFT, v);
            if (view == 2) {
                y += 24;
                text(ROW_X, y, 16, 0, C_WARN, LEFT, "Early port: the story, fields and first battles play, but expect bugs.");
            }
            if (set.up_play[0] && !updates_off()) {
                char pv[64];

                up_asset_version(set.up_play, pv, sizeof(pv));
                snprintf(v, sizeof(v), "Play starts version %s, chosen in Updates.", pv);
                y += 24;
                text(ROW_X, y, 16, 0, C_DIM, LEFT, v);
            }
        }

        /* the tiles */
        snprintf(tile_s[0], sizeof(tile_s[0]), "%s \xc2\xb7 %s", G.gl ? "OpenGL" : "Software",
                 set.fullscreen ? "Fullscreen" : "Window");
        snprintf(tile_s[1], sizeof(tile_s[1]), "%s%s", pad_names[pad_get()], ct_custom(set.game) ? " \xc2\xb7 custom" : "");
        snprintf(tile_s[2], sizeof(tile_s[2]), "Memory card \xc2\xb7 PCSX2 import");
        snprintf(tile_s[3], sizeof(tile_s[3]), "HD packs, movies, music");
        for (int i = 0; i < 4; i++) {
            float tw = 214, th = 104, tx = ROW_X + i * (tw + 14), ty = VH - 56 - 26 - th;
            int f = focus == H_TILE0 + i;

            rfill(tx, ty, tw, th, 14, f ? (Col){ 22, 28, 44, 235 } : C_PANEL);
            rring(tx, ty, tw, th, 14, 1.0f / (ui > 0 ? ui : 1), C_LINE);
            if (f)
                focus_ring(tx, ty, tw, th, 14);
            icon(i, tx + 18, ty + 16, locked ? C_FAINT : C_ACCENT);
            text(tx + 18, ty + 50, 16, 1, locked ? C_FAINT : C_TEXT, LEFT, tile_t[i]);
            text(tx + 18, ty + 74, 13, 0, locked ? C_FAINT : C_DIM, LEFT, locked ? "Not available yet" : tile_s[i]);
            hit(tx, ty, tw, th, 300 + H_TILE0 + i);
        }
        /* first-time setup of Episode I: its progress beside the tiles */
        if (!locked && set.game == 0 && conv && (setup_state == 1 || setup_state == 3)) {
            float px = 980, pw = VW - 72 - px, ph = 250, py = VH - 56 - 26 - ph;

            panel(px - 16, py - 16, pw + 32, ph + 16);
            draw_setup_panel(px, py, pw);
        }

        footer_lr = "Episode";
        footer(focus == H_QUIT ? "Quit" : focus == H_UPDATE ? "Updates" : locked ? NULL
               : focus == H_PLAY ? (ready ? "Play" : need_disc ? "Choose" : NULL) : "Open",
               "Quit", ready && focus != H_PLAY ? "Play" : NULL);
        footer_lr = NULL;
        present();

        act = poll_action(setup_state == 1 ? 250 : 1000);
        if (dropped_file[0]) {                  /* a pack dropped on the window */
            char f[LP_PATH];

            snprintf(f, sizeof(f), "%s", dropped_file);
            dropped_file[0] = 0;
            if (addon_is_archive(f))
                install_addon(f);
            continue;
        }
        if (mouse_row >= 100 && mouse_row < 103) {      /* an episode */
            if (act == A_OK || act == A_LEFT || act == A_RIGHT) {
                view = mouse_row - 100;
                if (games[view].available)
                    switch_game(view, err, sizeof(err));
                focus = games[view].available ? H_PLAY : H_QUIT;
            }
            mouse_row = -1;
            mouse_side = 0;
            continue;
        }
        if (mouse_row >= 300) {
            int f = mouse_row - 300;

            if (!locked || f == H_QUIT || f == H_UPDATE)
                focus = f;
            if (act == A_LEFT || act == A_RIGHT)
                act = A_OK;
        }
        mouse_row = -1;
        mouse_side = 0;
        if ((act == A_LEFT || act == A_RIGHT) && shoulder) {
            view = (view + (act == A_LEFT ? -1 : 1) + 3) % 3;
            if (games[view].available)
                switch_game(view, err, sizeof(err));
            focus = games[view].available ? H_PLAY : H_QUIT;
            continue;
        }
        switch (act) {
        case A_QUIT:
            return 0;
        case A_UP:
            focus = focus >= H_TILE0 && focus <= H_TILE3 ? H_PLAY
                    : focus == H_PLAY ? (updates_off() ? H_QUIT : H_UPDATE) : focus;
            break;
        case A_DOWN:
            focus = focus == H_QUIT || focus == H_UPDATE ? (locked ? focus : H_PLAY) : focus == H_PLAY ? H_TILE0 : focus;
            break;
        case A_LEFT:
            if (focus > H_TILE0 && focus <= H_TILE3)
                focus--;
            else if (focus == H_QUIT && !updates_off())
                focus = H_UPDATE;
            break;
        case A_RIGHT:
            if (focus >= H_TILE0 && focus < H_TILE3)
                focus++;
            else if (focus == H_PLAY)
                focus = H_TILE0;
            else if (focus == H_UPDATE)
                focus = H_QUIT;
            break;
        case A_BACK:
            if (focus == H_QUIT)
                return 0;
            focus = H_QUIT;
            break;
        case A_START:
            if (ready)
                return 1;
            break;
        case A_OK:
            if (focus == H_QUIT)
                return 0;
            if (focus == H_UPDATE) {
                if (updates_screen())
                    return 2;
                break;
            }
            if (locked)
                break;
            switch (focus) {
            case H_PLAY:
                if (ready)
                    return 1;
                if (need_disc)
                    row_change(R_DISC1, A_OK, err, sizeof(err));
                break;
            case H_TILE0: settings_screen(T_GRAPHICS); break;
            case H_TILE1: controls_screen(); break;
            case H_TILE2: saves_screen(); break;
            case H_TILE3: addons_screen(); break;
            }
            break;
        }
    }
}

/* ---- starting the game ---- */

static int dir_has_files(const char *dir)
{
    LpDirEnt *e;
    int n = lp_list_dir(dir, &e);

    free(e);
    return n > 0;
}

static void join(char *out, size_t n, const char *a, const char *b)
{
    snprintf(out, n, "%s%c%s", a, LP_SEP, b);
}

static void game_env(void)
{
    char v[LP_PATH + 64];

    lp_setenv("XENO_ISO", G.disc[0]);
    lp_setenv("XENO_ISO2", GI.discs > 1 && G.disc[1][0] ? G.disc[1] : NULL);
    lp_setenv("XENO_GAME_DIR", set.game == 0 ? extract_dir : NULL);
    lp_setenv("XENO_PC_MODS_DIR", mods_dir);
    /* the Episode I preview pack AppRun found must not reach the other games */
    lp_setenv("XENO_PC_THEATRE_PAK", set.game == 0 && theatre_pak[0] ? theatre_pak : NULL);
    lp_setenv("XENO_PC_RENDERER", G.gl ? "gl" : "software");
    lp_setenv("XENO_PC_FULLSCREEN", set.fullscreen ? "1" : NULL);
    lp_setenv("XENO_PC_WIDESCREEN", G.widescreen ? "1" : "0");
    pad_layout = -1;                      /* re-read: the game's Mod Options may have changed it */
    lp_setenv("XENO_PC_BUTTONS", pad_ids[pad_get()]);
    snprintf(v, sizeof(v), "%d", G.scale);
    lp_setenv("XENO_PC_GL_SCALE", v);
    /* one memory card for every episode; autosaves and Mod Options per game */
    join(v, sizeof(v), data_dir, "memcard0");
    lp_setenv("XENO_SAVE_DIR", v);
    snprintf(v, sizeof(v), "%s%cautosaves%c%s", data_dir, LP_SEP, LP_SEP, GI.id);
    lp_mkdirs(v);
    lp_setenv("XENO_AUTOSAVE_DIR", v);
    snprintf(v, sizeof(v), "%s%c%s", data_dir, LP_SEP, GI.id);
    lp_mkdirs(v);
    snprintf(v, sizeof(v), "%s%c%s%cmod-options.dat", data_dir, LP_SEP, GI.id, LP_SEP);
    lp_setenv("XENO_MOD_OPTIONS", v);
    ct_path(set.game, v, sizeof(v));
    lp_setenv("XENO_PC_CONTROLS", v);
    if (!getenv("XENO_LAUNCHER_KEEP_TEXTURE_DIR")) {
        char t[LP_PATH], old[LP_PATH];

        snprintf(t, sizeof(t), "%s%cReplacements%ctextures", mods_dir, LP_SEP, LP_SEP);
        snprintf(old, sizeof(old), "%s%ctextures", mods_dir, LP_SEP);
        lp_setenv("XENO_PC_TEXTURE_DIR", !dir_has_files(t) && dir_has_files(old) ? old : t);
    }
}

static void default_scale(void)
{
    SDL_Rect b;
    int h = 1080;

    if (G.scale >= 1 && G.scale <= 6)
        return;
    if (SDL_GetDisplayBounds(0, &b) == 0)
        h = b.h;
    G.scale = h <= 800 ? 2 : h <= 1200 ? 3 : h <= 1600 ? 4 : h <= 2000 ? 5 : 6;
}

/* Moves from to to (same folder tree) and leaves a link at from, so builds
 * that still use the old place keep finding the files. */
static void move_keep_link(const char *from, const char *to)
{
    if (!(lp_isdir(from) || lp_isfile(from)) || lp_isdir(to) || lp_isfile(to))
        return;
    if (lp_replace(from, to) != 0) {
        fprintf(stderr, "xenosaga-launcher: could not move %s to %s\n", from, to);
        return;
    }
#ifndef _WIN32
    if (symlink(to, from) != 0)
        fprintf(stderr, "xenosaga-launcher: moved %s to %s (no link left)\n", from, to);
#endif
    fprintf(stderr, "xenosaga-launcher: moved %s -> %s\n", from, to);
}

/* The single-game layouts of Episode I (mods/Original, autosave/,
 * mod-options.dat in the data folder) become the per-game ones. Nothing is
 * deleted; links stay at the old places. */
static void migrate(void)
{
    char a[LP_PATH], b[LP_PATH], d[LP_PATH];
    static const char *const mod_sub[] = { "Original", "Replacements", "movies", "music", "textures", "README.txt" };
    int legacy = 0;

    join(d, sizeof(d), mods_root, "ep1");
    for (size_t k = 0; k < sizeof(mod_sub) / sizeof(mod_sub[0]); k++) {
        join(a, sizeof(a), mods_root, mod_sub[k]);
        legacy |= lp_isdir(a) && k < 5;
    }
    if (legacy && !lp_isdir(d)) {
        lp_mkdirs(d);
        for (size_t k = 0; k < sizeof(mod_sub) / sizeof(mod_sub[0]); k++) {
            join(a, sizeof(a), mods_root, mod_sub[k]);
            join(b, sizeof(b), d, mod_sub[k]);
            move_keep_link(a, b);
        }
    }
    join(a, sizeof(a), data_dir, "autosave");
    snprintf(b, sizeof(b), "%s%cautosaves%cep1", data_dir, LP_SEP, LP_SEP);
    snprintf(d, sizeof(d), "%s%cautosaves", data_dir, LP_SEP);
    lp_mkdirs(d);
#ifndef _WIN32
    {
        char t[LP_PATH];
        ssize_t n = readlink(a, t, sizeof(t) - 1);

        if (n < 0)          /* a real folder (not our link from an earlier run) */
            move_keep_link(a, b);
    }
#else
    move_keep_link(a, b);
#endif
    join(d, sizeof(d), data_dir, "ep1");
    lp_mkdirs(d);
    join(a, sizeof(a), data_dir, "mod-options.dat");
    join(b, sizeof(b), d, "mod-options.dat");
#ifndef _WIN32
    {
        char t[LP_PATH];

        if (readlink(a, t, sizeof(t) - 1) < 0)
            move_keep_link(a, b);
    }
#else
    move_keep_link(a, b);
#endif
}

static void set_mods_dir(void)
{
    snprintf(mods_dir, sizeof(mods_dir), "%s%c%s", mods_root, LP_SEP, GI.id);
    lp_mkdirs(mods_dir);
}

static void paths(void)
{
    const char *e;

    lp_exe_dir(exe_dir, sizeof(exe_dir));
    if ((e = getenv("XENO_LAUNCHER_BIN_DIR")) && *e)
        snprintf(bin_dir, sizeof(bin_dir), "%s", e);
    else
        snprintf(bin_dir, sizeof(bin_dir), "%s", exe_dir);
    if ((e = getenv("XENO_LAUNCHER_CONFIG_DIR")) && *e)
        snprintf(conf_dir, sizeof(conf_dir), "%s", e);
    else
        lp_config_dir(conf_dir, sizeof(conf_dir));
    snprintf(conf_file, sizeof(conf_file), "%s%ctrilogy.ini", conf_dir, LP_SEP);
    if ((e = getenv("XENO_PC_DATA_DIR")) && *e)
        snprintf(data_dir, sizeof(data_dir), "%s", e);
    else
        lp_data_dir(data_dir, sizeof(data_dir));
    if ((e = getenv("XENO_PC_THEATRE_PAK")) && *e)
        snprintf(theatre_pak, sizeof(theatre_pak), "%s", e);
    if ((e = getenv("XENO_PC_MODS_DIR")) && *e)
        snprintf(mods_root, sizeof(mods_root), "%s", e);
    else
#ifdef _WIN32
        snprintf(mods_root, sizeof(mods_root), "%s\\mods", lp_writable_dir(exe_dir) ? exe_dir : data_dir);
#else
        snprintf(mods_root, sizeof(mods_root), "%s%cmods", data_dir, LP_SEP);
#endif
    snprintf(extract_dir, sizeof(extract_dir), "%s%cgame%cextracted-iso", data_dir, LP_SEP, LP_SEP);
    snprintf(log_path, sizeof(log_path), "%s%cconvert.log", data_dir, LP_SEP);
    if ((e = getenv("XENO_FFMPEG")) && *e)
        snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "%s", e);
    else {
#ifdef _WIN32
        snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "%s\\ffmpeg.exe", exe_dir);
        if (!lp_isfile(ffmpeg_cmd))
            snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "ffmpeg.exe");
#else
        snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "ffmpeg");
#endif
    }
    lp_mkdirs(data_dir);
    lp_mkdirs(mods_root);
}

/*
 * Releases the launcher window before the game starts or the launcher quits.
 * Closing a fullscreen OpenGL window crashed the X server on the Pop!_OS
 * laptop (KDE X11, NVIDIA PRIME, driver 580): nvidia_drv.so faults in
 * FreeResource when the window is freed while still fullscreen. Leave
 * fullscreen and unmap it first, and give X a moment before it goes.
*/
static void close_window_safely(void)
{
    Uint32 t0;
    SDL_Event e;

    if (!win)
        return;
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN)
        SDL_SetWindowFullscreen(win, 0);
    SDL_HideWindow(win);
    for (t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < 300;) {
        while (SDL_PollEvent(&e))
            ;
        SDL_Delay(10);
    }
    if (ren)
        SDL_DestroyRenderer(ren);
    ren = NULL;
    SDL_DestroyWindow(win);
    win = NULL;
}


/* ---- add-on packs (addons.c) ---- */

static char bsdtar_cmd[LP_PATH];

static void game_mods_dir(int g, char *out, size_t n)
{
    snprintf(out, n, "%s%c%s", mods_root, LP_SEP, games[g].id);
}

static void fmt_size(char *o, size_t n, uint64_t b)
{
    if (b >= 1000ull * 1000 * 1000)
        snprintf(o, n, "%.1f GB", b / 1e9);
    else if (b >= 1000ull * 1000)
        snprintf(o, n, "%.0f MB", b / 1e6);
    else
        snprintf(o, n, "%.0f KB", b / 1e3 + 0.5);
}

/* Shows msg until OK or Back. */
static void message_screen(const char *title, const char *msg, Col c)
{
    for (;;) {
        int act;

        background();
        nhits = 0;
        header(title);
        text_wrap(72, 170, 1100, 24, c, msg);
        footer("OK", "Back", NULL);
        present();
        act = poll_action(1000);
        mouse_row = -1;
        if (act == A_OK || act == A_BACK || act == A_QUIT || act == A_START)
            return;
    }
}

/* Yes/No question; returns 1 for Yes. */
static int ask_yes_no(const char *title, const char *question, const char *yes)
{
    int sel = 1;

    for (;;) {
        int act;
        float y = 170;

        background();
        nhits = 0;
        header(title);
        y += text_wrap(72, y, 1100, 24, C_TEXT, question) + 30;
        for (int i = 0; i < 2; i++) {
            float bx = 64 + i * 410;

            fill(bx, y, 390, 54, sel == i ? (i ? (Col){ 120, 60, 70, 255 } : C_ACCENT) : (Col){ 30, 38, 60, 255 });
            text(bx + 195, y + 8, 28, sel == i, sel == i && !i ? (Col){ 10, 20, 40, 255 } : C_TEXT, CENTER,
                 i ? "Cancel" : yes);
            hit(bx, y, 390, 54, i);
        }
        footer(sel ? "Cancel" : yes, "Cancel", NULL);
        present();
        act = poll_action(1000);
        if (mouse_row >= 0)
            sel = mouse_row;
        mouse_row = -1;
        if (act == A_LEFT || act == A_RIGHT || act == A_UP || act == A_DOWN)
            sel = !sel;
        else if (act == A_OK)
            return sel == 0;
        else if (act == A_BACK || act == A_QUIT)
            return 0;
    }
}

/* Extracts with a progress screen; B cancels. */
static void install_progress(AddonPlan *p, int game, int replace)
{
    char md[LP_PATH], line[200], a[32], b[32];
    AddonJob *j;
    AddonStatus st;
    int asked_cancel = 0;

    game_mods_dir(game, md, sizeof(md));
    lp_mkdirs(md);
    j = addon_install_start(p, bsdtar_cmd, md, replace);
    if (!j) {
        message_screen("Install add-ons", "Out of memory.", C_BAD);
        return;
    }
    for (;;) {
        int act;
        float f;

        addon_install_status(j, &st);
        if (st.finished)
            break;
        background();
        nhits = 0;
        header("Installing add-on\xe2\x80\xa6");
        text(72, 170, 28, 1, C_TEXT, LEFT, p->name);
        f = st.total_bytes ? (float)((double)st.done_bytes / (double)st.total_bytes) : 0;
        fill(72, 230, 800, 18, (Col){ 30, 38, 60, 255 });
        fill(72, 230, 800 * (f > 1 ? 1 : f), 18, C_ACCENT);
        fmt_size(a, sizeof(a), st.done_bytes);
        fmt_size(b, sizeof(b), st.total_bytes);
        snprintf(line, sizeof(line), "%d / %d files  \xc2\xb7  %s of %s  \xc2\xb7  into %s", st.done_files, st.total_files,
                 a, b, games[game].title);
        text(72, 262, 21, 0, C_DIM, LEFT, line);
        text_wrap(72, 310, 800, 19, C_FAINT, asked_cancel ? "Cancelling\xe2\x80\xa6"
                  : "Files are unpacked into a temporary folder first and only moved into place at the end, "
                    "so cancelling leaves nothing behind.");
        footer(NULL, "Cancel", NULL);
        present();
        act = poll_action(200);
        mouse_row = -1;
        if ((act == A_BACK || act == A_QUIT) && !asked_cancel) {
            asked_cancel = 1;
            addon_install_cancel(j);
        }
    }
    addon_install_free(j);
    if (st.ok) {
        char m[600];

        snprintf(m, sizeof(m), "%s\n\nTo remove it later: Add-ons > %s > Remove. Files it replaced "
                 "are kept and put back then.", st.msg, p->name);
        message_screen("Add-on installed", m, C_GOOD);
    } else {
        message_screen("Add-on not installed", st.msg, C_WARN);
    }
}

/* Reads an archive, shows what it holds and asks before installing. */
static void install_addon(const char *archive)
{
    AddonPlan p;
    char err[300], md[LP_PATH], v[200], a[32], b[32];
    int game, replace = 0, sel = 0, shown_game = -1;
    uint64_t freeb = 0;

    background();
    header("Reading the add-on pack\xe2\x80\xa6");
    text(72, 170, 24, 0, C_DIM, LEFT, base_name(archive));
    present();
    if (addon_scan(bsdtar_cmd, archive, &p, err, sizeof(err)) != 0) {
        message_screen("Install add-ons", err, C_BAD);
        addon_plan_free(&p);
        return;
    }
    game = p.game >= 0 ? p.game : set.game;
    /* rows: 0 target game, 1 existing files (when any), 2 Install, 3 Cancel */
    sel = 2;
    for (;;) {
        int act, ok_space;
        float y = 150;
        uint64_t need;

        if (game != shown_game) {
            game_mods_dir(game, md, sizeof(md));
            addon_check_dest(&p, md);
            freeb = addon_free_bytes(md);
            shown_game = game;
        }
        need = p.total - (replace ? 0 : p.conflict_bytes) + 64ull * 1000 * 1000;
        ok_space = freeb >= need;
        background();
        nhits = 0;
        header("Install add-ons");
        text(72, y, 30, 1, C_TEXT, LEFT, p.name);
        y += 50;
        for (int k = 0; k < AK_COUNT; k++) {
            if (!p.count[k])
                continue;
            fmt_size(a, sizeof(a), p.bytes[k]);
            snprintf(v, sizeof(v), "%s: %d file%s, %s", addon_kind_names[k], p.count[k], p.count[k] == 1 ? "" : "s", a);
            text(90, y, 22, 0, C_TEXT, LEFT, v);
            y += 32;
        }
        if (p.skipped || p.unsafe) {
            snprintf(v, sizeof(v), "Left out: %d file%s that are not textures, movies, music or screens%s",
                     p.skipped + p.unsafe, p.skipped + p.unsafe == 1 ? "" : "s",
                     p.unsafe ? " (including links or unsafe paths)" : "");
            text(90, y, 19, 0, C_FAINT, LEFT, v);
            y += 28;
        }
        y += 12;
        /* row 0: target game */
        snprintf(v, sizeof(v), "%s%s", games[game].title, games[game].available ? "" : "  (not playable yet)");
        if (sel == 0)
            sel_bar(64, y - 6, 800, 44);
        text(90, y, 23, sel == 0, C_TEXT, LEFT, "Install for");
        text(792, y + 1, 23, 0, p.game >= 0 && game != p.game ? C_WARN : C_TEXT, RIGHT, v);
        tri(792 - text_w(v, 23, 0) - 22, y + 16, 13, 0, sel == 0 ? C_ACCENT : C_FAINT);
        tri(816, y + 16, 13, 1, sel == 0 ? C_ACCENT : C_FAINT);
        hit(64, y - 6, 800, 44, 0);
        y += 48;
        if (p.conflicts) {
            fmt_size(a, sizeof(a), p.conflict_bytes);
            snprintf(v, sizeof(v), "%s", replace ? "Replace (yours are kept for undo)" : "Keep mine");
            if (sel == 1)
                sel_bar(64, y - 6, 800, 44);
            snprintf(err, sizeof(err), "%d file%s already there", p.conflicts, p.conflicts == 1 ? " is" : "s are");
            text(90, y, 23, sel == 1, C_WARN, LEFT, err);
            text(792, y + 1, 23, 0, C_TEXT, RIGHT, v);
            tri(792 - text_w(v, 23, 0) - 22, y + 16, 13, 0, sel == 1 ? C_ACCENT : C_FAINT);
            tri(816, y + 16, 13, 1, sel == 1 ? C_ACCENT : C_FAINT);
            hit(64, y - 6, 800, 44, 1);
            y += 48;
        }
        y += 6;
        snprintf(v, sizeof(v), "Install these into %s's mods folder?", games[game].title);
        text(72, y, 25, 1, C_TEXT, LEFT, v);
        y += 40;
        fmt_size(a, sizeof(a), need);
        fmt_size(b, sizeof(b), freeb);
        snprintf(v, sizeof(v), "Needs %s, %s free.%s", a, b, ok_space ? "" : "  Not enough space: free some up first.");
        text(72, y, 20, 0, ok_space ? C_DIM : C_BAD, LEFT, v);
        y += 40;
        for (int i = 0; i < 2; i++) {
            float bx = 64 + i * 410;
            int r = 2 + i, dim = i == 0 && !ok_space;

            fill(bx, y, 390, 54, sel == r ? (i ? (Col){ 120, 60, 70, 255 } : dim ? (Col){ 70, 80, 105, 255 } : C_ACCENT)
                                          : (Col){ 30, 38, 60, 255 });
            text(bx + 195, y + 8, 28, sel == r, dim ? C_FAINT : sel == r && !i ? (Col){ 10, 20, 40, 255 } : C_TEXT,
                 CENTER, i ? "Cancel" : "Install");
            hit(bx, y, 390, 54, r);
        }
        snprintf(err, sizeof(err), "Goes into mods%c%s%c in the mods folder next to the AppImage.", LP_SEP,
                 games[game].id, LP_SEP);
        text_wrap(920, 150, 300, 19, C_DIM, err);
        text_wrap(920, 230, 300, 18, C_FAINT,
                  "Only textures, movies, music, screens and Event Theatre files are unpacked; programs and "
                  "anything else in the archive are left out. Remove an add-on again under Add-ons.");
        footer(sel == 3 ? "Cancel" : sel == 2 ? "Install" : "Change", "Cancel", NULL);
        present();
        act = poll_action(1000);
        if (mouse_row >= 0)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_QUIT:
        case A_BACK:
            addon_plan_free(&p);
            return;
        case A_UP:
            sel = sel == 3 ? (p.conflicts ? 1 : 0) : sel == 2 ? (p.conflicts ? 1 : 0) : sel == 1 ? 0 : 2;
            break;
        case A_DOWN:
            sel = sel == 0 ? (p.conflicts ? 1 : 2) : sel == 1 ? 2 : 0;
            break;
        case A_LEFT:
        case A_RIGHT:
        case A_OK:
            if (sel == 0)
                game = (game + (act == A_LEFT ? 2 : 1)) % 3;
            else if (sel == 1)
                replace = !replace;
            else if (act != A_OK)
                sel = sel == 2 ? 3 : 2;
            else if (sel == 3) {
                addon_plan_free(&p);
                return;
            } else if (ok_space) {
                install_progress(&p, game, replace);
                addon_plan_free(&p);
                return;
            }
            break;
        case A_START:
            if (ok_space) {
                install_progress(&p, game, replace);
                addon_plan_free(&p);
                return;
            }
            break;
        }
    }
}

/* Add-ons: install a pack, or remove an installed one. */
/* ---- Controls: free button mapping, per game ----
 *
 * The games read <data>/<ep>/controls.txt (XENO_PC_CONTROLS, pc_buttons.c):
 * one line per PS2 button that differs from its default, "CROSS pad=b key=Z"
 * (SDL controller button / trigger names and SDL scancode names). Defaults
 * follow the Controller row's layout, so only changed fields are written and
 * a later layout change still moves the untouched face buttons. */
#define CT_N 16
#define CT_LT 100
#define CT_RT 101
#define CT_NONE (-1)

/* PS2 pad bits 0..15, as the games number them */
static const char *const ct_ps2[CT_N] = {
    "SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT",
    "L2", "R2", "L1", "R1", "TRIANGLE", "CIRCLE", "CROSS", "SQUARE",
};
static const char *const ct_ps2_label[CT_N] = {
    "SELECT", "L3", "R3", "START", "Up", "Right", "Down", "Left",
    "L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross", "Square",
};
/* display order: face buttons, shoulders, sticks, Start/Select, D-pad */
static const int ct_order[CT_N] = { 14, 13, 15, 12, 10, 11, 8, 9, 1, 2, 3, 0, 4, 6, 7, 5 };
/* what each button does, per episode ("" when it has no use worth naming) */
static const char *const ct_does[2][CT_N] = {
    {   /* Episode I */
        "Title: quit game \xc2\xb7 card game: help", "Not used", "Not used", "Pause \xc2\xb7 skip a cutscene (pause menu)",
        "Menu cursor", "Menu cursor", "Menu cursor", "Menu cursor",
        "Menus: page \xc2\xb7 minigames", "Walk (hold) \xc2\xb7 switch view", "Pick target \xc2\xb7 battle: change character",
        "Pick target \xc2\xb7 battle: Boost", "Main menu \xc2\xb7 battle: attack", "Confirm, talk, examine \xc2\xb7 battle: attack",
        "Cancel \xc2\xb7 battle: command menu", "Battle: attack \xc2\xb7 menus: extra command",
    },
    {   /* Episode II */
        "", "", "", "Pause \xc2\xb7 menus: change leader",
        "Menu cursor \xc2\xb7 switch pages", "Menu cursor \xc2\xb7 switch pages", "Menu cursor", "Menu cursor",
        "", "", "Pick target \xc2\xb7 switch pages", "Pick target \xc2\xb7 switch pages",
        "Main menu \xc2\xb7 battle", "Confirm, talk \xc2\xb7 battle", "Cancel, back", "Battle",
    },
};

static int ct_pad[CT_N], ct_key[CT_N];

static void ct_default_pad(int *out)
{
    static const int common[CT_N] = {
        SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK,
        SDL_CONTROLLER_BUTTON_START, SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
        SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT, CT_LT, CT_RT,
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
        SDL_CONTROLLER_BUTTON_Y, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_X,
    };

    memcpy(out, common, sizeof(common));
    if (pad_get() != 0) {       /* Xbox, Switch: A confirms (Circle), B cancels (Cross) */
        out[13] = SDL_CONTROLLER_BUTTON_A;
        out[14] = SDL_CONTROLLER_BUTTON_B;
    }
    if (pad_get() == 2) {       /* Switch, by label: X on top, Y on the left */
        out[12] = SDL_CONTROLLER_BUTTON_X;
        out[15] = SDL_CONTROLLER_BUTTON_Y;
    }
}

static void ct_default_keys(int *out)
{
    static const int keys[CT_N] = {
        SDL_SCANCODE_BACKSPACE, 0, 0, SDL_SCANCODE_RETURN, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT,
        SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_Q, SDL_SCANCODE_W,
        SDL_SCANCODE_S, SDL_SCANCODE_X, SDL_SCANCODE_Z, SDL_SCANCODE_A,
    };

    memcpy(out, keys, sizeof(keys));
}

static void ct_path(int game, char *out, size_t n)
{
    snprintf(out, n, "%s%c%s%ccontrols.txt", data_dir, LP_SEP, games[game].id, LP_SEP);
}

static const char *ct_pad_id(int p)
{
    return p == CT_LT ? "lefttrigger" : p == CT_RT ? "righttrigger" : p < 0 ? "none"
         : SDL_GameControllerGetStringForButton((SDL_GameControllerButton)p);
}

static void ct_load(int game)
{
    char path[LP_PATH + 32], line[256];
    FILE *f;

    ct_default_pad(ct_pad);
    ct_default_keys(ct_key);
    ct_path(game, path, sizeof(path));
    if (!(f = fopen(path, "r")))
        return;
    while (fgets(line, sizeof(line), f)) {
        char name[32], *p;
        int i;

        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '#' || sscanf(line, "%31s", name) != 1)
            continue;
        for (i = 0; i < CT_N && strcmp(name, ct_ps2[i]); i++)
            ;
        if (i == CT_N)
            continue;
        if ((p = strstr(line, "pad="))) {
            char v[32];

            if (sscanf(p + 4, "%31s", v) == 1) {
                if (!strcmp(v, "none")) ct_pad[i] = CT_NONE;
                else if (!strcmp(v, "lefttrigger")) ct_pad[i] = CT_LT;
                else if (!strcmp(v, "righttrigger")) ct_pad[i] = CT_RT;
                else if (SDL_GameControllerGetButtonFromString(v) != SDL_CONTROLLER_BUTTON_INVALID)
                    ct_pad[i] = SDL_GameControllerGetButtonFromString(v);
            }
        }
        if ((p = strstr(line, "key="))) {
            p += 4;
            if (!strcmp(p, "none")) ct_key[i] = 0;
            else if (SDL_GetScancodeFromName(p) != SDL_SCANCODE_UNKNOWN) ct_key[i] = SDL_GetScancodeFromName(p);
        }
    }
    fclose(f);
}

static void ct_save(int game)
{
    char path[LP_PATH + 32], dir[LP_PATH + 8];
    int dp[CT_N], dk[CT_N];
    FILE *f;

    ct_default_pad(dp);
    ct_default_keys(dk);
    snprintf(dir, sizeof(dir), "%s%c%s", data_dir, LP_SEP, games[game].id);
    lp_mkdirs(dir);
    ct_path(game, path, sizeof(path));
    if (!(f = fopen(path, "w")))
        return;
    fprintf(f, "# Button mapping (Settings > Controller in the launcher). Lines only for buttons that differ\n"
               "# from the defaults: <PS2 button> pad=<SDL controller button> key=<SDL key name>\n");
    for (int i = 0; i < CT_N; i++) {
        if (ct_pad[i] == dp[i] && ct_key[i] == dk[i])
            continue;
        fprintf(f, "%s", ct_ps2[i]);
        if (ct_pad[i] != dp[i])
            fprintf(f, " pad=%s", ct_pad_id(ct_pad[i]));
        if (ct_key[i] != dk[i])
            fprintf(f, " key=%s", ct_key[i] ? SDL_GetScancodeName((SDL_Scancode)ct_key[i]) : "none");
        fprintf(f, "\n");
    }
    fclose(f);
}

static int ct_custom(int game)
{
    int dp[CT_N], dk[CT_N];

    ct_load(game);
    ct_default_pad(dp);
    ct_default_keys(dk);
    return memcmp(dp, ct_pad, sizeof(dp)) || memcmp(dk, ct_key, sizeof(dk));
}

/* A controller control's name in the chosen layout's words. */
static const char *ct_phys_label(int p)
{
    static const char *const names[3][15] = {
        { "Cross", "Circle", "Square", "Triangle", "SELECT", "PS", "START", "L3", "R3", "L1", "R1",
          "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right" },
        { "A", "B", "X", "Y", "View", "Guide", "Menu", "LS", "RS", "LB", "RB",
          "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right" },
        { "A", "B", "X", "Y", "-", "Home", "+", "LS", "RS", "L", "R",
          "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right" },
    };
    int l = pad_get();

    if (p == CT_LT) return l == 0 ? "L2" : l == 1 ? "LT" : "ZL";
    if (p == CT_RT) return l == 0 ? "R2" : l == 1 ? "RT" : "ZR";
    if (p >= 0 && p < 15) return names[l][p];
    if (p >= 0) return SDL_GameControllerGetStringForButton((SDL_GameControllerButton)p);
    return "none";
}

/* The controller control as a button glyph in the layout's style. */
static void ct_badge(float x, float cy, int p)
{
    static const Col xb[4] = { { 110, 200, 80, 255 }, { 230, 80, 70, 255 }, { 80, 150, 240, 255 }, { 240, 200, 60, 255 } };
    Col dark = { 26, 30, 40, 255 }, ring = { 90, 100, 125, 255 };
    int l = pad_get();

    if (p >= SDL_CONTROLLER_BUTTON_A && p <= SDL_CONTROLLER_BUTTON_Y) {
        disc_shape(x + 11, cy, 11, ring);
        disc_shape(x + 11, cy, 9.8f, dark);
        if (l == 0) {           /* PlayStation: the symbol in its colour */
            static const Col ps[4] = { { 130, 160, 255, 255 }, { 255, 110, 120, 255 }, { 255, 140, 210, 255 },
                                       { 90, 220, 170, 255 } };
            Col c = ps[p];

            if (p == SDL_CONTROLLER_BUTTON_A) {
                text(x + 11, cy - 10.5f, 19, 2, c, CENTER, "\xc3\x97");
            } else if (p == SDL_CONTROLLER_BUTTON_B) {
                disc_shape(x + 11, cy, 5.5f, c);
                disc_shape(x + 11, cy, 3.8f, dark);
            } else if (p == SDL_CONTROLLER_BUTTON_X) {
                fill(x + 6.5f, cy - 4.5f, 9, 9, c);
                fill(x + 8, cy - 3, 6, 6, dark);
            } else {
                SDL_Vertex v[3];
                SDL_Color col = { c.r, c.g, c.b, c.a };
                float px[3] = { x + 11, x + 16.5f, x + 5.5f }, py[3] = { cy - 5.5f, cy + 4, cy + 4 };

                for (int i = 0; i < 3; i++) {
                    v[i].position.x = ox + px[i] * ui;
                    v[i].position.y = oy + py[i] * ui;
                    v[i].color = col;
                    v[i].tex_coord.x = v[i].tex_coord.y = 0;
                }
                SDL_RenderGeometry(ren, NULL, v, 3, NULL, 0);
            }
        } else {
            text(x + 11, cy - 8, 14, 2, l == 1 ? xb[p] : C_TEXT, CENTER, ct_phys_label(p));
        }
        return;
    }
    if (p == CT_NONE) {
        text(x + 2, cy - 8, 14, 0, C_FAINT, LEFT, "none");
        return;
    }
    {
        const char *s = ct_phys_label(p);
        float w = text_w(s, 13, 2) + 16;

        rfill(x, cy - 11, w, 22, 6, ring);
        rfill(x + 1, cy - 10, w - 2, 20, 5, dark);
        text(x + w / 2, cy - 7.5f, 13, 2, C_TEXT, CENTER, s);
    }
}

static void ct_keycap(float x, float cy, int k)
{
    const char *s = k ? SDL_GetScancodeName((SDL_Scancode)k) : "none";
    float w;

    if (!k) {
        text(x + 2, cy - 8, 14, 0, C_FAINT, LEFT, s);
        return;
    }
    w = text_w(s, 13, 2) + 16;
    rfill(x, cy - 11, w, 22, 6, (Col){ 236, 240, 248, 235 });
    text(x + w / 2, cy - 7.5f, 13, 2, (Col){ 12, 16, 26, 255 }, CENTER, s);
}

/* Waits for the new control: a controller button or trigger (col 0) or a
 * key (col 1). Escape, or 8 seconds, cancels. Returns 1 with *out set. */
static int ct_capture(int col, int ps2, int *out)
{
    Uint32 until = SDL_GetTicks() + 8000;
    char msg[200];
    SDL_Event e;

    snprintf(msg, sizeof(msg), "%s for %s", col ? "Press a key" : "Press a controller button",
             ct_ps2_label[ps2]);
    for (;;) {
        int d;

        fill(240, 260, 800, 180, (Col){ 18, 24, 40, 250 });
        fill(240, 260, 800, 2, C_ACCENT);
        text(640, 300, 30, 1, C_TEXT, CENTER, msg);
        text(640, 360, 20, 0, C_DIM, CENTER, col ? "Esc cancels" : "Esc on the keyboard, or waiting, cancels");
        present();
        d = script_action();    /* testing: "pad:<name>" or "key:<name>" in XENO_LAUNCHER_SCRIPT */
        if (d >= 0) {
            if (!col && !strncmp(script_word, "pad:", 4)) {
                *out = !strcmp(script_word + 4, "lefttrigger") ? CT_LT : !strcmp(script_word + 4, "righttrigger") ? CT_RT
                     : SDL_GameControllerGetButtonFromString(script_word + 4);
                return *out != SDL_CONTROLLER_BUTTON_INVALID;
            }
            if (col && !strncmp(script_word, "key:", 4)) {
                *out = SDL_GetScancodeFromName(script_word + 4);
                return *out != SDL_SCANCODE_UNKNOWN;
            }
            return 0;
        }
        if ((Sint32)(SDL_GetTicks() - until) >= 0)
            return 0;
        if (!SDL_WaitEventTimeout(&e, 100))
            continue;
        if (e.type == SDL_QUIT)
            return 0;
        if (e.type == SDL_KEYDOWN && !e.key.repeat) {
            if (e.key.keysym.scancode == SDL_SCANCODE_ESCAPE)
                return 0;
            if (col) {
                *out = e.key.keysym.scancode;
                return 1;
            }
        }
        if (!col && e.type == SDL_CONTROLLERBUTTONDOWN) {
            *out = e.cbutton.button;
            return 1;
        }
        if (!col && e.type == SDL_CONTROLLERAXISMOTION && e.caxis.value > 16000 &&
            (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) {
            *out = e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? CT_LT : CT_RT;
            return 1;
        }
    }
}

/* Waits until no controller button or trigger is held (so the press that
 * opened the capture, or the captured one, does not act again). */
static void ct_release(void)
{
    for (int t = 0; t < 100; t++) {
        int held = 0;
        SDL_Event e;

        while (SDL_PollEvent(&e))
            ;
        for (int i = 0; i < 8; i++) {
            if (!pads[i])
                continue;
            for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++)
                held |= SDL_GameControllerGetButton(pads[i], (SDL_GameControllerButton)b);
            held |= SDL_GameControllerGetAxis(pads[i], SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8000;
            held |= SDL_GameControllerGetAxis(pads[i], SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8000;
        }
        if (!held)
            return;
        SDL_Delay(20);
    }
}

static void controls_screen(void)
{
    int sel = 0, col = 0, game = set.game;
    const int rows = CT_N + 2;          /* the buttons, Restore defaults, Back */

    ct_load(game);
    for (;;) {
        char sub[120];
        int act;

        background();
        nhits = 0;
        snprintf(sub, sizeof(sub), "Controls  \xc2\xb7  %s  \xc2\xb7  %s icons", games[game].title, pad_names[pad_get()]);
        header(sub);
        text(VW - 72, 96, 15, 0, C_FAINT, RIGHT,
             sel < CT_N ? "Left/Right: controller or keyboard column. A button already in use is swapped."
                        : sel == CT_N ? "Every button back to its default for this episode and layout." : "");
        text(84, 128, 13, 2, C_FAINT, LEFT, "WHAT IT DOES");
        text(560, 128, 13, 2, C_FAINT, LEFT, "PS2 BUTTON");
        text(730, 128, 13, 2, C_FAINT, LEFT, "CONTROLLER");
        text(930, 128, 13, 2, C_FAINT, LEFT, "KEYBOARD");
        for (int r = 0; r < rows; r++) {
            float y = 150 + r * 26.0f + (r >= CT_N ? 8 : 0), cy = y + 12;

            if (r == sel) {
                rfill(64, y - 1, 1152, 25, 8, (Col){ 255, 255, 255, 26 });
                if (r >= CT_N)
                    focus_ring(64, y - 1, 1152, 25, 8);
            }
            hit(64, y - 1, 1152, 25, r);
            if (r < CT_N) {
                int i = ct_order[r];
                const char *d = ct_does[game > 1 ? 1 : game][i];

                text(84, y + 3, 16, r == sel, d[0] ? C_TEXT : C_FAINT, LEFT, d[0] ? d : "-");
                text(560, y + 3, 16, 0, C_DIM, LEFT, ct_ps2_label[i]);
                if (r == sel)
                    focus_ring(col ? 918 : 718, y - 1, 190, 25, 8);
                ct_badge(730, cy, ct_pad[i]);
                ct_keycap(930, cy, ct_key[i]);
            } else {
                text(84, y + 3, 16, r == sel, r == CT_N ? C_WARN : C_TEXT, LEFT,
                     r == CT_N ? "Restore defaults" : "Back");
            }
        }
        footer(sel < CT_N ? "Change" : sel == CT_N ? "Restore" : "Back", "Back", NULL);
        present();
        act = poll_action(1000);
        if (mouse_row >= 0) {
            sel = mouse_row;
            if (mouse_side)
                col = mouse_side > 0;
        }
        mouse_row = -1;
        mouse_side = 0;
        switch (act) {
        case A_UP: sel = sel ? sel - 1 : rows - 1; break;
        case A_DOWN: sel = (sel + 1) % rows; break;
        case A_LEFT: col = 0; break;
        case A_RIGHT: col = 1; break;
        case A_QUIT: SDL_PushEvent(&(SDL_Event){ .type = SDL_QUIT }); return;
        case A_BACK: return;
        case A_OK:
            if (sel == CT_N) {
                if (ask_yes_no("Restore defaults", "Put every button back to its default for this episode?", "Restore")) {
                    ct_default_pad(ct_pad);
                    ct_default_keys(ct_key);
                    ct_save(game);
                }
            } else if (sel > CT_N) {
                return;
            } else {
                int i = ct_order[sel], v, *m = col ? ct_key : ct_pad;

                ct_release();
                if (ct_capture(col, i, &v)) {
                    for (int j = 0; j < CT_N; j++)      /* swap with the button that had it */
                        if (j != i && m[j] == v)
                            m[j] = m[i];
                    m[i] = v;
                    ct_save(game);
                }
                ct_release();
            }
            break;
        }
    }
}

static void addons_screen(void)
{
    int sel = 0;

    for (;;) {
        AddonInstalled inst[48];
        int owner[48], n = 0, rows, act;
        char md[LP_PATH], line[300];

        for (int g = 0; g < 3 && n < 48; g++) {
            int k;

            game_mods_dir(g, md, sizeof(md));
            k = addon_list_installed(md, inst + n, 48 - n);
            for (int i = 0; i < k; i++)
                owner[n + i] = g;
            n += k;
        }
        rows = n + 2;
        if (sel >= rows)
            sel = rows - 1;
        background();
        nhits = 0;
        header("Add-ons");
        for (int i = 0; i < rows && i < 10; i++) {
            float y = 160 + i * 48;

            if (i == 0)
                snprintf(line, sizeof(line), "Install an add-on pack (.zip or .7z)\xe2\x80\xa6");
            else if (i <= n)
                snprintf(line, sizeof(line), "%s  \xc2\xb7  %s  (%d files)", games[owner[i - 1]].title, inst[i - 1].name,
                         inst[i - 1].files);
            else
                snprintf(line, sizeof(line), "Back");
            if (i == sel)
                sel_bar(64, y - 4, 820, 44);
            text(84, y + 4, 23, i == sel, i == 0 ? C_ACCENT : C_TEXT, LEFT, line);
            hit(64, y - 4, 820, 44, i);
        }
        text_wrap(920, 160, 300, 20, C_DIM,
                  sel == 0 ? "HD textures, upscaled movies, music, title screens and Event Theatre previews. "
                             "You can also drop a .zip or .7z on this window."
                  : sel <= n ? "Press to remove this add-on. Files it replaced are put back."
                             : "Back to the settings.");
        if (!n)
            text_wrap(920, 300, 300, 18, C_FAINT, "No add-ons installed yet.");
        footer(sel == 0 ? "Choose" : sel <= n ? "Remove" : "Back", "Back", NULL);
        present();
        act = poll_action(1000);
        if (dropped_file[0]) {
            char f[LP_PATH];

            snprintf(f, sizeof(f), "%s", dropped_file);
            dropped_file[0] = 0;
            if (addon_is_archive(f))
                install_addon(f);
            continue;
        }
        if (mouse_row >= 0)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel ? sel - 1 : rows - 1; break;
        case A_DOWN: sel = (sel + 1) % rows; break;
        case A_QUIT: SDL_PushEvent(&(SDL_Event){ .type = SDL_QUIT }); return;
        case A_BACK: return;
        case A_OK:
            if (sel == 0) {
                char p[LP_PATH];
                int r;

                browse_archives = 1;
                r = browse(p, sizeof(p));
                browse_archives = 0;
                if (r == 1)
                    install_addon(p);
            } else if (sel <= n) {
                char q[400], msg[200];

                snprintf(q, sizeof(q), "Remove \"%s\" from %s? Its %d file%s are deleted; files it replaced are put back.",
                         inst[sel - 1].name, games[owner[sel - 1]].title, inst[sel - 1].files,
                         inst[sel - 1].files == 1 ? "" : "s");
                if (ask_yes_no("Remove add-on", q, "Remove")) {
                    game_mods_dir(owner[sel - 1], md, sizeof(md));
                    addon_remove(md, inst[sel - 1].id, msg, sizeof(msg));
                    message_screen("Add-on removed", msg, C_GOOD);
                }
            } else {
                return;
            }
            break;
        }
    }
}

/* ---- updates and versions (update.c) ---- */

/* "0.1.7-4c5ef0a" out of Xenosaga-Trilogy-0.1.7-4c5ef0a-x86_64.AppImage */
static void asset_label(const char *asset, char *out, size_t n)
{
    const char *p = asset, *pre = "Xenosaga-Trilogy-", *suf = "-x86_64.AppImage";
    size_t len;

    if (!strncmp(p, pre, strlen(pre)))
        p += strlen(pre);
    len = strlen(p);
    if (len > strlen(suf) && !strcmp(p + len - strlen(suf), suf))
        len -= strlen(suf);
    snprintf(out, n, "%.*s", (int)len, p);
}

/* Downloads with a progress screen; B cancels. 1 = downloaded and checked. */
static int download_screen(const UpRelease *r)
{
    UpDownload d;
    int asked_cancel = 0;

    if (up_download_start(r) != 0) {
        up_download_status(&d);
        message_screen("Download", d.msg[0] ? d.msg : "A download is already running.", C_WARN);
        up_download_forget();
        return 0;
    }
    for (;;) {
        char line[200], a[32], b[32];
        float f;
        int act;

        up_download_status(&d);
        if (d.state != UP_BUSY)
            break;
        background();
        nhits = 0;
        header("Updates");
        snprintf(line, sizeof(line), "Downloading version %s%s", r->version,
                 r->prerelease ? "  (Steam Deck test)" : "");
        text(72, 170, 28, 1, C_TEXT, LEFT, line);
        f = d.total ? (float)((double)d.done / (double)d.total) : 0;
        rfill(72, 230, 800, 16, 8, (Col){ 255, 255, 255, 30 });
        if (f > 0.01f)
            rfill(72, 230, 800 * (f > 1 ? 1 : f), 16, 8, C_ACCENT);
        fmt_size(a, sizeof(a), (uint64_t)d.done);
        fmt_size(b, sizeof(b), (uint64_t)d.total);
        snprintf(line, sizeof(line), "%s of %s  \xc2\xb7  %d%%", a, b, (int)(f * 100));
        text(72, 262, 21, 0, C_DIM, LEFT, d.msg[0] ? d.msg : line);
        text_wrap(72, 310, 800, 19, C_FAINT, asked_cancel ? "Cancelling\xe2\x80\xa6"
                  : "The file goes into a separate folder and is checked against GitHub's checksum before it can be "
                    "used. The version you have now stays as it is until you choose to switch.");
        footer(NULL, "Cancel", NULL);
        present();
        act = poll_action(200);
        mouse_row = -1;
        if ((act == A_BACK || act == A_QUIT) && !asked_cancel) {
            asked_cancel = 1;
            up_download_cancel();
        }
    }
    up_download_forget();
    if (d.state == UP_DONE)
        return 1;
    message_screen("Download", d.msg, asked_cancel ? C_DIM : C_WARN);
    return 0;
}

/* What a version's row says about it being used: NULL when it is not. */
static const char *use_label(const char *asset)
{
    if (set.up_play[0])
        return !strcmp(asset, set.up_play) ? "In use" : NULL;
    if (!strcmp(asset, up_active()))
        return strcmp(asset, XL_ASSET) ? "In use after restart" : "In use";
    return NULL;
}

/*
 * Asks and switches to a kept version. A newer one replaces the AppImage
 * (it has this Updates screen too) and the launcher offers to restart. An
 * older one (or another build of this version) is played behind this
 * launcher instead: the AppImage stays as it is, so this screen stays
 * reachable, and Launch starts that version's game. 1 = restart now.
 */
static int switch_version(const char *asset, const char *version)
{
    char q[700], msg[300], ver[64];

    up_asset_version(asset, ver, sizeof(ver));
    if (!strcmp(asset, XL_ASSET) && !strcmp(up_active(), XL_ASSET)) {       /* back to this launcher's own */
        snprintf(q, sizeof(q), "Go back to version %s, the one this launcher came with?", version);
        if (!ask_yes_no("Switch version", q, "Switch"))
            return 0;
        set.up_play[0] = 0;
        up_set_keep("");
        save_up_settings();
        snprintf(q, sizeof(q), "Done. Launch starts version %s again.", version);
        message_screen("Switch version", q, C_GOOD);
        return 0;
    }
    if (up_version_cmp(ver, XL_VERSION) <= 0) {
        if (!up_runnable(asset)) {
            message_screen("Switch version", "That version is not on this computer (any more).", C_WARN);
            return 0;
        }
        snprintf(q, sizeof(q), "Play version %s from now on?\n\nThis launcher stays as it is, so you can come back to this "
                 "screen and switch again at any time. Launch then starts version %s's game with your settings "
                 "(settings it does not know yet are left out). Saves and add-ons stay as they are.", version, version);
        if (!ask_yes_no("Switch version", q, "Play this version"))
            return 0;
        snprintf(set.up_play, sizeof(set.up_play), "%s", asset);
        up_set_keep(asset);
        save_up_settings();
        snprintf(q, sizeof(q), "Done. Launch now starts version %s.", version);
        message_screen("Switch version", q, C_GOOD);
        return 0;
    }
    snprintf(q, sizeof(q), "Update to version %s?\n\nThe version you have now is kept on this computer, so you can switch "
             "back here at any time. Your settings, saves and add-ons stay as they are.", version);
    if (!ask_yes_no("Switch version", q, "Update"))
        return 0;
    background();
    nhits = 0;
    header("Updates");
    text(72, 170, 28, 1, C_TEXT, LEFT, "Switching\xe2\x80\xa6");
    present();
    if (up_activate(asset, msg, sizeof(msg)) != 0) {
        message_screen("Switch version", msg, C_WARN);
        return 0;
    }
    set.up_play[0] = 0;             /* the new launcher plays its own game */
    up_set_keep("");
    save_up_settings();
    snprintf(q, sizeof(q), "Version %s is ready. Restart the launcher now to use it?\n\n(Otherwise it starts the next "
             "time you open the launcher.)", version);
    return ask_yes_no("Switch version", q, "Restart now");
}

enum { UR_MAIN, UR_AUTO, UR_TESTS, UR_REL, UR_LOCAL, UR_BACK };

/* Returns 1 when the launcher should restart into the version switched to. */
static int updates_screen(void)
{
    int sel = 0, top = 0;
    char locals[24][160];

    if (up_check_state() != UP_BUSY && up_check_state() != UP_DONE)
        up_check_start();
    for (;;) {
        const UpRelease *r, *nw = up_newer(set.up_tests);
        int n = up_releases(&r), nl, rows = 0, act, st = up_check_state(), kind[UP_MAX + 32], idx[UP_MAX + 32];
        const int visible = 9;
        char line[300], v[160];

        /* rows: update / check, the two options, the releases, the other kept versions, Back */
        kind[rows] = UR_MAIN, idx[rows++] = 0;
        kind[rows] = UR_AUTO, idx[rows++] = 0;
        kind[rows] = UR_TESTS, idx[rows++] = 0;
        for (int i = 0; i < n; i++)
            if (set.up_tests || !r[i].prerelease || use_label(r[i].asset))
                kind[rows] = UR_REL, idx[rows++] = i;
        nl = up_local_list(locals, 24);
        {
            int in_list = 0;

            for (int i = 0; i < n; i++)
                in_list |= !strcmp(r[i].asset, XL_ASSET);
            if (!in_list && up_appimage()[0] && nl < 24) {      /* this build, when it is no release */
                int dup = 0;

                for (int k = 0; k < nl; k++)
                    dup |= !strcmp(locals[k], XL_ASSET);
                if (!dup)
                    snprintf(locals[nl++], 160, "%s", XL_ASSET);
            }
        }
        for (int k = 0; k < nl; k++) {
            int shown = 0;

            for (int i = 0; i < rows; i++)
                shown |= kind[i] == UR_REL && !strcmp(r[idx[i]].asset, locals[k]);
            if (!shown)
                kind[rows] = UR_LOCAL, idx[rows++] = k;
        }
        kind[rows] = UR_BACK, idx[rows++] = 0;
        if (sel >= rows)
            sel = rows - 1;
        if (sel < top)
            top = sel;
        if (sel >= top + visible)
            top = sel - visible + 1;

        background();
        nhits = 0;
        if (set.up_play[0]) {
            up_asset_version(set.up_play, v, sizeof(v));
            snprintf(line, sizeof(line), "Updates  \xc2\xb7  launcher %s  \xc2\xb7  playing version %s", up_version(), v);
        } else {
            snprintf(line, sizeof(line), "Updates  \xc2\xb7  this version: %s", up_version());
        }
        header(line);
        for (int i = top; i < rows && i < top + visible; i++) {
            float y = 160 + (i - top) * 48;
            const char *right = NULL;
            Col lc = C_TEXT, rc = C_FAINT;

            switch (kind[i]) {
            case UR_MAIN:
                if (nw)
                    snprintf(line, sizeof(line), "Update to version %s", nw->version), lc = C_GOOD;
                else if (st == UP_BUSY)
                    snprintf(line, sizeof(line), "Checking for updates\xe2\x80\xa6"), lc = C_DIM;
                else if (st == UP_DONE)
                    snprintf(line, sizeof(line), "Up to date  \xc2\xb7  check again"), lc = C_DIM;
                else
                    snprintf(line, sizeof(line), "Check for updates"), lc = C_ACCENT;
                break;
            case UR_AUTO:
                snprintf(line, sizeof(line), "Check when the launcher opens");
                right = set.up_check ? "On" : "Off", rc = C_TEXT;
                break;
            case UR_TESTS:
                snprintf(line, sizeof(line), "Show Steam Deck test versions");
                right = set.up_tests ? "On" : "Off", rc = C_TEXT;
                break;
            case UR_REL: {
                const UpRelease *e = &r[idx[i]];

                snprintf(line, sizeof(line), "%s  \xc2\xb7  %s%s", e->version, e->date, e->prerelease ? "  \xc2\xb7  test" : "");
                if (e->prerelease)
                    lc = C_WARN;
                if (use_label(e->asset))
                    right = use_label(e->asset), rc = C_GOOD;
                else if (up_have(e->asset))
                    right = "Downloaded", rc = C_ACCENT;
                else
                    fmt_size(v, sizeof(v), (uint64_t)e->size), right = v;
                break;
            }
            case UR_LOCAL:
                asset_label(locals[idx[i]], v, sizeof(v));
                snprintf(line, sizeof(line), "%s  \xc2\xb7  kept on this computer", v);
                lc = C_DIM;
                if (use_label(locals[idx[i]]))
                    right = use_label(locals[idx[i]]), rc = C_GOOD;
                break;
            case UR_BACK:
                snprintf(line, sizeof(line), "Back");
                break;
            }
            if (i == sel)
                sel_bar(64, y - 4, 800, 44);
            text(84, y + 4, 23, i == sel, lc, LEFT, line);
            if (right) {
                int arrows = kind[i] == UR_AUTO || kind[i] == UR_TESTS;
                Col ac = i == sel ? C_ACCENT : C_FAINT;

                text(arrows ? 822 : 844, y + 6, 20, 0, rc, RIGHT, right);
                if (arrows) {
                    text(844, y + 4, 22, 1, ac, RIGHT, "\xe2\x80\xba");
                    text(822 - text_w(right, 20, 0) - 12, y + 4, 22, 1, ac, RIGHT, "\xe2\x80\xb9");
                }
            }
            hit(64, y - 4, 800, 44, i);
        }
        if (top > 0)
            text(464, 134, 18, 0, C_FAINT, CENTER, "\xe2\x80\xa6");
        if (top + visible < rows)
            text(464, 160 + visible * 48 - 6, 18, 0, C_FAINT, CENTER, "\xe2\x80\xa6");

        /* right column: what the focused row does */
        {
            const float px = 888, pw = VW - 72 - px, tx = px + 24, tw = pw - 48;
            float hy = 156 + 22;

            panel(px, 156, pw, VH - 56 - 24 - 156);
            wrap_max_y = VH - 56 - 24 - 20;
            switch (kind[sel]) {
            case UR_MAIN:
                if (nw) {
                    snprintf(line, sizeof(line), "Version %s", nw->version);
                    text(tx, hy, 22, 1, C_GOOD, LEFT, line);
                    hy += 32;
                    text(tx, hy, 18, 0, C_FAINT, LEFT, nw->date);
                    hy += 32;
                    text_wrap(tx, hy, tw, 17, C_DIM, nw->notes);
                } else {
                    hy += text_wrap(tx, hy, tw, 20, C_TEXT, st == UP_FAILED ? up_check_error()
                                    : st == UP_BUSY ? "Asking GitHub for the list of versions\xe2\x80\xa6"
                                    : st == UP_DONE ? "You have the newest version." : "");
                    text_wrap(tx, hy + 16, tw, 18, C_FAINT, "Only the list of versions is fetched from GitHub; "
                              "nothing about you or this computer is sent.");
                }
                break;
            case UR_AUTO:
                text_wrap(tx, hy, tw, 20, C_TEXT, "Looks for a new version on GitHub each time the launcher opens, "
                          "and shows it at the top of the start page. Without a connection it stays quiet. Only the "
                          "list of versions is fetched; nothing about you or this computer is sent.");
                break;
            case UR_TESTS:
                text_wrap(tx, hy, tw, 20, C_TEXT, "Also list the test versions made to track down Steam Deck "
                          "problems. They can be less finished; you can always switch back to a normal version here.");
                break;
            case UR_REL: {
                const UpRelease *e = &r[idx[sel]];

                snprintf(line, sizeof(line), "Version %s%s", e->version, e->prerelease ? "  (test)" : "");
                text(tx, hy, 22, 1, e->prerelease ? C_WARN : C_TEXT, LEFT, line);
                hy += 32;
                text(tx, hy, 18, 0, C_FAINT, LEFT, e->date);
                hy += 32;
                text_wrap(tx, hy, tw, 17, C_DIM, e->notes);
                break;
            }
            case UR_LOCAL:
                text_wrap(tx, hy, tw, 20, C_TEXT, "A copy kept on this computer: a version used here before, or a "
                          "test build. Press to play it again.");
                break;
            case UR_BACK:
                text_wrap(tx, hy, tw, 20, C_TEXT, "Back to the start page.");
                break;
            }
            wrap_max_y = 1e9f;
        }
        {
            const char *ok = "Choose";

            if (kind[sel] == UR_MAIN)
                ok = nw ? "Update" : "Check";
            else if (kind[sel] == UR_AUTO || kind[sel] == UR_TESTS)
                ok = "Change";
            else if (kind[sel] == UR_REL)
                ok = use_label(r[idx[sel]].asset) ? NULL : up_have(r[idx[sel]].asset) ? "Use this version" : "Download";
            else if (kind[sel] == UR_LOCAL)
                ok = use_label(locals[idx[sel]]) ? NULL : "Use this version";
            else if (kind[sel] == UR_BACK)
                ok = "Back";
            footer(ok, "Back", NULL);
        }
        present();

        act = poll_action(st == UP_BUSY ? 200 : 1000);
        if (mouse_row >= 0)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel ? sel - 1 : rows - 1; break;
        case A_DOWN: sel = (sel + 1) % rows; break;
        case A_BACK: case A_QUIT: return 0;
        case A_LEFT: case A_RIGHT: case A_OK:
            if (kind[sel] == UR_AUTO) {
                set.up_check = !set.up_check;
                save_up_settings();
            } else if (kind[sel] == UR_TESTS) {
                set.up_tests = !set.up_tests;
                save_up_settings();
            } else if (act != A_OK) {
                break;
            } else if (kind[sel] == UR_BACK) {
                return 0;
            } else if (kind[sel] == UR_MAIN && !nw) {
                if (st != UP_BUSY)
                    up_check_start();
            } else if (kind[sel] == UR_MAIN || kind[sel] == UR_REL) {
                const UpRelease *e = kind[sel] == UR_MAIN ? nw : &r[idx[sel]];
                UpRelease copy = *e;            /* the list may be refreshed meanwhile */
                char q[400], sz[32];

                if (use_label(copy.asset)) {
                    message_screen("Updates", "That version is already the one in use.", C_DIM);
                    break;
                }
                if (!up_appimage()[0]) {
                    message_screen("Updates", "Versions can only be switched when the launcher was started from the "
                                   "AppImage.", C_WARN);
                    break;
                }
                if (!up_have(copy.asset)) {
                    fmt_size(sz, sizeof(sz), (uint64_t)copy.size);
                    snprintf(q, sizeof(q), "Download version %s (%s)?%s", copy.version, sz,
                             copy.prerelease ? "\n\nThis is a Steam Deck test version." : "");
                    if (!ask_yes_no("Download", q, "Download") || !download_screen(&copy))
                        break;
                }
                if (switch_version(copy.asset, copy.version))
                    return 1;
            } else if (kind[sel] == UR_LOCAL) {
                char asset[160];

                snprintf(asset, sizeof(asset), "%s", locals[idx[sel]]);
                if (use_label(asset))
                    break;
                if (!up_appimage()[0]) {
                    message_screen("Updates", "Versions can only be switched when the launcher was started from the "
                                   "AppImage.", C_WARN);
                    break;
                }
                asset_label(asset, v, sizeof(v));
                if (switch_version(asset, v))
                    return 1;
            }
            break;
        }
    }
}

/* ---- importing saves from PCSX2 (mcimport.c) ---- */

static void mc_dirs(char *card, size_t n, char *tmp, size_t tn)
{
    join(card, n, data_dir, "memcard0");
    join(tmp, tn, data_dir, "memcard0-importing");   /* scratch: never inside memcard0 */
}

static void fmt_date(char *o, size_t n, int64_t t)
{
    time_t tt = (time_t)t;
    struct tm *tm = t ? localtime(&tt) : NULL;

    if (!tm || !strftime(o, n, "%d %b %Y, %H:%M", tm))
        snprintf(o, n, "date unknown");
}

/* The path with the home folder written as ~. */
static void tilde(char *o, size_t n, const char *p)
{
    const char *h = lp_home();
    size_t hl = strlen(h);

    if (hl > 1 && !strncmp(p, h, hl) && (p[hl] == LP_SEP || !p[hl]))
        snprintf(o, n, "~%s", p + hl);
    else
        snprintf(o, n, "%s", p);
}

static const char *const ep_short[3] = { "Episode I", "Episode II", "Episode III" };
enum { MS_NEW, MS_SAME, MS_DIFF };

static int mc_state(McCard *c, int i, const McSave *s)
{
    char card[LP_PATH], tmp[LP_PATH], d[LP_PATH];

    mc_dirs(card, sizeof(card), tmp, sizeof(tmp));
    snprintf(d, sizeof(d), "%s%c%s", card, LP_SEP, s->dir);
    if (!lp_isdir(d) && !lp_isfile(d))
        return MS_NEW;
    return mc_same(c, i, d) ? MS_SAME : MS_DIFF;
}

/* Moves memory card 1's folder dir to memcard0-replaced/<dir>-<time> (kept, not deleted). */
static int mc_set_aside(const char *dir, char *where, size_t n)
{
    char card[LP_PATH], tmp[LP_PATH], from[LP_PATH], root[LP_PATH], stamp[32] = "old";
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);

    mc_dirs(card, sizeof(card), tmp, sizeof(tmp));
    join(root, sizeof(root), data_dir, "memcard0-replaced");
    if (tm)
        strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", tm);
    snprintf(from, sizeof(from), "%s%c%s", card, LP_SEP, dir);
    snprintf(where, n, "%s%c%s-%s", root, LP_SEP, dir, stamp);
    if (lp_mkdirs(root) || lp_isdir(where) || lp_isfile(where))
        return -1;
    return lp_replace(from, where);
}

static void card_screen(const char *path)
{
    McCard *c;
    const McSave *all;
    char err[300], card[LP_PATH], tmp[LP_PATH], line[400], where[LP_PATH], shown[LP_PATH];
    int idx[128], st[128], n = 0, na, sel = 0, top = 0, dirty = 1;

    if (mc_open(path, &c, err, sizeof(err))) {
        message_screen("Import saves", err, C_BAD);
        return;
    }
    if (mc_kind(c) == MC_PS1) {
        mc_close(c);
        message_screen("Import saves", "This is a PS1 memory card. PS1 cards cannot hold PS2 saves, so there is "
                       "nothing to import from it.", C_WARN);
        return;
    }
    na = mc_saves(c, &all);
    for (int i = 0; i < na && n < 128; i++)
        if (all[i].game >= 0) {
            int k = n++;

            while (k > 0 && strcmp(all[idx[k - 1]].dir, all[i].dir) > 0) {
                idx[k] = idx[k - 1];
                k--;
            }
            idx[k] = i;
        }
    if (!n) {
        snprintf(line, sizeof(line), "There are no Xenosaga saves on this memory card%s.",
                 na ? " (only saves of other games)" : "");
        mc_close(c);
        message_screen("Import saves", line, C_WARN);
        return;
    }
    mc_dirs(card, sizeof(card), tmp, sizeof(tmp));
    tilde(shown, sizeof(shown), path);
    for (;;) {
        const int rows_shown = 8;
        int rows = n + 2, act, nnew = 0;

        if (dirty) {
            for (int k = 0; k < n; k++)
                st[k] = mc_state(c, idx[k], &all[idx[k]]);
            dirty = 0;
        }
        for (int k = 0; k < n; k++)
            nnew += st[k] == MS_NEW;
        if (sel >= rows)
            sel = rows - 1;
        if (sel < top)
            top = sel;
        if (sel >= top + rows_shown)
            top = sel - rows_shown + 1;
        background();
        nhits = 0;
        header("Import saves from PCSX2");
        text(72, 150, 20, 0, C_DIM, LEFT, shown);
        for (int i = top; i < rows && i < top + rows_shown; i++) {
            float y = 196 + (i - top) * 50;
            Col tc = C_TEXT;

            if (i == sel)
                sel_bar(64, y - 6, 820, 44);
            if (i == 0) {
                snprintf(line, sizeof(line), "Import all new saves (%d)", nnew);
                tc = nnew ? C_ACCENT : C_FAINT;
            } else if (i <= n) {
                const McSave *s = &all[idx[i - 1]];
                const char *stxt = st[i - 1] == MS_NEW ? "new" : st[i - 1] == MS_SAME ? "already on card 1" : "name in use";

                snprintf(line, sizeof(line), "%s  \xc2\xb7  %s", ep_short[s->game], s->title[0] ? s->title : s->dir);
                text(870, y + 6, 20, 0, st[i - 1] == MS_NEW ? C_GOOD : st[i - 1] == MS_SAME ? C_FAINT : C_WARN, RIGHT,
                     stxt);
            } else {
                snprintf(line, sizeof(line), "Back");
            }
            text(84, y + 4, 23, i == sel, tc, LEFT, line);
            hit(64, y - 6, 820, 44, i);
        }
        if (sel == 0) {
            text_wrap(920, 196, 300, 20, C_DIM,
                      "Copies every save that is not on memory card 1 yet. A save whose name is already used on "
                      "memory card 1 is left alone: pick it on its own to replace it. PCSX2's card is not changed.");
        } else if (sel <= n) {
            const McSave *s = &all[idx[sel - 1]];
            char date[64], size[32];
            float hy = 196;

            fmt_date(date, sizeof(date), s->modified);
            fmt_size(size, sizeof(size), s->bytes);
            snprintf(line, sizeof(line), "%s\n%s\nSaved %s\n%d files, %s", s->title[0] ? s->title : s->dir, s->dir, date,
                     s->files, size);
            hy += text_wrap(920, hy, 300, 20, C_TEXT, line) + 16;
            text_wrap(920, hy, 300, 20, st[sel - 1] == MS_DIFF ? C_WARN : C_DIM,
                      st[sel - 1] == MS_NEW    ? "Press to copy it onto memory card 1."
                      : st[sel - 1] == MS_SAME ? "Memory card 1 already has this exact save."
                                               : "Memory card 1 has a different save with this name (the game uses "
                                                 "fixed save slots). Press to replace it; the one there now is kept "
                                                 "in a backup folder, not deleted.");
        } else {
            text_wrap(920, 196, 300, 20, C_DIM, "Back to the list of memory cards.");
        }
        footer(sel == 0 ? (nnew ? "Import" : NULL) : sel <= n ? (st[sel - 1] == MS_SAME ? NULL : "Import") : "Back",
               "Back", NULL);
        present();
        act = poll_action(1000);
        if (mouse_row >= 0)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel ? sel - 1 : rows - 1; break;
        case A_DOWN: sel = (sel + 1) % rows; break;
        case A_LEFT: sel = sel > rows_shown ? sel - rows_shown : 0; break;
        case A_RIGHT: sel = sel + rows_shown < rows ? sel + rows_shown : rows - 1; break;
        case A_QUIT: SDL_PushEvent(&(SDL_Event){ .type = SDL_QUIT }); mc_close(c); return;
        case A_BACK: mc_close(c); return;
        case A_OK:
            if (sel == rows - 1) {
                mc_close(c);
                return;
            }
            if (sel == 0) {
                int ok = 0, failed = 0;

                if (!nnew)
                    break;
                snprintf(line, sizeof(line), "Copy %d new save%s from this PCSX2 memory card onto memory card 1?", nnew,
                         nnew == 1 ? "" : "s");
                if (!ask_yes_no("Import saves", line, "Import"))
                    break;
                for (int k = 0; k < n; k++)
                    if (st[k] == MS_NEW) {
                        if (mc_import(c, idx[k], card, tmp, err, sizeof(err)) == 0)
                            ok++;
                        else
                            failed++;
                    }
                dirty = 1;
                if (failed)
                    snprintf(line, sizeof(line), "%d save%s copied, %d failed: %s", ok, ok == 1 ? "" : "s", failed, err);
                else
                    snprintf(line, sizeof(line), "%d save%s copied onto memory card 1. Load %s from the game's "
                             "Continue / Load menu.", ok, ok == 1 ? "" : "s", ok == 1 ? "it" : "them");
                message_screen("Import saves", line, failed ? C_WARN : C_GOOD);
            } else if (st[sel - 1] == MS_NEW) {
                if (mc_import(c, idx[sel - 1], card, tmp, err, sizeof(err)) == 0) {
                    dirty = 1;
                    message_screen("Import saves", "The save was copied onto memory card 1.", C_GOOD);
                } else {
                    message_screen("Import saves", err, C_BAD);
                }
            } else if (st[sel - 1] == MS_DIFF) {
                const McSave *s = &all[idx[sel - 1]];
                char from[LP_PATH], wshown[LP_PATH];

                snprintf(line, sizeof(line), "Memory card 1 already has a different save named %s. Replace it with "
                         "the one from PCSX2 (\"%s\")? The save there now is moved to a backup folder "
                         "(memcard0-replaced), not deleted.", s->dir, s->title[0] ? s->title : s->dir);
                if (!ask_yes_no("Replace save", line, "Replace"))
                    break;
                snprintf(from, sizeof(from), "%s%c%s", card, LP_SEP, s->dir);
                if (mc_set_aside(s->dir, where, sizeof(where))) {
                    message_screen("Replace save", "The save on memory card 1 could not be moved aside, so nothing "
                                   "was changed.", C_BAD);
                } else if (mc_import(c, idx[sel - 1], card, tmp, err, sizeof(err))) {
                    int back = lp_replace(where, from);

                    snprintf(line, sizeof(line), "%s %s", err, back ? "The old save is in memcard0-replaced." 
                                                               : "The old save was put back.");
                    message_screen("Replace save", line, C_BAD);
                } else {
                    tilde(wshown, sizeof(wshown), where);
                    snprintf(line, sizeof(line), "The save was replaced. The old one is kept in %s.", wshown);
                    message_screen("Replace save", line, C_GOOD);
                }
                dirty = 1;
            }
            break;
        }
    }
}

static void saves_screen(void)
{
    static char found[24][1024];
    int nf, sel = 0, info[24];

    nf = mc_find_cards(found, 24);
    for (int i = 0; i < nf; i++) {     /* Xenosaga saves on each card; -1 = unusable, -2 = PS1 card */
        McCard *c;
        const McSave *s;
        char err[200];
        int k;

        info[i] = -1;
        if (mc_open(found[i], &c, err, sizeof(err)))
            continue;
        if (mc_kind(c) == MC_PS1) {
            info[i] = -2;
        } else {
            k = mc_saves(c, &s);
            info[i] = 0;
            for (int j = 0; j < k; j++)
                info[i] += s[j].game >= 0;
        }
        mc_close(c);
    }
    for (;;) {
        int rows = nf + 2, act;
        char line[400], shown[LP_PATH];

        if (sel >= rows)
            sel = rows - 1;
        background();
        nhits = 0;
        header("Import saves from PCSX2");
        text(72, 150, 20, 0, C_DIM, LEFT, nf ? "PCSX2 memory cards found on this computer:" : "No PCSX2 memory cards "
             "were found in the usual places.");
        for (int i = 0; i < rows && i < 9; i++) {
            float y = 196 + i * 50;

            if (i == sel)
                sel_bar(64, y - 6, 820, 44);
            if (i < nf) {
                const char *st = info[i] == -2 ? "PS1 card" : info[i] < 0 ? "empty or unreadable" : NULL;
                char cnt[48];

                if (!st) {
                    snprintf(cnt, sizeof(cnt), "%d Xenosaga save%s", info[i], info[i] == 1 ? "" : "s");
                    st = cnt;
                }
                text(84, y + 4, 23, i == sel, info[i] > 0 ? C_TEXT : C_DIM, LEFT,
                     base_name(found[i]));
                text(870, y + 6, 20, 0, info[i] > 0 ? C_GOOD : C_FAINT, RIGHT, st);
            } else {
                text(84, y + 4, 23, i == sel, i == nf ? C_ACCENT : C_TEXT, LEFT,
                     i == nf ? "Choose a memory card or save file\xe2\x80\xa6" : "Back");
            }
            hit(64, y - 6, 820, 44, i);
        }
        if (sel < nf) {
            tilde(shown, sizeof(shown), found[sel]);
            snprintf(line, sizeof(line), "%s\n\n%s", shown,
                     info[sel] > 0 ? "Press to see its Xenosaga saves and copy them onto memory card 1."
                     : info[sel] == -2 ? "PS1 cards cannot hold PS2 saves."
                     : info[sel] == 0 ? "This card has no Xenosaga saves."
                                      : "This card is empty (never formatted) or cannot be read.");
            text_wrap(920, 196, 300, 20, C_DIM, line);
        } else {
            text_wrap(920, 196, 300, 20, C_DIM,
                      sel == nf ? "Pick a card PCSX2 keeps somewhere else: a .ps2 file, a folder memory card, or a "
                                  "single save exported as .psu."
                                : "Back to the settings.");
        }
        footer(sel < nf ? (info[sel] > 0 ? "Open" : NULL) : sel == nf ? "Choose" : "Back", "Back", NULL);
        present();
        act = poll_action(1000);
        if (mouse_row >= 0)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel ? sel - 1 : rows - 1; break;
        case A_DOWN: sel = (sel + 1) % rows; break;
        case A_QUIT: SDL_PushEvent(&(SDL_Event){ .type = SDL_QUIT }); return;
        case A_BACK: return;
        case A_OK:
            if (sel < nf) {
                if (info[sel] > 0)
                    card_screen(found[sel]);
                else if (info[sel] == -2)
                    card_screen(found[sel]);
            } else if (sel == nf) {
                char p[LP_PATH];
                int r;

                if (nf) {
                    snprintf(browse_start, sizeof(browse_start), "%s", found[0]);
                    if (strrchr(browse_start, LP_SEP))
                        *strrchr(browse_start, LP_SEP) = 0;
                } else {
                    snprintf(browse_start, sizeof(browse_start), "%s", lp_home());
                }
                browse_cards = 1;
                r = browse(p, sizeof(p));
                browse_cards = 0;
                if (r == 1)
                    card_screen(p);
            } else {
                return;
            }
            break;
        }
    }
}

static const char *game_argv[72];
static int ng_prefix;
static char game_path[LP_PATH];

static void set_game_argv(void)
{
#ifdef _WIN32
    snprintf(game_path, sizeof(game_path), "%s\\%s.exe", bin_dir, GI.bin);
#else
    snprintf(game_path, sizeof(game_path), "%s/%s", bin_dir, GI.bin);
#endif
    game_argv[ng_prefix] = game_path;
    game_argv[ng_prefix + 1] = NULL;
}

/*
 * Leaves the next step to AppRun, which runs once the launcher has quit (and
 * its log is closed): <data>/.restart holds "restart" (start the AppImage
 * again) or "play", the kept version's file and the game.
 */
static int hand_off(const char *what, const char *file, const char *game)
{
    char flag[LP_PATH + 16];
    FILE *f;

    snprintf(flag, sizeof(flag), "%s%c.restart", data_dir, LP_SEP);
    if (!(f = fopen(flag, "w"))) {
        fprintf(stderr, "xenosaga-launcher: cannot write %s\n", flag);
        return 1;
    }
    fprintf(f, "%s\n%s\n%s\n", what, file ? file : "", game ? game : "");
    fclose(f);
    return 75;
}

static int start_game(void)
{
    /* an older version chosen in Updates: AppRun starts its AppImage straight into its game */
    if (set.up_play[0] && !updates_off() && up_runnable(set.up_play))
        return hand_off("play", up_path(set.up_play), GI.id);
    set_mods_dir();
    set_game_argv();
    game_env();
    lp_exec(game_argv);
    fprintf(stderr, "xenosaga-launcher: cannot start %s\n", game_path);
    return 1;
}

int main(int argc, char **argv)
{
    char err[300] = "";
    int auto_start = 0, go;
    const char *iso_arg[4], *addon_arg = NULL;
    int n_iso = 0;

    paths();
    load_settings();
    migrate();
    {
        const char *b = getenv("XENO_BSDTAR");

        snprintf(bsdtar_cmd, sizeof(bsdtar_cmd), "%s", b && *b ? b : "bsdtar");
    }
    up_init(data_dir, getenv("XENO_CURL"), getenv("APPIMAGE"), XL_VERSION, XL_ASSET);
    load_up_settings();
    if (set.up_play[0] && (updates_off() || !up_runnable(set.up_play)))
        set.up_play[0] = 0;     /* gone (or RecompLauncher, which picks the version itself) */
    up_set_keep(set.up_play);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) {
            for (int k = i + 1; k < argc && ng_prefix < 64; k++)
                game_argv[ng_prefix++] = argv[k];
            break;
        } else if (!strcmp(argv[i], "--auto")) {
            auto_start = 1;
        } else if (!strncmp(argv[i], "--game=", 7)) {
            for (int g = 0; g < 3; g++)
                if (!strcmp(argv[i] + 7, games[g].id) && games[g].available)
                    set.game = g;
        } else if (argv[i][0] != '-' && lp_isfile(argv[i]) && addon_is_archive(argv[i])) {
            addon_arg = argv[i];
        } else if (argv[i][0] != '-' && lp_isfile(argv[i]) && n_iso < 4) {
            iso_arg[n_iso++] = argv[i];
        }
    }
    /* .iso files on the command line (both of Episode II's discs, say): each is
     * the disc it is, of whichever game */
    for (int a = 0; a < n_iso; a++)
        for (int g = 0; g < 3; g++)
            for (int k = 0; k < games[g].discs; k++)
                if (games[g].available && disc_ok_for(g, k, iso_arg[a], err, sizeof(err))) {
                    snprintf(set.g[g].disc[k], LP_PATH, "%s", iso_arg[a]);
                    if (k == 0)
                        set.game = g;
                }
    err[0] = 0;

    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    /* Keep the compositor running under a fullscreen window. SDL asks it to step
     * aside by default (_NET_WM_BYPASS_COMPOSITOR); on KDE X11 with NVIDIA PRIME
     * (the GTX 1050 Ti laptop) KWin's teardown then crashed nvidia_drv.so inside
     * FreeResource and took the X server down within seconds of going fullscreen. */
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "xenosaga-launcher: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    {
        int chosen = set.game;

        for (int g = 0; g < 3; g++) {
            set.game = g;
            default_scale();
        }
        set.game = 0;
        set_mods_dir();
        mods_readme();          /* Episode I's mods folder layout */
        set.game = chosen;
    }
    set_mods_dir();
    check_discs();

    if (auto_start && launch_ready() && !addon_arg) {
        int ok = 1;

        if (set.game == 0) {
            char src[LP_PATH] = "";
            Disc d;
            DiscFile *files;
            int n = -1;

            disc_expect_file = games[0].boot[0];
            disc_expect_name = games[0].name[0];
            if (read_source(extract_dir, src, sizeof(src)) && !strcmp(src, G.disc[0]) &&
                disc_open(&d, G.disc[0], err, sizeof(err)) == 0) {
                n = disc_media(&d, &files);
                disc_close(&d);
                n = setup_media(files, n);
            }
            ok = 0;
            if (n > 0) {
                Conv *c = conv_plan(G.disc[0], files, n, mods_dir, ffmpeg_cmd, log_path);

                ok = c && !conv_missing(c);
                conv_free(c);
                free(files);
            }
        }
        if (ok) {
            SDL_Quit();
            save_settings();
            return start_game();
        }
    }

    win = SDL_CreateWindow("Xenosaga", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                           SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                               (set.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!win) {
        fprintf(stderr, "xenosaga-launcher: no window: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetWindowMinimumSize(win, 640, 360);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren)
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        fprintf(stderr, "xenosaga-launcher: no renderer: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    fonts_init();
    faces_flush();
    art_init();
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i))
            open_pad(i);
    if (SDL_NumJoysticks() > 0)
        using_pad = 1;

    /* Episode I: copy the loose files and start the first-run conversion now */
    if (set.game == 0 && !disc_err[0][0] && prepare(err, sizeof(err)) != 0)
        snprintf(disc_err[0], sizeof(disc_err[0]), "%s", err);
    save_settings();
    if (set.up_check && !updates_off())
        up_check_start();       /* in the background; quiet when offline */
    if (addon_arg)
        install_addon(addon_arg);
    go = options();
    save_settings();
    conv_free(conv);
    conv = NULL;
    close_window_safely();
    SDL_Quit();
    if (go == 2)
        return hand_off("restart", NULL, NULL);
    if (!go)
        return 0;
    return start_game();
}
