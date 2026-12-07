/* Lanzador propio (reemplaza a fuzzel): menu Inicio, menu de energia y historial del portapapeles (Win+V).
 * Vive dentro de labwc-shell: abrirlo no crea ningun proceso y al cerrarlo se libera todo
 * (lista de apps, iconos, miniaturas y teclado). */
#include "shell.h"
#include <ctype.h>
#include <dirent.h>
#include <pwd.h>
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
  /* menu Inicio (Windows 10): barra lateral, lista con letras y mosaicos anclados */
  struct { int app; char letter; } *ent; /* app = -1: encabezado */
  int nent;
  struct { int app, c, r; } *pins; /* mosaicos anclados: app y casilla (columna, fila) */
  int npins, ttop, tcols, rows;    /* desplazamiento, columnas de mosaicos y alto (renglones), a gusto */
  int drag, dx, dy, px, py;        /* mosaico que se arrastra (-1 ninguno), donde se agarro y donde va */
  bool pressing, moving;
  int resizing;                    /* 1 ancho (columnas), 2 alto */
  bool grid, rail, kbd;     /* cuadricula de letras, barra lateral abierta, se movio con el teclado */
  int hz, hi;               /* bajo el puntero: zona e indice */
  int pop_n, pop_x, pop_y, pop_app, pop_id[6]; /* menu chico dentro del Inicio (energia, anclar) */
  const char *pop_lbl[6];
} L = {.hover = -1};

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
#define RAIL_W 48
#define RAIL_OPEN_W 220
#define SROW 36
#define TILE 100
#define TGAP 4
#define TCOLS L.tcols
#define EDGE 6
static int start_rows(void) { return L.rows ? L.rows : MAX(S.menu_rows, 8); }
static int tiles_w(void) { return L.npins ? 2 * PAD + TCOLS * TILE + (TCOLS - 1) * TGAP : 0; }
static int width(void) { return L.mode == L_APPS ? S.menu_width + tiles_w() : L.mode == L_CLIP ? MAX(W_CLIP, S.menu_width) : W_POWER; }
static int height(void) { return L.mode == L_APPS ? 2 * PAD + start_rows() * SROW : list_y() + rows_visible() * row_h() + PAD; }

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
static void start_paint(Surf *f, Ctx *c);
static void l_paint(Surf *f, Ctx *c) {
  if (L.mode == L_APPS) { start_paint(f, c); return; }
  fill(c, 0, 0, f->w, f->h, C_BG);
  fill(c, 0, 0, f->w, 1, C_BORDER);
  fill(c, 0, f->h - 1, f->w, 1, C_BORDER);
  fill(c, 0, 0, 1, f->h, C_BORDER);
  fill(c, f->w - 1, 0, 1, f->h, C_BORDER);
  int y = PAD, w = f->w - 2 * PAD;
  if (has_search()) {
    fill(c, PAD, y, w, SEARCH_H, C_ACCENT);              /* caja de texto de Windows 10: recta, borde de color al escribir */
    fill(c, PAD + 2, y + 2, w - 4, SEARCH_H - 4, C_BTN);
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
      fill(c, PAD, ry, w, rh, C_ACTIVE);
    } else if (hot) fill(c, PAD, ry, w, rh, C_HOVER);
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


/* ================= menu Inicio como Windows 10 =================
 * Todo se dibuja en la misma superficie (los menus chicos de energia y anclar tambien): nada de procesos ni ventanas
 * extra, y al cerrar se suelta la lista, los anclados y los iconos. */
enum { Z_NONE, Z_LIST, Z_RAIL, Z_TILE, Z_GRID, Z_POP };
enum { R_MENU, R_USER, R_DOCS, R_PICS, R_SETTINGS, R_POWER, R_N };
static const char *const RAIL[R_N][2] = {
    {"Start", "open-menu-symbolic"},          {NULL, "avatar-default-symbolic"},
    {"Documents", "folder-documents-symbolic"}, {"Pictures", "folder-pictures-symbolic"},
    {"Settings", "preferences-system-symbolic"}, {"Power", "system-shutdown-symbolic"},
};
static void pwr_run(int i) {
  const char *cmd = PWR[i][2];
  if (cmd[0] == '@') { launcher_close(); power_do(cmd + 1); return; }
  if (i == 3 && !getenv("LABWC_PID")) cmd = "pkill -x dwl-bin || pkill -x dwl";
  const char *v[] = {"sh", "-c", cmd, NULL};
  launcher_close();
  spawn(v, -1);
}
static char *pins_path(void) { return path_join(G.cfg, "start-pins"); }
static int pin_at(int c, int r) { for (int i = 0; i < L.npins; i++) if (L.pins[i].c == c && L.pins[i].r == r) return i; return -1; }
static void pin_free_cell(int i) { /* primera casilla libre, renglon por renglon */
  for (int r = 0;; r++)
    for (int c = 0; c < TCOLS; c++) if (pin_at(c, r) < 0) { L.pins[i].c = c; L.pins[i].r = r; return; }
}
/* start-pins: "#size columnas renglones" y luego "columna renglon id.desktop" (o solo el id: se acomoda solo) */
static void load_pins(void) {
  free(L.pins);
  L.pins = NULL;
  L.npins = 0;
  L.tcols = 3; L.rows = 0;
  char *p = pins_path(), *s = read_file(p, NULL), *sv;
  for (char *l = s ? strtok_r(s, "\n", &sv) : NULL; l; l = strtok_r(NULL, "\n", &sv)) {
    int c = -1, r = -1, n = 0;
    if (sscanf(l, "#size %d %d", &c, &r) == 2) { L.tcols = CLAMP(c, 1, 8); L.rows = r ? CLAMP(r, 8, 24) : 0; continue; }
    if (sscanf(l, "%d %d %n", &c, &r, &n) < 2 || !n) { c = r = -1; n = 0; }
    for (int i = 0; i < L.napps; i++)
      if (!strcmp(L.apps[i].id, l + n)) {
        L.pins = realloc(L.pins, (L.npins + 1) * sizeof *L.pins);
        L.pins[L.npins].app = i; L.pins[L.npins].c = -1; L.pins[L.npins].r = -1;
        if (c >= 0 && c < TCOLS && r >= 0 && pin_at(c, r) < 0) { L.pins[L.npins].c = c; L.pins[L.npins].r = r; }
        L.npins++;
        break;
      }
  }
  for (int i = 0; i < L.npins; i++) if (L.pins[i].c < 0) pin_free_cell(i);
  free(s); free(p);
}
static void save_pins(void) {
  char *p = pins_path(), *tmp;
  if (asprintf(&tmp, "%s.tmp", p) >= 0) {
    FILE *f = fopen(tmp, "we");
    if (f) {
      fprintf(f, "#size %d %d\n", L.tcols, L.rows);
      for (int i = 0; i < L.npins; i++) fprintf(f, "%d %d %s\n", L.pins[i].c, L.pins[i].r, L.apps[L.pins[i].app].id);
      fclose(f);
      rename(tmp, p);
    }
    free(tmp);
  }
  free(p);
}
static int pin_of(int app) { for (int i = 0; i < L.npins; i++) if (L.pins[i].app == app) return i; return -1; }
static void reflow_pins(void) { /* menos columnas: los que quedan fuera buscan lugar */
  for (int i = 0; i < L.npins; i++) if (L.pins[i].c >= TCOLS) { L.pins[i].c = L.pins[i].r = -1; }
  for (int i = 0; i < L.npins; i++) if (L.pins[i].c < 0) pin_free_cell(i);
}
static char letter_of(const char *n) { int c = toupper((unsigned char)(n && *n ? *n : '#')); return c >= 'A' && c <= 'Z' ? c : '#'; }
static int cmp_name(const void *x, const void *y) {
  App *a = &L.apps[*(const int *)x], *b = &L.apps[*(const int *)y];
  char la = letter_of(a->name), lb = letter_of(b->name);
  if (la != lb) return la == '#' ? -1 : lb == '#' ? 1 : la - lb;
  return strcasecmp(a->name, b->name);
}
static int cmp_uses(const void *x, const void *y) { return L.apps[*(const int *)y].uses - L.apps[*(const int *)x].uses; }
static void ent_add(int app, char letter) {
  L.ent = realloc(L.ent, (L.nent + 1) * sizeof *L.ent);
  L.ent[L.nent].app = app; L.ent[L.nent++].letter = letter;
}
static int list_rows(void) { return start_rows() - (L.q[0] ? 1 : 0); }
static bool is_app(int e) { return e >= 0 && e < L.nent && L.ent[e].app >= 0; }
static void start_build(void) {
  free(L.ent);
  L.ent = NULL;
  L.nent = 0;
  int *ix = malloc(MAX(1, L.napps) * sizeof *ix), n = 0;
  for (int i = 0; i < L.napps; i++) if (app_score(&L.apps[i]) > 0) ix[n++] = i;
  if (L.q[0]) { /* buscando: los resultados, el mejor primero */
    qsort(ix, n, sizeof *ix, cmp_app);
    for (int i = 0; i < n; i++) ent_add(ix[i], 0);
  } else {
    if (S.menu_frequent) { /* "Most used": las 5 mas abiertas */
      int *u = malloc(MAX(1, n) * sizeof *u), k = 0;
      for (int i = 0; i < n; i++) if (L.apps[ix[i]].uses > 0) u[k++] = ix[i];
      qsort(u, k, sizeof *u, cmp_uses);
      if (k) ent_add(-1, '*');
      for (int i = 0; i < MIN(k, 5); i++) ent_add(u[i], 0);
      free(u);
    }
    qsort(ix, n, sizeof *ix, cmp_name);
    char last = 0;
    for (int i = 0; i < n; i++) {
      char l = letter_of(L.apps[ix[i]].name);
      if (l != last) { ent_add(-1, l); last = l; }
      ent_add(ix[i], 0);
    }
  }
  free(ix);
  L.top = 0;
  L.sel = 0;
  while (L.sel < L.nent && !is_app(L.sel)) L.sel++;
}
static void start_scroll_to(int e) {
  if (e < L.top) L.top = e;
  if (e >= L.top + list_rows()) L.top = e - list_rows() + 1;
  L.top = CLAMP(L.top, 0, MAX(0, L.nent - list_rows()));
}
static void start_move(int d) {
  int e = L.sel;
  for (int k = 0; k < L.nent; k++) {
    e += d;
    if (e < 0 || e >= L.nent) return;
    if (is_app(e)) break;
  }
  if (!is_app(e)) return;
  L.sel = e;
  L.kbd = true;
  start_scroll_to(e);
  surf_dirty(&L.surf);
}
static void open_dir(const char *key, const char *fallback) { /* carpeta de user-dirs.dirs (traducida) */
  char *ud = path_join(G.cfg, "../user-dirs.dirs"), *s = read_file(ud, NULL), *v = s ? strstr(s, key) : NULL, *dir = NULL;
  if (v) {
    v += strlen(key);
    char *e = strchr(v, '"');
    if (e) *e = 0;
    dir = !strncmp(v, "$HOME", 5) ? path_join(G.home, v + 5 + (v[5] == '/')) : strdup(v);
  }
  if (!dir) dir = path_join(G.home, fallback);
  char *f = path_join(G.cfg, "files");
  const char *a[] = {f, dir, NULL};
  spawn(a, -1);
  free(f); free(dir); free(s); free(ud);
}
static void pop_open(int x, int y, int app) {
  L.pop_n = 0;
  L.pop_app = app;
  #define POP(l, id) (L.pop_lbl[L.pop_n] = l, L.pop_id[L.pop_n++] = id)
  if (app >= 0) POP(pin_of(app) >= 0 ? "Unpin from Start" : "Pin to Start", 10);
  if (app >= 0) POP(taskbar_pinned(L.apps[app].id) ? "Unpin from taskbar" : "Pin to taskbar", 11);
  else if (app == -2) { POP("Lock", 0); POP("Sign out", 3); }
  else { POP("Sleep", 1); if (can_hibernate()) POP("Hibernate", 2); POP("Shut down", 5); POP("Restart", 4); }
  #undef POP
  int w = 180, h = L.pop_n * SROW + 2;
  L.pop_x = CLAMP(x, 0, L.surf.w - w);
  L.pop_y = CLAMP(y - (app < 0 ? h : 0), 0, L.surf.h - h); /* los de la barra lateral se abren hacia arriba */
  L.hz = Z_POP; L.hi = 0;
  surf_dirty(&L.surf);
}
static void pop_act(int k) {
  int id = L.pop_id[k], app = L.pop_app;
  L.pop_n = 0;
  if (id == 10 && app >= 0) {
    int p = pin_of(app);
    if (p >= 0) { memmove(&L.pins[p], &L.pins[p + 1], (L.npins - p - 1) * sizeof *L.pins); L.npins--; }
    else {
      L.pins = realloc(L.pins, (L.npins + 1) * sizeof *L.pins);
      L.pins[L.npins].app = app; L.pins[L.npins].c = -1;
      L.npins++;
      pin_free_cell(L.npins - 1);
    }
    save_pins();
    L.ttop = 0;
    surf_resize(&L.surf, width(), height()); /* aparece o se va la columna de mosaicos */
  } else if (id == 11 && app >= 0) taskbar_pin(L.apps[app].id, !taskbar_pinned(L.apps[app].id));
  else if (id < 6) { pwr_run(id); return; }
  surf_dirty(&L.surf);
}
static int rail_y(int i);
static void rail_act(int i) {
  switch (i) {
  case R_MENU: L.rail = !L.rail; surf_dirty(&L.surf); return;
  case R_USER: case R_POWER: pop_open(RAIL_W, rail_y(i) + 48, i == R_USER ? -2 : -1); return;
  case R_DOCS: launcher_close(); open_dir("XDG_DOCUMENTS_DIR=\"", "Documents"); return;
  case R_PICS: launcher_close(); open_dir("XDG_PICTURES_DIR=\"", "Pictures"); return;
  case R_SETTINGS: launcher_close(); open_settings(NULL); return;
  }
}
static int rail_y(int i) { return i == R_MENU ? PAD : L.surf.h - PAD - (R_N - i) * 48; }
/* que hay en x,y */
static int start_hit(int x, int y, int *idx) {
  *idx = -1;
  if (L.pop_n) {
    if (x >= L.pop_x && x < L.pop_x + 180 && y >= L.pop_y + 1 && y < L.pop_y + 1 + L.pop_n * SROW) { *idx = (y - L.pop_y - 1) / SROW; return Z_POP; }
    return Z_NONE;
  }
  if (x < (L.rail ? RAIL_OPEN_W : RAIL_W)) {
    for (int i = 0; i < R_N; i++) if (y >= rail_y(i) && y < rail_y(i) + 48) { *idx = i; return Z_RAIL; }
    return Z_NONE;
  }
  int lx = RAIL_W, lw = S.menu_width - RAIL_W;
  if (x < lx + lw) {
    if (L.grid) {
      int cw = lw / 4, c = (x - lx) / cw, r = (y - PAD) / 48;
      if (y >= PAD && c < 4 && r * 4 + c < 27) { *idx = r * 4 + c; return Z_GRID; }
      return Z_NONE;
    }
    int y0 = PAD + (L.q[0] ? SROW : 0);
    if (y < y0) return Z_NONE;
    int e = L.top + (y - y0) / SROW;
    if ((y - y0) / SROW < list_rows() && e < L.nent) { *idx = e; return Z_LIST; }
    return Z_NONE;
  }
  int tx = x - S.menu_width - PAD, ty = y - PAD;
  if (tx < 0 || ty < 0) return Z_NONE;
  int c = tx / (TILE + TGAP), r = ty / (TILE + TGAP) + L.ttop, t = pin_at(c, r);
  if (c < TCOLS && tx % (TILE + TGAP) < TILE && ty % (TILE + TGAP) < TILE && t >= 0) { *idx = t; return Z_TILE; }
  return Z_NONE;
}
static const char GRID[] = "#ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static void tile_paint(Ctx *c, int t, int x, int y, bool hot) {
  App *a = &L.apps[L.pins[t].app];
  fill(c, x, y, TILE, TILE, hot ? C_ACCENT_HI : C_ACCENT);
  draw_icon(c, a->icon, x + (TILE - 32) / 2, y + 22, 32);
  text_draw(c, F_NORMAL, x + 6, y + TILE - 26, 22, TILE - 12, C_WHITE, a->name);
}
static void tile_cell(int x, int y, int *c, int *r) { /* casilla bajo el centro del mosaico que se arrastra */
  int cx = x - L.dx + TILE / 2 - S.menu_width - PAD, cy = y - L.dy + TILE / 2 - PAD;
  *c = CLAMP(cx / (TILE + TGAP), 0, TCOLS - 1);
  *r = MAX(0, cy / (TILE + TGAP) + L.ttop);
}
static int edge_at(int x, int y) { /* 1 borde derecho (ancho de los mosaicos), 2 borde de arriba (alto) */
  if (L.npins && x >= L.surf.w - EDGE) return 1;
  if (!S.bar_top && y < EDGE) return 2;
  return 0;
}
static void start_resize(int x, int y) {
  if (L.resizing == 1) {
    int n = CLAMP((x - S.menu_width - PAD + TILE / 2) / (TILE + TGAP), 1, 8);
    if (n == L.tcols) return;
    L.tcols = n;
    reflow_pins();
  } else {
    int n = CLAMP((L.surf.h - y - 2 * PAD + SROW / 2) / SROW, 8, 24); /* crece hacia arriba: la barra queda abajo */
    if (n == start_rows()) return;
    L.rows = n;
    L.top = CLAMP(L.top, 0, MAX(0, L.nent - list_rows()));
  }
  surf_resize(&L.surf, width(), height());
  surf_dirty(&L.surf);
}
static void start_paint(Surf *f, Ctx *c) {
  fill(c, 0, 0, f->w, f->h, C_BG);
  fill(c, 0, 0, f->w, 1, C_BORDER);
  fill(c, f->w - 1, 0, 1, f->h, C_BORDER);
  if (S.bar_top) fill(c, 0, f->h - 1, f->w, 1, C_BORDER);
  int lx = RAIL_W, lw = S.menu_width - RAIL_W;
  /* lista de apps */
  if (L.grid) { /* cuadricula de letras: las que no tienen apps, apagadas */
    int cw = lw / 4;
    for (int k = 0; k < 27; k++) {
      bool has = false;
      for (int e = 0; e < L.nent && !has; e++) has = L.ent[e].app < 0 && L.ent[e].letter == GRID[k];
      int x = lx + (k % 4) * cw, y = PAD + (k / 4) * 48;
      if (L.hz == Z_GRID && L.hi == k && has) fill(c, x + 2, y + 2, cw - 4, 44, C_HOVER);
      char t[2] = {GRID[k], 0};
      text_draw(c, F_BOLD, x + (cw - text_width(c, F_BOLD, t)) / 2, y, 48, cw, has ? C_FG : 0xff555555, t);
    }
  } else {
    int y = PAD;
    if (L.q[0]) { /* lo que se escribe, como la busqueda de Windows */
      fill(c, lx + 4, y + 2, lw - 8, SROW - 4, C_ACCENT);
      fill(c, lx + 5, y + 3, lw - 10, SROW - 6, C_BTN);
      int tw = text_draw(c, F_NORMAL, lx + 14, y, SROW, lw - 28, C_FG, L.q);
      fill(c, lx + 15 + tw, y + 10, 1, SROW - 20, C_FG);
      y += SROW;
    }
    for (int r = 0; r < list_rows() && L.top + r < L.nent; r++) {
      int e = L.top + r, ry = y + r * SROW;
      bool hot = L.hz == Z_LIST && L.hi == e;
      if (L.ent[e].app < 0) {
        if (hot) fill(c, lx + 4, ry, lw - 8, SROW, C_HOVER);
        char t[2] = {L.ent[e].letter, 0};
        text_draw(c, F_BOLD, lx + 14, ry, SROW, lw - 28, C_FG, L.ent[e].letter == '*' ? "Most used" : t);
        continue;
      }
      App *a = &L.apps[L.ent[e].app];
      if ((L.kbd || L.q[0]) && e == L.sel) fill(c, lx + 4, ry, lw - 8, SROW, C_ACTIVE);
      else if (hot) fill(c, lx + 4, ry, lw - 8, SROW, C_HOVER);
      draw_icon(c, a->icon, lx + 12, ry + (SROW - 24) / 2, 24);
      text_draw(c, F_NORMAL, lx + 46, ry, SROW, lw - 56, C_FG, a->name);
    }
    if (!L.nent) text_draw(c, F_NORMAL, lx + 14, y, SROW, lw - 28, C_DIM, "No matches");
    if (L.nent > list_rows()) {
      int lh = list_rows() * SROW, th = MAX(16, lh * list_rows() / L.nent), ty = y + (lh - th) * L.top / MAX(1, L.nent - list_rows());
      fill_round(c, lx + lw - 5, ty, 3, th, 1, C_BTN_LINE);
    }
  }
  /* mosaicos anclados */
  int tx0 = S.menu_width + PAD;
  if (L.moving) { /* casilla donde caera el mosaico que se arrastra */
    int cc, rr;
    tile_cell(L.px, L.py, &cc, &rr);
    if (rr - L.ttop >= 0) fill(c, tx0 + cc * (TILE + TGAP), PAD + (rr - L.ttop) * (TILE + TGAP), TILE, TILE, C_BTN_LINE);
  }
  for (int t = 0; t < L.npins; t++) {
    if (L.moving && t == L.drag) continue;
    int x = tx0 + L.pins[t].c * (TILE + TGAP), y = PAD + (L.pins[t].r - L.ttop) * (TILE + TGAP);
    if (y < 0 || y + TILE > f->h - PAD) continue;
    tile_paint(c, t, x, y, L.hz == Z_TILE && L.hi == t);
  }
  if (L.moving) tile_paint(c, L.drag, L.px - L.dx, L.py - L.dy, true); /* el que va en la mano, encima */
  /* barra lateral (abierta con la hamburguesa: con nombres, encima de la lista) */
  int rw = L.rail ? RAIL_OPEN_W : RAIL_W;
  if (L.rail) { fill(c, 0, 0, rw, f->h, C_MENU); fill(c, rw - 1, 0, 1, f->h, C_BORDER); }
  for (int i = 0; i < R_N; i++) {
    int y = rail_y(i);
    if (L.hz == Z_RAIL && L.hi == i) fill(c, 0, y, rw, 48, L.rail ? C_MENU_HOT : C_HOVER);
    if (i == R_MENU) for (int k = 0; k < 3; k++) fill(c, (RAIL_W - 16) / 2, y + 18 + k * 5, 16, 1, C_FG); /* hamburguesa sin icono */
    else draw_icon(c, RAIL[i][1], (RAIL_W - 16) / 2, y + 16, 16);
    if (L.rail) {
      const char *t = RAIL[i][0];
      struct passwd *pw = i == R_USER ? getpwuid(getuid()) : NULL;
      char nm[64];
      if (pw) { snprintf(nm, sizeof nm, "%s", pw->pw_gecos && *pw->pw_gecos ? pw->pw_gecos : pw->pw_name); nm[strcspn(nm, ",")] = 0; t = nm; }
      text_draw(c, i == R_MENU ? F_BOLD : F_NORMAL, RAIL_W, y, 48, rw - RAIL_W - 8, C_FG, t ? t : "");
    }
  }
  /* menu chico */
  if (L.pop_n) {
    int w = 180, h = L.pop_n * SROW + 2;
    fill(c, L.pop_x, L.pop_y, w, h, C_BORDER);
    fill(c, L.pop_x + 1, L.pop_y + 1, w - 2, h - 2, C_MENU);
    for (int k = 0; k < L.pop_n; k++) {
      int y = L.pop_y + 1 + k * SROW;
      if (L.hz == Z_POP && L.hi == k) fill(c, L.pop_x + 1, y, w - 2, SROW, C_MENU_HOT);
      text_draw(c, F_NORMAL, L.pop_x + 14, y, SROW, w - 28, C_FG, L.pop_lbl[k]);
    }
  }
}
static void start_motion(int x, int y) {
  if (L.resizing) { start_resize(x, y); return; }
  if (L.pressing && L.drag >= 0) {
    if (!L.moving && abs(x - L.px) + abs(y - L.py) > 6) L.moving = true;
    L.px = x; L.py = y;
    if (L.moving) surf_dirty(&L.surf);
    return;
  }
  int e = L.pop_n ? 0 : edge_at(x, y);
  surf_cursor(&L.surf, e == 1 ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE : e == 2 ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE : 0);
  int i, z = start_hit(x, y, &i);
  if (z == Z_LIST && !is_app(i) && L.q[0]) z = Z_NONE;
  if (z != L.hz || i != L.hi) { L.hz = z; L.hi = i; surf_dirty(&L.surf); }
}
static void start_press(int x, int y, uint32_t button) {
  int i, z = start_hit(x, y, &i);
  bool right = button == 0x111;
  if (!right && !L.pop_n && !L.rail && (L.resizing = edge_at(x, y))) return;
  if (L.pop_n) { if (z == Z_POP && !right) pop_act(i); else { L.pop_n = 0; surf_dirty(&L.surf); } return; }
  if (z != Z_RAIL && L.rail) { L.rail = false; surf_dirty(&L.surf); return; } /* clic fuera: se pliega */
  if (z == Z_NONE && L.grid && x < S.menu_width) { L.grid = false; surf_dirty(&L.surf); return; }
  switch (z) {
  case Z_RAIL: if (!right) rail_act(i); break;
  case Z_GRID: {
    for (int e = 0; e < L.nent; e++)
      if (L.ent[e].app < 0 && L.ent[e].letter == GRID[i]) { L.grid = false; L.top = CLAMP(e, 0, MAX(0, L.nent - list_rows())); surf_dirty(&L.surf); return; }
    break;
  }
  case Z_LIST:
    if (!is_app(i)) { if (!L.q[0] && !right) { L.grid = true; L.hz = Z_NONE; surf_dirty(&L.surf); } break; } /* letra: cuadricula A-Z */
    if (right) { pop_open(x, y, L.ent[i].app); break; }
    launch(&L.apps[L.ent[i].app]);
    launcher_close();
    break;
  case Z_TILE: /* se abre al soltar sin moverlo; arrastrado, se cambia de casilla */
    if (right) { pop_open(x, y, L.pins[i].app); break; }
    L.pressing = true; L.moving = false; L.drag = i;
    L.dx = x - (S.menu_width + PAD + L.pins[i].c * (TILE + TGAP));
    L.dy = y - (PAD + (L.pins[i].r - L.ttop) * (TILE + TGAP));
    L.px = x; L.py = y;
    break;
  }
}
static void start_release(int x, int y) {
  if (L.resizing) { L.resizing = 0; save_pins(); return; }
  if (!L.pressing) return;
  int t = L.drag;
  bool moved = L.moving;
  L.pressing = L.moving = false;
  L.drag = -1;
  if (t < 0 || t >= L.npins) return;
  if (!moved) { launch(&L.apps[L.pins[t].app]); launcher_close(); return; }
  int c, r, o;
  tile_cell(x, y, &c, &r);
  if ((o = pin_at(c, r)) >= 0 && o != t) { L.pins[o].c = L.pins[t].c; L.pins[o].r = L.pins[t].r; } /* ocupada: se cambian */
  L.pins[t].c = c; L.pins[t].r = r;
  save_pins();
  surf_dirty(&L.surf);
}
static void start_wheel(int x, int y, int dir) {
  if (L.pop_n || L.grid) return;
  if (x >= S.menu_width) { /* mosaicos */
    int rows = 0, fit = (L.surf.h - 2 * PAD + TGAP) / (TILE + TGAP);
    for (int i = 0; i < L.npins; i++) rows = MAX(rows, L.pins[i].r + 1);
    int t = CLAMP(L.ttop + dir, 0, MAX(0, rows - fit));
    if (t != L.ttop) { L.ttop = t; surf_dirty(&L.surf); }
    return;
  }
  int t = CLAMP(L.top + dir * 3, 0, MAX(0, L.nent - list_rows()));
  if (t != L.top) { L.top = t; start_motion(x, y); surf_dirty(&L.surf); }
}
/* teclado: escribir busca; flechas y Enter; Esc cierra lo de encima primero */
static bool start_key(uint32_t sym, const char *utf8) {
  if (L.pop_n) {
    if (sym == XKB_KEY_Escape) L.pop_n = 0;
    else if (sym == XKB_KEY_Up || sym == XKB_KEY_Down) { L.hz = Z_POP; L.hi = CLAMP((L.hz == Z_POP ? L.hi : -1) + (sym == XKB_KEY_Down ? 1 : -1), 0, L.pop_n - 1); }
    else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && L.hz == Z_POP && L.hi >= 0) { pop_act(L.hi); return true; }
    surf_dirty(&L.surf);
    return true;
  }
  if (sym == XKB_KEY_Escape && (L.grid || L.rail)) { L.grid = L.rail = false; surf_dirty(&L.surf); return true; }
  switch (sym) {
  case XKB_KEY_Escape: launcher_close(); return true;
  case XKB_KEY_Return: case XKB_KEY_KP_Enter:
    if (is_app(L.sel)) { launch(&L.apps[L.ent[L.sel].app]); launcher_close(); }
    return true;
  case XKB_KEY_Up: case XKB_KEY_KP_Up: case XKB_KEY_ISO_Left_Tab: start_move(-1); return true;
  case XKB_KEY_Down: case XKB_KEY_KP_Down: case XKB_KEY_Tab: start_move(1); return true;
  case XKB_KEY_Page_Up: for (int k = 0; k < list_rows(); k++) start_move(-1); return true;
  case XKB_KEY_Page_Down: for (int k = 0; k < list_rows(); k++) start_move(1); return true;
  }
  size_t n = strlen(L.q);
  if (sym == XKB_KEY_BackSpace) {
    if (!n) return true;
    while (n > 0 && (L.q[n - 1] & 0xc0) == 0x80) n--;
    if (n > 0) n--;
    L.q[n] = 0;
  } else if (!kb_ctrl() && utf8 && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f && n + strlen(utf8) < sizeof L.q - 1) {
    strcat(L.q, utf8);
  } else return true;
  L.grid = L.rail = false;
  start_build();
  surf_dirty(&L.surf);
  return true;
}

