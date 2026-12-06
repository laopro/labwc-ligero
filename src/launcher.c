/* Lanzador propio (reemplaza a fuzzel): menu Inicio, menu de energia y historial del portapapeles (Win+V).
 * Vive dentro de labwc-shell: abrirlo no crea ningun proceso y al cerrarlo se libera todo
 * (lista de apps, iconos, miniaturas y teclado). */
#include "shell.h"
#include <dirent.h>
#include <fcntl.h>
#include <locale.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

enum { L_APPS = 1, L_POWER, L_SHUTDOWN, L_CLIP };

typedef struct {
  char *id, *name, *generic, *exec, *icon, *keywords;
  bool term;
  int uses;
} App;
typedef struct {
  char *text, *line; /* line: linea de cliphist o ruta del anclado */
  bool pin, image;
  pixman_image_t *thumb;
  bool tried;
} Clip;

static struct {
  bool open;
  int mode, sel, top, hover;
  Surf surf;
  char q[128], msg[160];
  int *idx, nidx;
  App *apps;
  int napps;
  Clip *clips;
  int nclips;
} L = {.hover = -1};

#define W_APPS 460
#define W_CLIP 560
#define W_POWER 300
#define PAD 10
#define SEARCH_H 40
#define MSG_H 26
#define ROW_H 40
#define CLIP_ROW_H 52

bool launcher_open(void) { return L.open; }

static int rows_visible(void) { return L.mode == L_APPS ? S.menu_rows : L.mode == L_CLIP ? S.clip_rows : MAX(1, L.nidx); }
static int row_h(void) { return L.mode == L_CLIP ? CLIP_ROW_H : ROW_H; }
static bool has_search(void) { return L.mode == L_APPS || L.mode == L_CLIP; }
static int list_y(void) { return PAD + (has_search() ? SEARCH_H + 6 : 0) + (L.msg[0] ? MSG_H : 0); }
static int width(void) { return L.mode == L_APPS ? S.menu_width : L.mode == L_CLIP ? MAX(W_CLIP, S.menu_width) : W_POWER; }
static int height(void) { return list_y() + rows_visible() * row_h() + PAD; }

