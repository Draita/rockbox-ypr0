/***************************************************************************
 *
 * Games: one list of the .gba, .gb and .gbc files in /Games and its
 * subfolders on the card. Select starts the game in its viewer
 * (gpSP for GBA, Rockboy for GB and GBC). Written for the YP-R0 without
 * Linux, where the viewers are in /.rocknative/rocks/viewers.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/
#include "plugin.h"

#define GAMES_ROOT      "/Games"
#define GAMES_LAST      PLUGIN_GAMES_DATA_DIR "/games-last.txt"
#define GAMES_LAST_TMP  PLUGIN_GAMES_DATA_DIR "/games-last.tmp"
#define GBA_VIEWER      VIEWERS_DIR "/gpsp.rock"
#define GB_VIEWER       VIEWERS_DIR "/rockboy.rock"
#define PATH_LEN        256
#define NAME_LEN        128
#define MAX_GAMES       1000
#define MAX_DEPTH       6       /* folders deeper than this are not read */
#define MAX_DIR_READS   4000    /* directory entries read in all */

enum kind { GBA, GB, GBC };
static const char *mark_name[] = { "GBA", "GB", "GBC" };

struct game {
    char path[PATH_LEN];        /* full path on the card */
    char name[NAME_LEN];        /* shown name: clean, or stem if equal */
    char stem[NAME_LEN];        /* file name without extension */
    char kind;                  /* enum kind */
    char dup;                   /* another game has the same shown name */
};

static struct game *games;      /* in the plugin buffer */
static int max_games, count, reads_left;
static char last_path[PATH_LEN];

/* .gba, .gb or .gbc (any case): kind, or -1 */
static int game_kind(const char *n)
{
    size_t len = rb->strlen(n);
    if (len > 4 && !rb->strcasecmp(n + len - 4, ".gbc")) return GBC;
    if (len > 4 && !rb->strcasecmp(n + len - 4, ".gba")) return GBA;
    if (len > 3 && !rb->strcasecmp(n + len - 3, ".gb")) return GB;
    return -1;
}