/* ================= acciones ================= */
static void activate(void) {
  if (L.sel < 0 || L.sel >= L.nidx) return;
  int i = L.idx[L.sel];
  if (L.mode == L_CLIP) { clip_use(&L.clips[i]); launcher_close(); return; }
  pwr_run(i);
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
  if (L.mode == L_APPS) { start_key(sym, utf8); return; }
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
  if (L.mode == L_APPS) { start_motion(x, y); return; }
  int r = row_at(y);
  if (r != L.hover) { L.hover = r; surf_dirty(f); }
}
static void l_leave(Surf *f) {
  if (L.mode == L_APPS) { if (L.hz != Z_POP && L.hz) { L.hz = Z_NONE; surf_dirty(f); } return; }
  if (L.hover >= 0) { L.hover = -1; surf_dirty(f); }
}
static void l_press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  if (L.mode == L_APPS) { start_press(x, y, button); return; }
  int r = row_at(y);
  if (r < 0) return;
  L.sel = r;
  if (button == 0x110) run_selected_app();
}
static void l_release(Surf *f, int x, int y, uint32_t button) { if (L.mode == L_APPS) start_release(x, y); }
static void l_scroll(Surf *f, int x, int y, int dir) {
  if (L.mode == L_APPS) { start_wheel(x, y, dir); return; }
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
  free(L.ent); L.ent = NULL; L.nent = 0;
  free(L.pins); L.pins = NULL; L.npins = 0;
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
  L.grid = L.rail = L.kbd = false;
  L.pop_n = L.ttop = L.resizing = 0;
  L.drag = -1;
  L.pressing = L.moving = false;
  L.hz = Z_NONE;
  if (mode == L_APPS) { load_apps(); load_pins(); start_build(); }
  else if (mode == L_CLIP) {
    load_clips();
    snprintf(L.msg, sizeof L.msg, "%s · Del delete · Ctrl+P pin · Ctrl+Shift+Del clear all", S.clip_paste ? "Enter paste" : "Enter copy");
  } else if (mode == L_SHUTDOWN) {
    snprintf(L.msg, sizeof L.msg, "What do you want to do?");
    L.sel = 99;
  }
  if (mode != L_APPS) refilter();
  if (mode == L_SHUTDOWN) { L.sel = L.nidx - 1; L.top = 0; } /* "Shut down" marcado */
  L.open = true;
  surf_init(&L.surf);
  L.surf.paint = l_paint;
  L.surf.motion = l_motion;
  L.surf.leave = l_leave;
  L.surf.press = l_press;
  L.surf.release = l_release;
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
  if (!strncmp(what, "desk ", 5)) { desk_command(what + 5); return; }
  if (!strcmp(what, "layout")) { bar_layout_changed(); return; }
  if (!strcmp(what, "volume")) { bar_refresh_volume(); return; } /* lo avisa "osd" tras las teclas */
  if (!strncmp(what, "task ", 5)) { bar_key(what); return; }
  if (!strncmp(what, "pane ", 5)) { snip_close(); launcher_close(); menu_close(); bar_key(what); return; }
  int mode = !strcmp(what, "menu") || !strcmp(what, "start") ? L_APPS : !strcmp(what, "power") ? L_POWER
             : !strcmp(what, "shutdown") ? L_SHUTDOWN : !strcmp(what, "clip") ? L_CLIP : 0;
  bool was = L.open, same = L.open && L.mode == mode;
  bool any = was || pane_open() || snip_open();
  if (!strcmp(what, "snip")) { snip_start(false); return; } /* captura con lo que este abierto; se cierra al congelar */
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