/* ================= apps (.desktop) ================= */
static char *dup_s(const char *s) { return s ? strdup(s) : NULL; }
static bool list_has(const char *list, const char *word) { /* "a;b;c" contiene word */
  size_t n = strlen(word);
  for (const char *p = list; p && *p;) {
    const char *e = strchr(p, ';');
    size_t l = e ? (size_t)(e - p) : strlen(p);
    if (l == n && !strncmp(p, word, n)) return true;
    p = e ? e + 1 : NULL;
  }
  return false;
}
static bool desktop_match(const char *list) { /* alguno de XDG_CURRENT_DESKTOP (labwc:wlroots) */
  const char *cd = getenv("XDG_CURRENT_DESKTOP");
  char buf[128], *sv;
  snprintf(buf, sizeof buf, "%s", cd ? cd : "labwc");
  for (char *t = strtok_r(buf, ":", &sv); t; t = strtok_r(NULL, ":", &sv))
    if (list_has(list, t)) return true;
  return false;
}
static void load_desktop(const char *path, const char *id, const char *lang, const char *lang2) {
  for (int i = 0; i < L.napps; i++) if (!strcmp(L.apps[i].id, id)) return; /* el del usuario gana */
  FILE *f = fopen(path, "re");
  if (!f) return;
  char line[1024], *name = NULL, *lname = NULL, *lname2 = NULL, *gen = NULL, *exec = NULL, *icon = NULL, *kw = NULL, *only = NULL, *not = NULL;
  bool in = false, hide = false, term = false, app = false;
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    if (line[0] == '[') { if (in) break; in = !strcmp(line, "[Desktop Entry]"); continue; }
    if (!in) continue;
    char *eq = strchr(line, '=');
    if (!eq) continue;
    *eq = 0;
    char *k = line, *v = eq + 1;
    while (*v == ' ') v++;
    for (char *t = eq - 1; t >= k && *t == ' '; t--) *t = 0;
    char lk[48];
    if (!strcmp(k, "Name")) { free(name); name = strdup(v); }
    else if (lang && (snprintf(lk, sizeof lk, "Name[%s]", lang), !strcmp(k, lk))) { free(lname); lname = strdup(v); }
    else if (lang2 && (snprintf(lk, sizeof lk, "Name[%s]", lang2), !strcmp(k, lk))) { free(lname2); lname2 = strdup(v); }
    else if (!strcmp(k, "GenericName")) { free(gen); gen = strdup(v); }
    else if (!strcmp(k, "Exec")) { free(exec); exec = strdup(v); }
    else if (!strcmp(k, "Icon")) { free(icon); icon = strdup(v); }
    else if (!strcmp(k, "Keywords")) { free(kw); kw = strdup(v); }
    else if (!strcmp(k, "OnlyShowIn")) { free(only); only = strdup(v); }
    else if (!strcmp(k, "NotShowIn")) { free(not); not = strdup(v); }
    else if (!strcmp(k, "Type")) app = !strcmp(v, "Application");
    else if (!strcmp(k, "NoDisplay") || !strcmp(k, "Hidden")) hide |= !strcmp(v, "true");
    else if (!strcmp(k, "Terminal")) term = !strcmp(v, "true");
  }
  fclose(f);
  bool ok = app && !hide && name && exec && (!only || desktop_match(only)) && !(not && desktop_match(not));
  if (ok) {
    L.apps = realloc(L.apps, (L.napps + 1) * sizeof *L.apps);
    App *a = &L.apps[L.napps++];
    a->id = strdup(id);
    a->name = dup_s(lname ? lname : lname2 ? lname2 : name);
    a->generic = gen; gen = NULL;
    a->exec = exec; exec = NULL;
    a->icon = icon; icon = NULL;
    a->keywords = kw; kw = NULL;
    a->term = term;
    a->uses = 0;
  }
  free(name); free(lname); free(lname2); free(gen); free(exec); free(icon); free(kw); free(only); free(not);
}
static void scan_dir(const char *dir, const char *lang, const char *lang2) {
  DIR *d = opendir(dir);
  struct dirent *e;
  while (d && (e = readdir(d))) {
    size_t n = strlen(e->d_name);
    if (n < 9 || strcmp(e->d_name + n - 8, ".desktop")) continue;
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
    load_desktop(p, e->d_name, lang, lang2);
  }
  if (d) closedir(d);
}
static char *counts_path(void) {
  const char *c = getenv("XDG_CACHE_HOME");
  char *base = c && *c ? strdup(c) : path_join(G.home, ".cache");
  char *dir = path_join(base, "labwc-shell");
  mkdir(dir, 0700);
  char *p = path_join(dir, "launch-counts");
  free(base); free(dir);
  return p;
}
static void load_apps(void) {
  const char *lc = getenv("LC_MESSAGES");
  if (!lc || !*lc) lc = getenv("LC_ALL");
  if (!lc || !*lc) lc = getenv("LANG");
  char lang[16] = "", lang2[8] = "";
  if (lc) {
    snprintf(lang, sizeof lang, "%s", lc);
    lang[strcspn(lang, ".@")] = 0;
    snprintf(lang2, sizeof lang2, "%s", lang);
    lang2[strcspn(lang2, "_")] = 0;
  }
  const char *dh = getenv("XDG_DATA_HOME");
  char *home = dh && *dh ? strdup(dh) : path_join(G.home, ".local/share");
  char *ud = path_join(home, "applications");
  scan_dir(ud, lang, lang2);
  free(ud); free(home);
  const char *dd = getenv("XDG_DATA_DIRS");
  char buf[2048], *sv;
  snprintf(buf, sizeof buf, "%s", dd && *dd ? dd : "/usr/local/share:/usr/share");
  for (char *t = strtok_r(buf, ":", &sv); t; t = strtok_r(NULL, ":", &sv)) {
    char p[1024];
    snprintf(p, sizeof p, "%s/applications", t);
    scan_dir(p, lang, lang2);
  }
  /* veces que se abrio cada app: las mas usadas salen primero */
  char *cp = counts_path(), *s = read_file(cp, NULL);
  char *sv3;
  for (char *l = s ? strtok_r(s, "\n", &sv3) : NULL; l; l = strtok_r(NULL, "\n", &sv3)) {
    char id[512];
    int n;
    if (sscanf(l, "%d %511s", &n, id) == 2)
      for (int i = 0; i < L.napps; i++) if (!strcmp(L.apps[i].id, id)) L.apps[i].uses = n;
  }
  free(s); free(cp);
}
static void save_use(App *a) {
  a->uses++;
  char *cp = counts_path(), *tmp;
  if (asprintf(&tmp, "%s.tmp", cp) < 0) { free(cp); return; }
  FILE *f = fopen(tmp, "we");
  if (f) {
    for (int i = 0; i < L.napps; i++) if (L.apps[i].uses > 0) fprintf(f, "%d %s\n", L.apps[i].uses, L.apps[i].id);
    fclose(f);
    rename(tmp, cp);
  }
  free(tmp); free(cp);
}
static bool ci_starts(const char *s, const char *q) { return s && !strncasecmp(s, q, strlen(q)); }
static bool ci_has(const char *s, const char *q) { return s && strcasestr(s, q); }
static int app_score(App *a) {
  if (!L.q[0]) return 1;
  if (ci_starts(a->name, L.q)) return 100;
  for (const char *p = a->name; p && *p; p++) /* inicio de una palabra */
    if ((p == a->name || p[-1] == ' ' || p[-1] == '-') && ci_starts(p, L.q)) return 80;
  if (ci_has(a->name, L.q)) return 60;
  if (ci_has(a->generic, L.q) || ci_has(a->keywords, L.q)) return 40;
  if (ci_has(a->exec, L.q)) return 20;
  return 0;
}
static int cmp_app(const void *x, const void *y) {
  App *a = &L.apps[*(const int *)x], *b = &L.apps[*(const int *)y];
  int sa = app_score(a), sb = app_score(b);
  if (sa != sb) return sb - sa;
  if (S.menu_frequent && a->uses != b->uses) return b->uses - a->uses;
  return strcasecmp(a->name, b->name);
}
static void launch(App *a) {
  /* quitar los codigos %f %u etc. del Exec */
  size_t n = strlen(a->exec);
  char *cmd = malloc(n + 1), *o = cmd;
  for (const char *s = a->exec; *s; s++) {
    if (*s == '%' && s[1]) { if (s[1] == '%') *o++ = '%'; s++; continue; }
    *o++ = *s;
  }
  *o = 0;
  if (a->term) { const char *v[] = {"foot", "-e", "sh", "-c", cmd, NULL}; spawn(v, -1); }
  else { const char *v[] = {"sh", "-c", cmd, NULL}; spawn(v, -1); }
  free(cmd);
  save_use(a);
}