/* "Pokemon (USA) [b1]" -> "Pokemon"; the stem itself if nothing is left */
static void clean_name(const char *stem, char *out, size_t size)
{
    size_t o = 0;
    int depth = 0;
    for (const char *p = stem; *p && o + 1 < size; p++) {
        if (*p == '(' || *p == '[') { depth++; continue; }
        if ((*p == ')' || *p == ']') && depth) { depth--; continue; }
        if (depth) continue;
        if (*p == ' ' && (o == 0 || out[o - 1] == ' ')) continue;
        out[o++] = *p;
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = '\0';
    if (!o) rb->strlcpy(out, stem, size);
}

/* Adds one file if it is a game and there is room. */
static void add_game(const char *path, const char *fname, int kind)
{
    struct game *g;
    size_t len = rb->strlen(fname), cut = kind == GB ? 3 : 4, sl;
    if (count >= max_games || rb->strlen(path) >= PATH_LEN || len <= cut)
        return;
    g = &games[count];
    rb->strlcpy(g->path, path, PATH_LEN);
    sl = len - cut;             /* the stem, without the extension */
    if (sl >= NAME_LEN)
        sl = NAME_LEN - 1;      /* a very long name is cut, not overrun */
    rb->strlcpy(g->stem, fname, sl + 1);
    clean_name(g->stem, g->name, NAME_LEN);
    g->kind = kind;
    g->dup = 0;
    count++;
}

static void scan_dir(const char *dir, int depth)
{
    DIR *d = rb->opendir(dir);
    struct dirent *e;
    char child[PATH_LEN];
    if (!d)
        return;
    while (reads_left-- > 0 && count < max_games && (e = rb->readdir(d))) {
        if (e->d_name[0] == '.')
            continue;               /* hidden, also the ._ files of a Mac */
        if (rb->snprintf(child, sizeof(child), "%s/%s", dir, e->d_name) >=
                (int)sizeof(child))
            continue;               /* too long to use */
        if (rb->dir_get_info(d, e).attribute & ATTR_DIRECTORY) {
            if (depth < MAX_DEPTH)
                scan_dir(child, depth + 1);
            continue;
        }
        int kind = game_kind(e->d_name);
        if (kind >= 0)
            add_game(child, e->d_name, kind);
    }
    rb->closedir(d);
}

/* Shown names that are equal: the stem (with its tags), then the folder */
static void tell_apart(void)
{
    int i, j;
    for (i = 0; i < count; i++)
        for (j = 0; j < count; j++)
            if (i != j && !rb->strcasecmp(games[i].name, games[j].name)) {
                games[i].dup = 1;
                break;
            }
    for (i = 0; i < count; i++)
        if (games[i].dup)
            rb->strlcpy(games[i].name, games[i].stem, NAME_LEN);
    /* stems still equal: dup 2, named with their folder below */
    for (i = 0; i < count; i++)
        for (j = 0; games[i].dup && j < count; j++)
            if (i != j && games[j].dup &&
                !rb->strcasecmp(games[i].stem, games[j].stem)) {
                games[i].dup = 2;
                break;
            }
    for (i = 0; i < count; i++) {
        char *slash = NULL, *p, *prev;
        if (games[i].dup != 2)
            continue;
        /* the folder of the path, e.g. "Stem (Folder)" */
        for (p = games[i].path; *p; p++)
            if (*p == '/') slash = p;
        if (slash && slash > games[i].path) {
            prev = slash;
            while (prev > games[i].path && prev[-1] != '/')
                prev--;
            rb->snprintf(games[i].name, NAME_LEN, "%s (%.*s)",
                         games[i].stem, (int)(slash - prev), prev);
        }
    }
}

static int cmp_games(const void *a, const void *b)
{
    const struct game *x = a, *y = b;
    int lx = !rb->strcmp(x->path, last_path);
    int ly = !rb->strcmp(y->path, last_path);
    int c;
    if (lx != ly)
        return ly - lx;             /* last played first */
    c = rb->strcasecmp(x->name, y->name);
    if (c)
        return c;
    return rb->strcmp(x->path, y->path);
}

static void load_last(void)
{
    int fd, n;
    last_path[0] = '\0';
    fd = rb->open(GAMES_LAST, O_RDONLY);
    if (fd < 0)
        return;
    n = rb->read(fd, last_path, sizeof(last_path) - 1);
    rb->close(fd);
    if (n < 0)
        n = 0;
    last_path[n] = '\0';
    for (char *p = last_path; *p; p++)
        if (*p == '\n' || *p == '\r') { *p = '\0'; break; }
}

/* A card that cannot be written only means the next start is not on top */
static void save_last(const char *path)
{
    int fd;
    size_t len = rb->strlen(path);
    bool ok;
    if (!rb->strcmp(path, last_path))
        return;
    rb->strlcpy(last_path, path, sizeof(last_path));
    rb->mkdir(PLUGIN_GAMES_DATA_DIR);
    fd = rb->open(GAMES_LAST_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    ok = rb->write(fd, path, len) == (ssize_t)len &&
         rb->write(fd, "\n", 1) == 1;
    rb->close(fd);
    if (!ok) {
        rb->remove(GAMES_LAST_TMP);
        return;
    }
    if (rb->rename(GAMES_LAST_TMP, GAMES_LAST) != 0) {
        rb->remove(GAMES_LAST);
        rb->rename(GAMES_LAST_TMP, GAMES_LAST);
    }
}

static const char *list_name(int sel, void *data, char *buf, size_t len)
{
    const struct game *g = &games[sel];
    (void)data;
    if (!count)
        return "Put games in the Games folder on the SD card";
    rb->snprintf(buf, len, "%s  %s", g->name, mark_name[(int)g->kind]);
    return buf;
}

static int start_game(const struct game *g)
{
    const char *viewer = g->kind == GBA ? GBA_VIEWER : GB_VIEWER;
    if (!rb->file_exists(viewer)) {
        rb->splash(HZ * 2, "Viewer not on the card");
        return PLUGIN_OK;
    }
    save_last(g->path);
    return rb->plugin_open(viewer, g->path);
}

enum plugin_status plugin_start(const void *parameter)
{
    struct gui_synclist lists;
    size_t bufsize;
    long t0;
    char title[40];
    int button, r;

    (void)parameter;
    games = rb->plugin_get_buffer(&bufsize);
    max_games = games ? (int)(bufsize / sizeof(struct game)) : 0;
    if (max_games > MAX_GAMES)
        max_games = MAX_GAMES;
    if (max_games <= 0) {
        rb->splash(HZ * 2, "Not enough memory");
        return PLUGIN_ERROR;
    }

    t0 = *rb->current_tick;
    count = 0;
    reads_left = MAX_DIR_READS;
    load_last();
    scan_dir(GAMES_ROOT, 0);
    tell_apart();
    rb->qsort(games, count, sizeof(struct game), cmp_games);
    rb->snprintf(title, sizeof(title), "Games  %d  %ld ms", count,
                 (*rb->current_tick - t0) * 1000 / HZ);

    /* the one line of an empty folder scrolls: it is longer than the screen */
    rb->gui_synclist_init(&lists, list_name, NULL, count == 0, 1, NULL);
    rb->gui_synclist_set_title(&lists, title, Icon_NOICON);
    rb->gui_synclist_set_nb_items(&lists, count ? count : 1);
    rb->gui_synclist_select_item(&lists, 0);

    for (;;) {
        rb->gui_synclist_draw(&lists);
        button = rb->get_action(CONTEXT_LIST, HZ);
        if (rb->gui_synclist_do_button(&lists, &button))
            continue;
        if (button == ACTION_STD_CANCEL)
            return PLUGIN_OK;
        if (button == ACTION_STD_OK && count) {
            r = start_game(&games[rb->gui_synclist_get_sel_pos(&lists)]);
            if (r != PLUGIN_OK)
                return r;           /* the viewer runs next */
            continue;
        }
        if (rb->default_event_handler(button) == SYS_USB_CONNECTED)
            return PLUGIN_USB_CONNECTED;
    }
}