/* ================= menu de energia ================= */
static const char *const PWR[][3] = {
    {"Lock", "system-lock-screen", "\"$HOME\"/.config/labwc/lock"},
    {"Suspend", "system-suspend", "@suspend"},
    {"Hibernate", "system-hibernate", "@hibernate"}, /* solo si el equipo puede */
    {"Log out", "system-log-out", "labwc --exit"},
    {"Restart", "system-reboot", "systemctl reboot"},
    {"Shut down", "system-shutdown", "systemctl poweroff"},
};

/* ================= portapapeles ================= */
static char *clip_dir(const char *sub, bool cache) {
  const char *x = getenv(cache ? "XDG_CACHE_HOME" : "XDG_DATA_HOME");
  char *base = x && *x ? strdup(x) : path_join(G.home, cache ? ".cache" : ".local/share");
  char *d = path_join(base, "labwc-clip"), *r = sub ? path_join(d, sub) : strdup(d);
  free(base); free(d);
  return r;
}
static void clips_free(void) {
  for (int i = 0; i < L.nclips; i++) {
    free(L.clips[i].text); free(L.clips[i].line);
    if (L.clips[i].thumb) pixman_image_unref(L.clips[i].thumb);
  }
  free(L.clips);
  L.clips = NULL;
  L.nclips = 0;
}
static int cmp_mtime(const void *a, const void *b) {
  struct stat sa, sb;
  stat(*(char *const *)a, &sa); stat(*(char *const *)b, &sb);
  return sa.st_mtime < sb.st_mtime ? 1 : sa.st_mtime > sb.st_mtime ? -1 : 0;
}
static Clip *clip_add(void) {
  L.clips = realloc(L.clips, (L.nclips + 1) * sizeof *L.clips);
  Clip *c = &L.clips[L.nclips++];
  memset(c, 0, sizeof *c);
  return c;
}
static void load_clips(void) {
  clips_free();
  /* anclados primero, el mas nuevo arriba */
  char *pd = clip_dir("pins", false);
  mkdir(pd, 0700);
  DIR *d = opendir(pd);
  struct dirent *e;
  char **files = NULL;
  int nf = 0;
  while (d && (e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    files = realloc(files, (nf + 1) * sizeof *files);
    files[nf++] = path_join(pd, e->d_name);
  }
  if (d) closedir(d);
  qsort(files, nf, sizeof *files, cmp_mtime);
  for (int i = 0; i < nf; i++) {
    Clip *c = clip_add();
    c->pin = true;
    c->line = files[i];
    size_t n = strlen(files[i]);
    c->image = n > 4 && !strcmp(files[i] + n - 4, ".png");
    if (c->image) c->text = strdup("Pinned image");
    else {
      char *s = read_file(files[i], NULL);
      char t[220];
      snprintf(t, sizeof t, "%s", s ? s : "");
      for (char *p = t; *p; p++) if (*p == '\n' || *p == '\t') *p = ' ';
      c->text = strdup(t);
      free(s);
    }
  }
  free(files);
  free(pd);
  const char *a[] = {"cliphist", "list", NULL};
  char *out = run_out(a);
  char *sv;
  for (char *l = out ? strtok_r(out, "\n", &sv) : NULL; l; l = strtok_r(NULL, "\n", &sv)) {
    char *tab = strchr(l, '\t');
    if (!tab) continue;
    Clip *c = clip_add();
    c->line = strdup(l);
    const char *t = tab + 1;
    c->image = !strncmp(t, "[[ binary data ", 15);
    if (c->image) { /* "[[ binary data 120 KiB png 1920x1080 ]]" -> "Image 1920x1080" */
      char buf[96] = "Image", cp[256], *sv2;
      snprintf(cp, sizeof cp, "%s", t);
      for (char *k = strtok_r(cp, " ", &sv2); k; k = strtok_r(NULL, " ", &sv2)) {
        int a, b;
        char x;
        if (sscanf(k, "%d%c%d", &a, &x, &b) == 3 && x == 'x') snprintf(buf, sizeof buf, "Image %dx%d", a, b);
      }
      c->text = strdup(buf);
    } else c->text = strdup(t);
  }
  free(out);
}
static void clip_thumb(Clip *c, int px) {
  if (c->tried || !c->image) return;
  c->tried = true;
  if (c->pin) { c->thumb = icon_load_file(c->line, px); return; }
  char id[32];
  snprintf(id, sizeof id, "%.*s", (int)strcspn(c->line, "\t"), c->line);
  const char *a[] = {"cliphist", "decode", id, NULL};
  size_t n = 0;
  char *b = run_out_len(a, &n);
  c->thumb = icon_from_memory((const uint8_t *)b, n, px);
  free(b);
}
/* copia y despues pega en la ventana que vuelve a tener el foco, como Windows.
 * Todo en un solo proceso: el atajo de pegar sale solo cuando la copia ya termino. */
#define PASTE "[ \"$3\" = 1 ] && command -v wtype >/dev/null || exit 0\n" \
              "sleep 0.25; app=$(cat \"$2\" 2>/dev/null)\n" \
              "case $app in foot|footclient|*onsole|*erminal*|kitty|Alacritty|*term|org.wezfurlong.wezterm) wtype -M ctrl -M shift -k v -m shift -m ctrl ;;\n" \
              "*) wtype -M ctrl -k v -m ctrl ;; esac"
static void clip_use(Clip *c) {
  char *act = path_join(G.rt, "labwc-active");
  const char *how = !c->pin ? "printf '%s' \"$1\" | cliphist decode | wl-copy\n" PASTE
                    : c->image ? "wl-copy -t image/png < \"$1\"\n" PASTE : "wl-copy < \"$1\"\n" PASTE;
  const char *v[] = {"sh", "-c", how, "sh", c->line, act, S.clip_paste ? "1" : "0", NULL};
  spawn(v, -1);
  free(act);
}
static void clip_delete(Clip *c) {
  if (c->pin) unlink(c->line);
  else { const char *v[] = {"sh", "-c", "printf '%s' \"$1\" | cliphist delete", "sh", c->line, NULL}; char *o = run_out(v); free(o); }
}
static void clip_pin(Clip *c) {
  if (c->pin) { unlink(c->line); return; }
  char *pd = clip_dir("pins", false), name[64];
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  snprintf(name, sizeof name, "%lld%09ld%s", (long long)ts.tv_sec, ts.tv_nsec, c->image ? ".png" : ".txt");
  char *f = path_join(pd, name);
  const char *v[] = {"sh", "-c", "printf '%s' \"$1\" | cliphist decode > \"$2\"", "sh", c->line, f, NULL};
  char *o = run_out(v);
  free(o); free(f); free(pd);
}

/* ================= filtro ================= */
static void refilter(void) {
  free(L.idx);
  L.idx = NULL;
  L.nidx = 0;
  int total = L.mode == L_APPS ? L.napps : L.mode == L_CLIP ? L.nclips : 6;
  L.idx = malloc(MAX(1, total) * sizeof *L.idx);
  for (int i = 0; i < total; i++) {
    bool ok = true;
    if (L.mode == L_APPS) ok = app_score(&L.apps[i]) > 0;
    else if (L.mode == L_CLIP && L.q[0]) ok = ci_has(L.clips[i].text, L.q);
    else if (L.mode != L_CLIP && i == 2) ok = can_hibernate();
    if (ok) L.idx[L.nidx++] = i;
  }
  if (L.mode == L_APPS) qsort(L.idx, L.nidx, sizeof *L.idx, cmp_app);
  L.sel = CLAMP(L.sel, 0, MAX(0, L.nidx - 1));
  if (L.sel < L.top) L.top = L.sel;
  if (L.sel >= L.top + rows_visible()) L.top = L.sel - rows_visible() + 1;
  L.top = CLAMP(L.top, 0, MAX(0, L.nidx - rows_visible()));
}

/* ================= dibujo ================= */
static void draw_icon(Ctx *c, const char *name, int x, int y, int px) {
  if (!name || !*name) name = "application-x-executable";
  pixman_image_t *img = icon_get(name, px * c->s, NULL);
  if (!img) img = icon_get("application-x-executable", px * c->s, NULL);
  if (img) icon_draw(c, img, x, y, px);
}
static void l_paint(Surf *f, Ctx *c) {
  fill(c, 0, 0, f->w, f->h, C_BG);
  fill(c, 0, 0, f->w, 1, C_BORDER);
  fill(c, 0, f->h - 1, f->w, 1, C_BORDER);
  fill(c, 0, 0, 1, f->h, C_BORDER);
  fill(c, f->w - 1, 0, 1, f->h, C_BORDER);
  if (L.mode != L_SHUTDOWN) fill(c, 1, S.bar_top ? 1 : f->h - 3, f->w - 2, 2, C_ACCENT); /* linea de color junto a la barra */
  int y = PAD, w = f->w - 2 * PAD;
  if (has_search()) {
    fill_round(c, PAD, y, w, SEARCH_H, 4, C_ACCENT);
    fill_round(c, PAD + 1, y + 1, w - 2, SEARCH_H - 2, 3, C_BTN);
    draw_icon(c, "system-search-symbolic", PAD + 10, y + (SEARCH_H - 16) / 2, 16);
    const char *ph = L.mode == L_APPS ? "Type to search" : "Search clipboard";
    int tw = text_draw(c, F_NORMAL, PAD + 34, y, SEARCH_H, w - 44, L.q[0] ? C_FG : C_DIM, L.q[0] ? L.q : ph);
    fill(c, PAD + 34 + (L.q[0] ? tw + 1 : 0), y + 11, 1, SEARCH_H - 22, C_FG);
    y += SEARCH_H + 6;
  }
  if (L.msg[0]) { text_draw(c, L.mode == L_SHUTDOWN ? F_BOLD : F_NORMAL, PAD + 2, y, MSG_H, w, L.mode == L_SHUTDOWN ? C_FG : C_DIM, L.msg); y += MSG_H; }
  int rh = row_h();
  if (!L.nidx) {
    const char *e = L.mode == L_CLIP ? (L.nclips ? "No matches" : "Clipboard history is empty") : "No matches";
    text_draw(c, F_NORMAL, PAD + 6, y, rh, w, C_DIM, e);
    return;
  }
  for (int r = 0; r < rows_visible() && L.top + r < L.nidx; r++) {
    int i = L.idx[L.top + r], ry = y + r * rh;
    bool sel = L.top + r == L.sel, hot = L.top + r == L.hover;
    if (sel) {
      fill_round(c, PAD, ry + 2, w, rh - 4, 4, C_ACTIVE);
      fill_round(c, PAD, ry + 8, 3, rh - 16, 1, C_ACCENT);
    } else if (hot) fill_round(c, PAD, ry + 2, w, rh - 4, 4, C_HOVER);
    if (L.mode == L_APPS) {
      App *a = &L.apps[i];
      draw_icon(c, a->icon, PAD + 10, ry + (rh - 24) / 2, 24);
      text_draw(c, F_NORMAL, PAD + 44, ry, rh, w - 54, C_FG, a->name);
    } else if (L.mode == L_CLIP) {
      Clip *k = &L.clips[i];
      if (k->image) {
        clip_thumb(k, 40 * c->s);
        if (k->thumb) icon_draw(c, k->thumb, PAD + 8, ry + (rh - 40) / 2, 40);
        else draw_icon(c, "image-x-generic", PAD + 16, ry + (rh - 24) / 2, 24);
      } else draw_icon(c, k->pin ? "pin" : "edit-paste", PAD + 16, ry + (rh - 24) / 2, 24);
      if (k->pin) text_draw(c, F_BOLD, PAD + 58, ry + 4, 18, w - 68, C_ACCENT_HI, "Pinned");
      text_draw(c, F_NORMAL, PAD + 58, k->pin ? ry + 20 : ry, k->pin ? rh - 24 : rh, w - 68, C_FG, k->text);
    } else {
      draw_icon(c, PWR[i][1], PAD + 10, ry + (rh - 24) / 2, 24);
      text_draw(c, F_NORMAL, PAD + 44, ry, rh, w - 54, C_FG, PWR[i][0]);
    }
  }
  if (L.nidx > rows_visible()) { /* barra de desplazamiento fina */
    int lh = rows_visible() * rh, th = MAX(16, lh * rows_visible() / L.nidx), ty = y + (lh - th) * L.top / MAX(1, L.nidx - rows_visible());
    fill_round(c, f->w - PAD + 3, ty, 3, th, 1, C_BTN_LINE);
  }
}

/* ================= acciones ================= */
static void activate(void) {
  if (L.sel < 0 || L.sel >= L.nidx) return;
  int i = L.idx[L.sel];
  if (L.mode == L_CLIP) { clip_use(&L.clips[i]); launcher_close(); return; }
  const char *cmd = PWR[i][2];
  if (cmd[0] == '@') { launcher_close(); power_do(cmd + 1); return; }
  if (i == 3 && !getenv("LABWC_PID")) cmd = "pkill -x dwl-bin || pkill -x dwl";
  const char *v[] = {"sh", "-c", cmd, NULL};
  launcher_close();
  spawn(v, -1);
}
static void run_selected_app(void) {
  if (L.mode != L_APPS || L.sel < 0 || L.sel >= L.nidx) { activate(); return; }
  App *a = &L.apps[L.idx[L.sel]];
  launch(a);
  launcher_close();
}
static void move_sel(int d) {
  if (!L.nidx) return;
  L.sel = CLAMP(L.sel + d, 0, L.nidx - 1);
  if (L.sel < L.top) L.top = L.sel;
  if (L.sel >= L.top + rows_visible()) L.top = L.sel - rows_visible() + 1;
  surf_dirty(&L.surf);
}
static void reload_clips_keep(void) {
  int sel = L.sel;
  load_clips();
  L.sel = sel;
  refilter();
  surf_dirty(&L.surf);
}
void launcher_key(uint32_t sym, const char *utf8) {
  if (!L.open) return;
  size_t n = strlen(L.q);
  switch (sym) {
  case XKB_KEY_Escape: launcher_close(); return;
  case XKB_KEY_Return: case XKB_KEY_KP_Enter: run_selected_app(); return;
  case XKB_KEY_Up: case XKB_KEY_KP_Up: case XKB_KEY_ISO_Left_Tab: move_sel(-1); return;
  case XKB_KEY_Down: case XKB_KEY_KP_Down: case XKB_KEY_Tab: move_sel(1); return;
  case XKB_KEY_Page_Up: move_sel(-rows_visible()); return;
  case XKB_KEY_Page_Down: move_sel(rows_visible()); return;
  case XKB_KEY_Home: if (!n) { move_sel(-L.nidx); return; } break;
  case XKB_KEY_End: if (!n) { move_sel(L.nidx); return; } break;
  case XKB_KEY_Delete: case XKB_KEY_KP_Delete:
    if (L.mode == L_CLIP) {
      if (kb_ctrl() && kb_shift()) { const char *v[] = {"cliphist", "wipe", NULL}; char *o = run_out(v); free(o); reload_clips_keep(); }
      else if (L.nidx) { clip_delete(&L.clips[L.idx[L.sel]]); reload_clips_keep(); }
      return;
    }
    break;
  }
  if (L.mode == L_CLIP && kb_ctrl() && (sym == XKB_KEY_p || sym == XKB_KEY_P)) {
    if (L.nidx) { clip_pin(&L.clips[L.idx[L.sel]]); L.sel = 0; reload_clips_keep(); }
    return;
  }
  if (!has_search()) return;
  if (sym == XKB_KEY_BackSpace) {
    if (!n) return;
    while (n > 0 && (L.q[n - 1] & 0xc0) == 0x80) n--;
    if (n > 0) n--;
    L.q[n] = 0;
  } else if (!kb_ctrl() && utf8 && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f && n + strlen(utf8) < sizeof L.q - 1) {
    strcat(L.q, utf8);
  } else return;
  L.sel = 0;
  L.top = 0;
  refilter();
  surf_dirty(&L.surf);
}

/* ================= raton ================= */
static int row_at(int y) {
  int ly = list_y();
  if (y < ly) return -1;
  int r = (y - ly) / row_h();
  if (r >= rows_visible() || L.top + r >= L.nidx) return -1;
  return L.top + r;
}
static void l_motion(Surf *f, int x, int y) {
  int r = row_at(y);
  if (r != L.hover) { L.hover = r; surf_dirty(f); }
}
static void l_leave(Surf *f) { if (L.hover >= 0) { L.hover = -1; surf_dirty(f); } }
static void l_press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  int r = row_at(y);
  if (r < 0) return;
  L.sel = r;
  if (button == 0x110) run_selected_app();
}
static void l_scroll(Surf *f, int x, int y, int dir) {
  int t = CLAMP(L.top + dir * 3, 0, MAX(0, L.nidx - rows_visible()));
  if (t != L.top) { L.top = t; L.hover = row_at(y); surf_dirty(f); }
}
static void l_closed(Surf *f) { launcher_close(); }

/* ================= abrir / cerrar ================= */
static int close_later(sd_event_source *s, uint64_t t, void *u) { launcher_close(); return 0; }
void launcher_focus_lost(struct wl_surface *s) {
  /* se fue el foco (clic en otra ventana): cerrar, como fuzzel */
  if (L.open && s && s == L.surf.s) timer_after(0, close_later, NULL);
}

void launcher_close(void) {
  if (!L.open) return;
  L.open = false;
  kb_release();
  surf_destroy(&L.surf);
  for (int i = 0; i < L.napps; i++) {
    App *a = &L.apps[i];
    free(a->id); free(a->name); free(a->generic); free(a->exec); free(a->icon); free(a->keywords);
  }
  free(L.apps);
  L.apps = NULL;
  L.napps = 0;
  clips_free();
  free(L.idx);
  L.idx = NULL;
  L.nidx = 0;
  icons_reset(); /* los iconos de las apps no se quedan en memoria (la barra recarga los suyos) */
  bar_dirty_all();
  bar_set_layer();
  char *up = path_join(G.rt, "labwc-bar-up");
  unlink(up);
  free(up);
  malloc_trim(0); /* lo que se abrio y se cerro vuelve al sistema */
}

static void open_mode(int mode) {
  L.mode = mode;
  L.q[0] = 0;
  L.msg[0] = 0;
  L.sel = L.top = 0;
  L.hover = -1;
  if (mode == L_APPS) load_apps();
  else if (mode == L_CLIP) {
    load_clips();
    snprintf(L.msg, sizeof L.msg, "%s · Del delete · Ctrl+P pin · Ctrl+Shift+Del clear all", S.clip_paste ? "Enter paste" : "Enter copy");
  } else if (mode == L_SHUTDOWN) {
    snprintf(L.msg, sizeof L.msg, "What do you want to do?");
    L.sel = 99;
  }
  refilter();
  if (mode == L_SHUTDOWN) { L.sel = L.nidx - 1; L.top = 0; } /* "Shut down" marcado */
  L.open = true;
  surf_init(&L.surf);
  L.surf.paint = l_paint;
  L.surf.motion = l_motion;
  L.surf.leave = l_leave;
  L.surf.press = l_press;
  L.surf.scroll = l_scroll;
  L.surf.closed = l_closed;
  uint32_t edge = S.bar_top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
  uint32_t anchor = mode == L_SHUTDOWN ? 0
                    : mode == L_POWER ? edge | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT
                                      : edge | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
  surf_layer(&L.surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, anchor, width(), height(), 0, "labwc-launcher");
  zwlr_layer_surface_v1_set_keyboard_interactivity(L.surf.ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
  wl_surface_commit(L.surf.s);
  kb_acquire();
  bar_set_layer();
}

void shell_command(const char *what) {
  if (!strcmp(what, "layout")) { bar_layout_changed(); return; }
  if (!strcmp(what, "volume")) { bar_refresh_volume(); return; } /* lo avisa "osd" tras las teclas */
  if (!strncmp(what, "task ", 5)) { bar_key(what); return; }
  if (!strncmp(what, "pane ", 5)) { snip_close(); launcher_close(); menu_close(); bar_key(what); return; }
  int mode = !strcmp(what, "menu") || !strcmp(what, "start") ? L_APPS : !strcmp(what, "power") ? L_POWER
             : !strcmp(what, "shutdown") ? L_SHUTDOWN : !strcmp(what, "clip") ? L_CLIP : 0;
  bool was = L.open, same = L.open && L.mode == mode;
  bool any = was || pane_open() || snip_open();
  if (!strcmp(what, "snip")) {
    bool busy = was || pane_open() || any_menu_open();
    pane_close();
    launcher_close();
    menu_close();
    snip_start(busy);
    return;
  }
  snip_close();
  pane_close();
  launcher_close();
  menu_close();
  if (!mode) return; /* "close" u orden desconocida */
  if (!strcmp(what, "menu") && any) return; /* la tecla Win solo cierra si habia algo abierto */
  if (same) return;  /* repetir el mismo boton cierra */
  menu_close();
  if (!wl_list_empty(&G.outputs)) open_mode(mode);
}
