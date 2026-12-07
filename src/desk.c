/* Escritorio como Windows 10: los archivos de la carpeta Escritorio como iconos sobre el fondo, con Papelera de reciclaje.
 * Cada icono es una superficie chiquita (76x94) en la capa de abajo, no una capa de pantalla completa: los clics en el
 * resto del escritorio siguen llegando a labwc (su menu) y no hay un buffer del tamano de la pantalla.
 * La carpeta solo se vuelve a leer cuando cambia (inotify): quieto no gasta nada.
 * Clic: seleccionar (Ctrl+clic: varios). Doble clic o Enter: abrir. Arrastrar: mover (sobre una carpeta: meterlo; sobre
 * la Papelera: borrarlo). Supr: a la Papelera. F2: cambiar nombre. Clic derecho: menu. */
#include "shell.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CW 76   /* celda, como Windows 10 con iconos medianos */
#define CH 94
#define ICON 48
#define GX 2
#define GY 2
#define BTN_LEFT 0x110
#define BTN_RIGHT 0x111

typedef struct Item {
  Surf surf;  /* primero: los eventos llegan con el Surf */
  char *file; /* nombre dentro de la carpeta; NULL = Papelera */
  char *label, *icon, *icon2, *exec, *url;
  bool dir, app, term, sel, hover, keep, was; /* was: seleccionado antes de encerrar con el raton */
  int col, row; /* celda; -1 sin lugar todavia */
  int x, y;     /* posicion actual en px (cambia al arrastrar) */
  int sx, sy;   /* donde estaba al empezar a arrastrar */
  bool mv;      /* se esta arrastrando (con los demas seleccionados) */
  long long sk; /* al ordenar: su tamano o fecha */
  bool tmp;     /* lugar prestado: su lugar guardado no cabe ahora (pantalla mas chica); no se guarda encima */
} Item;

static struct {
  Item **it;
  int n;
  char *dir, *trash, *db;
  Output *out;
  int cols, rows;
  bool scanned, kfocus, trash_full;
  sd_event_source *timer, *leave_t;
  Item *last; uint64_t last_ms; /* doble clic */
  Item *drag; int ox, oy, gx0, gy0; bool moving;
  char lang[16], lang2[8];
} D;

static struct {
  Item *it;
  char s[256];
  int cur, a, b; /* cursor y seleccion (bytes) */
  Surf box, catcher;
  struct wp_viewport *vp;
} R;

static uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static char *item_path(Item *t) { return t->file ? path_join(D.dir, t->file) : NULL; }
static void mkdirs(const char *p) {
  char b[1024];
  snprintf(b, sizeof b, "%s", p);
  for (char *s = b + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(b, 0755); *s = '/'; }
  mkdir(b, 0755);
}

/* ---------- posiciones guardadas: "col fila nombre" por linea ---------- */
static bool db_get(const char *name, int *c, int *r) {
  for (const char *p = D.db; p && *p;) {
    const char *e = p + strcspn(p, "\n");
    int a, b, n = 0;
    if (sscanf(p, "%d %d %n", &a, &b, &n) == 2 && n && (size_t)(e - p - n) == strlen(name) && !strncmp(p + n, name, e - p - n)) {
      *c = a; *r = b;
      return true;
    }
    p = *e ? e + 1 : e;
  }
  return false;
}
static void db_save(void) {
  size_t len = 0, cap = 256;
  char *s = malloc(cap);
  s[0] = 0;
  for (int i = 0; i < D.n; i++) {
    Item *t = D.it[i];
    const char *nm = t->file ? t->file : "::trash";
    int c = t->col, r = t->row;
    if (t->tmp || c < 0) { if (!db_get(nm, &c, &r)) continue; } /* sin lugar o prestado: se conserva el guardado */
    size_t need = len + strlen(nm) + 32;
    if (need > cap) s = realloc(s, cap = need * 2);
    len += sprintf(s + len, "%d %d %s\n", c, r, nm);
  }
  free(D.db);
  D.db = s;
  char *p = path_join(G.cfg, "desktop-icons"), *tmp = path_join(G.cfg, ".desktop-icons.tmp");
  FILE *f = fopen(tmp, "we");
  if (f) { fputs(s, f); fclose(f); rename(tmp, p); }
  free(p); free(tmp);
}

/* ---------- que icono y nombre lleva cada archivo ---------- */
static char *globs, *generic; /* /usr/share/mime: se leen al revisar la carpeta y se sueltan */
static char *mime_of(const char *name) {
  char low[256];
  size_t n = 0;
  for (; name[n] && n < sizeof low - 1; n++) low[n] = name[n] >= 'A' && name[n] <= 'Z' ? name[n] + 32 : name[n];
  low[n] = 0;
  int bw = -1;
  size_t bl = 0;
  const char *bm = NULL, *bme = NULL;
  for (const char *p = globs; p && *p;) {
    const char *e = p + strcspn(p, "\n"), *c1 = memchr(p, ':', e - p), *c2 = c1 ? memchr(c1 + 1, ':', e - c1 - 1) : NULL;
    if (*p != '#' && c2 && c2[1] == '*' && c2[2] == '.') {
      const char *pat = c2 + 2, *pe = memchr(pat, ':', e - pat);
      if (!pe) pe = e;
      size_t pl = pe - pat;
      int w = atoi(p);
      if (pl <= n && !memchr(pat, '*', pl) && !memchr(pat, '[', pl) && !memchr(pat, '?', pl) && !strncmp(low + n - pl, pat, pl) &&
          (w > bw || (w == bw && pl > bl))) { bw = w; bl = pl; bm = c1 + 1; bme = c2; }
    }
    p = *e ? e + 1 : e;
  }
  return bm ? strndup(bm, bme - bm) : NULL;
}
static void file_icon(Item *t, const char *path, struct stat *st) {
  char *m = mime_of(t->file);
  if (!m) { t->icon = strdup(st->st_mode & S_IXUSR ? "application-x-executable" : "text-x-generic"); return; }
  size_t ml = strlen(m);
  for (const char *p = generic; p && *p;) { /* "mime:icono-generico" */
    const char *e = p + strcspn(p, "\n");
    if ((size_t)(e - p) > ml && p[ml] == ':' && !strncmp(p, m, ml)) { t->icon2 = strndup(p + ml + 1, e - p - ml - 1); break; }
    p = *e ? e + 1 : e;
  }
  for (char *c = m; *c; c++) if (*c == '/') *c = '-';
  t->icon = m;
  if (!t->icon2) t->icon2 = strdup(!strncmp(m, "text-", 5) ? "text-x-generic" : "unknown");
}
/* acceso directo .desktop: nombre traducido, icono y orden. Solo se ejecuta si tiene permiso de ejecucion (como KDE) */
static bool desktop_entry(Item *t, const char *path, struct stat *st) {
  FILE *f = fopen(path, "re");
  if (!f) return false;
  char line[1024], *name = NULL, *lname = NULL, *lname2 = NULL;
  bool in = false, link = false;
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    if (line[0] == '[') { if (in) break; in = !strcmp(line, "[Desktop Entry]"); continue; }
    char *eq = in ? strchr(line, '=') : NULL;
    if (!eq) continue;
    *eq = 0;
    char *k = line, *v = eq + 1, lk[48];
    while (*v == ' ') v++;
    for (char *s = eq - 1; s >= k && *s == ' '; s--) *s = 0;
    if (!strcmp(k, "Name")) { free(name); name = strdup(v); }
    else if (*D.lang && (snprintf(lk, sizeof lk, "Name[%s]", D.lang), !strcmp(k, lk))) { free(lname); lname = strdup(v); }
    else if (*D.lang2 && (snprintf(lk, sizeof lk, "Name[%s]", D.lang2), !strcmp(k, lk))) { free(lname2); lname2 = strdup(v); }
    else if (!strcmp(k, "Icon")) { free(t->icon); t->icon = strdup(v); }
    else if (!strcmp(k, "Exec")) { free(t->exec); t->exec = strdup(v); }
    else if (!strcmp(k, "URL")) { free(t->url); t->url = strdup(v); }
    else if (!strcmp(k, "Type")) link = !strcmp(v, "Link");
    else if (!strcmp(k, "Terminal")) t->term = !strcmp(v, "true");
  }
  fclose(f);
  char *nm = lname ? lname : lname2 ? lname2 : name;
  if (nm) t->label = strdup(nm);
  free(name); free(lname); free(lname2);
  if (!link) { free(t->url); t->url = NULL; }
  t->app = (t->exec || t->url) && (st->st_mode & S_IXUSR);
  if (!t->icon) t->icon = strdup(link ? "text-html" : "application-x-executable");
  t->icon2 = strdup("application-x-executable");
  return t->label != NULL;
}
static void item_fill(Item *t) {
  free(t->label); free(t->icon); free(t->icon2); free(t->exec); free(t->url);
  t->label = t->icon = t->icon2 = t->exec = t->url = NULL;
  t->dir = t->app = t->term = false;
  if (!t->file) {
    t->label = strdup("Recycle Bin");
    t->icon = strdup(D.trash_full ? "user-trash-full" : "user-trash");
    t->icon2 = strdup("user-trash");
    return;
  }
  char *p = item_path(t);
  struct stat st;
  if (stat(p, &st) < 0) memset(&st, 0, sizeof st);
  size_t n = strlen(t->file);
  if (S_ISDIR(st.st_mode)) { t->dir = true; t->icon = strdup("folder"); }
  else if (n > 8 && !strcmp(t->file + n - 8, ".desktop") && desktop_entry(t, p, &st)) {}
  else {
    free(t->icon); free(t->icon2); free(t->exec); free(t->url);
    t->icon = t->icon2 = t->exec = t->url = NULL;
    t->app = false;
    file_icon(t, p, &st);
  }
  if (!t->label) t->label = strdup(t->file);
  free(p);
}

/* ---------- dibujo ---------- */
static void item_paint(Surf *f, Ctx *c) {
  Item *t = (Item *)f;
  char *ln[2] = {0};
  int n = text_wrap(c, F_NORMAL, t->label, CW - 6, ln, 2), lh = font_line(c, F_NORMAL);
  if ((t->sel || t->hover) && t != R.it) { /* Windows 10: azul translucido seleccionado, blanco tenue al pasar */
    uint32_t bg = t->sel ? 0x66000000 | (S.accent & 0xffffff) : 0x26ffffff, bd = t->sel ? 0xb4000000 | (S.accent_hi & 0xffffff) : 0x40ffffff;
    int h = MIN(CH - 2, 5 + ICON + 4 + n * lh + 3);
    fill(c, 1, 1, CW - 2, h, bg);
    fill(c, 1, 1, CW - 2, 1, bd); fill(c, 1, h, CW - 2, 1, bd);
    fill(c, 1, 1, 1, h, bd); fill(c, CW - 2, 1, 1, h, bd);
  }
  pixman_image_t *img = icon_get(t->icon, ICON * c->s, NULL);
  if (!img && t->icon2) img = icon_get(t->icon2, ICON * c->s, NULL);
  if (!img) img = icon_get(t->dir ? "folder" : "text-x-generic", ICON * c->s, NULL);
  if (img) icon_draw(c, img, (CW - ICON) / 2, 5, ICON);
  int y = 5 + ICON + 3;
  for (int i = 0; i < n; i++) {
    int w = MIN(text_width(c, F_NORMAL, ln[i]), CW - 6), x = (CW - w) / 2;
    text_draw(c, F_NORMAL, x + 1, y + 1, lh, CW - 6, 0xb4000000, ln[i]); /* sombra, como Windows */
    text_draw(c, F_NORMAL, x, y, lh, CW - 6, C_WHITE, ln[i]);
    y += lh;
    free(ln[i]);
  }
}

/* ---------- lugar en la cuadricula ---------- */
static Output *pick_output(void) {
  Output *o;
  wl_list_for_each(o, &G.outputs, link) if (o->wall.configured && o->wall.w) return o;
  return NULL;
}
static Item *item_at(int c, int r, Item *skip) {
  for (int i = 0; i < D.n; i++) if (D.it[i] != skip && D.it[i]->col == c && D.it[i]->row == r) return D.it[i];
  return NULL;
}
static void item_hide(Item *t) {
  if (t == R.it) R.it = NULL;
  if (t == D.drag) D.drag = NULL;
  if (t == D.last) D.last = NULL;
  if (t->surf.s) surf_destroy(&t->surf);
}
static void item_closed(Surf *f) { surf_destroy(f); }
static void item_press(Surf *f, int x, int y, uint32_t b, uint32_t serial);
static void item_release(Surf *f, int x, int y, uint32_t b);
static void item_motion(Surf *f, int x, int y);
static void item_leave(Surf *f);
static void place(Item *t, int x, int y) {
  if (x == t->x && y == t->y) return;
  t->x = x; t->y = y;
  zwlr_layer_surface_v1_set_margin(t->surf.ls, y, 0, 0, x);
  wl_surface_commit(t->surf.s);
}
static void item_show(Item *t) {
  if (!t->surf.s) {
    surf_init(&t->surf);
    t->surf.paint = item_paint;
    t->surf.press = item_press;
    t->surf.release = item_release;
    t->surf.motion = item_motion;
    t->surf.leave = item_leave;
    t->surf.closed = item_closed;
    surf_layer(&t->surf, D.out, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, CW, CH, 0, "desktop");
    if (zwlr_layer_shell_v1_get_version(G.layer) >= 4) /* Supr, F2, Enter tras un clic */
      zwlr_layer_surface_v1_set_keyboard_interactivity(t->surf.ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
    t->x = t->y = -1;
  }
  place(t, GX + t->col * CW, GY + t->row * CH);
  surf_dirty(&t->surf);
}
static void band_end(void);
static void wall_input(Output *o, bool on);
static void layout(void) {
  Output *o = S.desk_icons ? pick_output() : NULL;
  if (!o || o != D.out) {
    for (int i = 0; i < D.n; i++) item_hide(D.it[i]);
    band_end();
    wall_input(D.out, false);
    wall_input(o, true);
  }
  D.out = o;
  if (!o) return;
  D.cols = MAX(1, (o->wall.w - GX) / CW);
  D.rows = MAX(1, (o->wall.h - BAR_H - GY) / CH);
  bool changed = false;
  for (int i = 0; i < D.n; i++) { /* su lugar guardado si cabe; los prestados vuelven a intentarlo */
    Item *t = D.it[i];
    int c, r;
    bool saved = db_get(t->file ? t->file : "::trash", &c, &r);
    if (t->col < 0 || t->tmp) { if (saved) { t->col = c; t->row = r; t->tmp = false; } else t->col = -1; }
    if (t->col >= D.cols || t->row >= D.rows || t->row < 0) { t->col = -1; t->tmp = saved; }
    for (int j = 0; j < i && t->col >= 0; j++) if (D.it[j]->col == t->col && D.it[j]->row == t->row) t->col = -1; /* dos en la misma celda */
  }
  for (int i = 0; i < D.n; i++) { /* lo nuevo (y lo que no cabe): primer hueco libre, por columnas como Windows */
    Item *t = D.it[i];
    if (t->col >= 0) continue;
    for (int c = 0; c < D.cols && t->col < 0; c++)
      for (int r = 0; r < D.rows && t->col < 0; r++)
        if (!item_at(c, r, t)) { t->col = c; t->row = r; changed |= !t->tmp; }
  }
  for (int i = 0; i < D.n; i++) if (D.it[i]->col >= 0) item_show(D.it[i]); else item_hide(D.it[i]);
  if (changed) db_save();
}

/* ---------- leer la carpeta ---------- */
static int cmp_item(const void *a, const void *b) {
  const Item *x = *(Item *const *)a, *y = *(Item *const *)b;
  if (!x->file != !y->file) return x->file ? 1 : -1; /* la Papelera primero */
  if (x->dir != y->dir) return x->dir ? -1 : 1;
  return strcasecmp(x->label, y->label);
}
static Item *find(const char *file) {
  for (int i = 0; i < D.n; i++)
    if (file ? D.it[i]->file && !strcmp(D.it[i]->file, file) : !D.it[i]->file) return D.it[i];
  return NULL;
}
static Item *keep(const char *file) {
  Item *t = find(file);
  if (!t) {
    t = calloc(1, sizeof *t);
    t->file = file ? strdup(file) : NULL;
    t->col = -1;
    D.it = realloc(D.it, (D.n + 1) * sizeof *D.it);
    D.it[D.n++] = t;
  }
  t->keep = true;
  return t;
}
static void item_free(Item *t) {
  item_hide(t);
  free(t->file); free(t->label); free(t->icon); free(t->icon2); free(t->exec); free(t->url);
  free(t);
}
static void trash_check(void) {
  DIR *d = opendir(D.trash);
  struct dirent *e;
  bool full = false;
  while (d && !full && (e = readdir(d))) full = strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
  if (d) closedir(d);
  D.trash_full = full;
}
static void rescan(void) {
  D.scanned = true;
  for (int i = 0; i < D.n; i++) D.it[i]->keep = false;
  if (S.desk_icons) {
    globs = read_file("/usr/share/mime/globs2", NULL);
    generic = read_file("/usr/share/mime/generic-icons", NULL);
    if (S.desk_trash) { trash_check(); item_fill(keep(NULL)); }
    DIR *d = opendir(D.dir);
    struct dirent *e;
    while (d && (e = readdir(d))) if (e->d_name[0] != '.') item_fill(keep(e->d_name));
    if (d) closedir(d);
    free(globs); free(generic);
    globs = generic = NULL;
  }
  int n = 0;
  for (int i = 0; i < D.n; i++) if (D.it[i]->keep) D.it[n++] = D.it[i]; else item_free(D.it[i]);
  D.n = n;
  if (n) qsort(D.it, n, sizeof *D.it, cmp_item);
  layout();
  for (int i = 0; i < D.n; i++) if (D.it[i]->surf.s) surf_dirty(&D.it[i]->surf);
  malloc_trim(0);
}
static int rescan_fire(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  D.timer = NULL;
  rescan();
  return 0;
}
static int on_dir(sd_event_source *s, const struct inotify_event *e, void *u) {
  if (!D.timer) D.timer = timer_after(150, rescan_fire, NULL); /* juntar varios cambios seguidos */
  return 0;
}

/* ---------- abrir, borrar, mover ---------- */
static void run_files(const char *arg) {
  char *f = path_join(G.cfg, "files");
  const char *v[] = {f, arg, NULL};
  spawn(v, -1);
  free(f);
}
static void item_open(Item *t) {
  if (!t->file) { run_files("trash:///"); return; }
  char *p = item_path(t);
  if (t->dir) run_files(p);
  else if (t->app && t->url) { const char *v[] = {"xdg-open", t->url, NULL}; spawn(v, -1); }
  else if (t->app) {
    char *cmd = malloc(strlen(t->exec) + 16), *d = cmd;
    if (t->term) d += sprintf(d, "foot -e ");
    for (const char *o = t->exec; *o; o++) { /* quitar %f %u %k ... */
      if (*o == '%' && o[1]) { if (o[1] == '%') *d++ = '%'; o++; continue; }
      *d++ = *o;
    }
    *d = 0;
    spawn_sh(cmd);
    free(cmd);
  } else { const char *v[] = {"xdg-open", p, NULL}; spawn(v, -1); }
  free(p);
}
static void trash_selected(void) {
  const char **v = calloc(D.n + 4, sizeof *v);
  char **paths = calloc(D.n + 1, sizeof *paths);
  int n = 0, k = 0;
  v[n++] = "gio"; v[n++] = "trash"; v[n++] = "--";
  for (int i = 0; i < D.n; i++) if (D.it[i]->sel && D.it[i]->file) v[n++] = paths[k++] = item_path(D.it[i]);
  if (k) spawn(v, -1);
  for (int i = 0; i < k; i++) free(paths[i]);
  free(paths); free(v);
}
static void select_only(Item *t) {
  for (int i = 0; i < D.n; i++) {
    Item *x = D.it[i];
    if (x->sel != (x == t)) { x->sel = x == t; if (x->surf.s) surf_dirty(&x->surf); }
  }
}
/* soltar lo arrastrado (el icono y los demas seleccionados): cada uno a la celda libre mas cercana;
 * sobre una carpeta se meten, sobre la Papelera se borran */
static void nearest_free(Item *t, int c, int r) {
  if (!item_at(c, r, t)) { t->col = c; t->row = r; return; }
  int best = -1;
  for (int cc = 0; cc < D.cols; cc++)
    for (int rr = 0; rr < D.rows; rr++) {
      int dist = (cc - c) * (cc - c) * 4 + (rr - r) * (rr - r) * 3;
      if (!item_at(cc, rr, t) && (best < 0 || dist < best)) { best = dist; t->col = cc; t->row = rr; }
    }
}
static void cell_of(Item *t, int *c, int *r) {
  *c = CLAMP((t->x - GX + CW / 2) / CW, 0, D.cols - 1);
  *r = CLAMP((t->y - GY + CH / 2) / CH, 0, D.rows - 1);
}
static void drop(Item *t) {
  int c, r;
  cell_of(t, &c, &r);
  Item *on = item_at(c, r, t);
  if (on && on->mv) on = NULL;
  if (on && (!on->file || on->dir)) {
    if (!on->file) { for (int i = 0; i < D.n; i++) D.it[i]->sel = D.it[i]->mv; trash_selected(); }
    else
      for (int i = 0; i < D.n; i++) {
        Item *x = D.it[i];
        if (!x->mv || !x->file) continue;
        char *src = item_path(x), *dd = item_path(on), *dst = path_join(dd, x->file);
        if (!access(dst, F_OK) || rename(src, dst) < 0) notify_local("dialog-error", "Couldn't move", x->label);
        free(src); free(dd); free(dst);
      }
    for (int i = 0; i < D.n; i++) if (D.it[i]->mv) { D.it[i]->mv = false; item_show(D.it[i]); } /* vuelven hasta que la carpeta avise */
    return;
  }
  int sc[D.n], sr[D.n];
  for (int i = 0; i < D.n; i++) { sc[i] = D.it[i]->col; sr[i] = D.it[i]->row; if (D.it[i]->mv) D.it[i]->col = -1; }
  nearest_free(t, c, r); /* el que se arrastro manda; los demas guardan su distancia */
  for (int i = 0; i < D.n; i++) {
    Item *x = D.it[i];
    if (!x->mv || x == t) continue;
    int xc, xr;
    cell_of(x, &xc, &xr);
    nearest_free(x, xc, xr);
    if (x->col < 0) { x->col = sc[i]; x->row = sr[i]; } /* sin lugar: se queda donde estaba */
  }
  for (int i = 0; i < D.n; i++) if (D.it[i]->mv) { D.it[i]->mv = false; D.it[i]->tmp = false; item_show(D.it[i]); }
  db_save();
}

/* ---------- cambiar nombre (como Windows: el nombre sin la extension ya seleccionado) ---------- */
static void rename_end(void);
static void box_paint(Surf *f, Ctx *c) {
  fill(c, 0, 0, f->w, f->h, 0xff7a7a7a);
  fill(c, 1, 1, f->w - 2, f->h - 2, C_WHITE);
  int a = MIN(R.a, R.b), b = MAX(R.a, R.b), lh = f->h - 2;
  char tmp[256];
  #define W(n) (snprintf(tmp, sizeof tmp, "%.*s", (int)(n), R.s), text_width(c, F_NORMAL, tmp))
  int cx = W(R.cur), off = MAX(0, cx - (f->w - 10)), x = 4 - off;
  int xa = x + W(a), xb = x + W(b);
  if (a != b) fill(c, xa, 2, xb - xa, lh - 2, C_ACCENT);
  snprintf(tmp, sizeof tmp, "%.*s", a, R.s);
  text_draw(c, F_NORMAL, x, 1, lh, 0, 0xff000000, tmp);
  snprintf(tmp, sizeof tmp, "%.*s", b - a, R.s + a);
  text_draw(c, F_NORMAL, xa, 1, lh, 0, a != b ? C_WHITE : 0xff000000, tmp);
  text_draw(c, F_NORMAL, xb, 1, lh, 0, 0xff000000, R.s + b);
  if (a == b) fill(c, x + cx, 3, 1, lh - 4, 0xff000000);
  #undef W
}
static struct wl_buffer *clear_buf(void) { /* 1x1 transparente estirado: atrapa clics fuera sin gastar memoria */
  int fd = memfd_create("desk", MFD_CLOEXEC);
  if (fd < 0 || ftruncate(fd, 4) < 0) { if (fd >= 0) close(fd); return NULL; }
  struct wl_shm_pool *p = wl_shm_create_pool(G.shm, fd, 4);
  struct wl_buffer *b = wl_shm_pool_create_buffer(p, 0, 1, 1, 4, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(p);
  close(fd);
  return b;
}
static struct wl_buffer *clear;
static void catcher_conf(Surf *f) {
  if (!R.vp || !(clear || (clear = clear_buf()))) return;
  wp_viewport_set_destination(R.vp, f->w, f->h);
  wl_surface_attach(f->s, clear, 0, 0);
  wl_surface_damage_buffer(f->s, 0, 0, 1, 1);
  wl_surface_commit(f->s);
}
static void rename_commit(void);
static void catcher_press(Surf *f, int x, int y, uint32_t b, uint32_t serial) { rename_commit(); }
static void rename_start(Item *t) {
  if (!t || !t->file || !t->surf.s || R.it) return;
  R.it = t;
  snprintf(R.s, sizeof R.s, "%s", t->app ? t->label : t->file);
  char *dot = strrchr(R.s, '.');
  R.a = 0;
  R.b = R.cur = !t->dir && !t->app && dot && dot > R.s ? (int)(dot - R.s) : (int)strlen(R.s);
  Ctx tc = {NULL, t->surf.scale};
  int w = 150, h = font_line(&tc, F_NORMAL) + 6;
  surf_init(&R.box);
  R.box.paint = box_paint;
  surf_layer(&R.box, D.out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, w, h, 0, "desktop-rename");
  zwlr_layer_surface_v1_set_margin(R.box.ls, t->y + 5 + ICON + 2, 0, 0, MAX(0, t->x + CW / 2 - w / 2));
  zwlr_layer_surface_v1_set_keyboard_interactivity(R.box.ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
  wl_surface_commit(R.box.s);
  surf_init(&R.catcher); /* un clic fuera termina, como en Windows */
  R.catcher.on_configure = catcher_conf;
  R.catcher.press = catcher_press;
  surf_layer(&R.catcher, D.out, ZWLR_LAYER_SHELL_V1_LAYER_TOP, 15, 0, 0, -1, "desktop-rename");
  if (G.vp) R.vp = wp_viewporter_get_viewport(G.vp, R.catcher.s);
  kb_acquire();
  surf_dirty(&t->surf);
}
static void rename_end(void) {
  Item *t = R.it;
  R.it = NULL;
  if (R.vp) { wp_viewport_destroy(R.vp); R.vp = NULL; }
  if (R.catcher.s) surf_destroy(&R.catcher);
  if (R.box.s) surf_destroy(&R.box);
  if (t && t->surf.s) surf_dirty(&t->surf);
  kb_release();
}
/* acceso directo: se cambia el Name= de adentro (y se quitan las traducciones) */
static bool rename_entry(const char *path, const char *name) {
  char *s = read_file(path, NULL);
  struct stat st;
  if (!s || stat(path, &st) < 0) { free(s); return false; }
  char *tmp = malloc(strlen(path) + 8);
  sprintf(tmp, "%s.tmp~", path);
  FILE *f = fopen(tmp, "we");
  bool in = false, ok = f != NULL;
  for (char *p = s; f && *p;) {
    char *e = p + strcspn(p, "\n");
    int len = e - p;
    if (*p == '[') in = !strncmp(p, "[Desktop Entry]", 15);
    if (in && !strncmp(p, "Name=", 5)) fprintf(f, "Name=%s\n", name);
    else if (!(in && !strncmp(p, "Name[", 5))) fprintf(f, "%.*s\n", len, p);
    p = *e ? e + 1 : e;
  }
  if (f) { ok = !fclose(f) && ok; chmod(tmp, st.st_mode & 07777); }
  ok = ok && !rename(tmp, path);
  if (!ok) unlink(tmp);
  free(tmp); free(s);
  return ok;
}
static void rename_commit(void) {
  Item *t = R.it;
  if (!t) return;
  char nm[256];
  snprintf(nm, sizeof nm, "%s", R.s);
  for (int n = strlen(nm); n && (nm[n - 1] == ' ' || nm[n - 1] == '.'); n--) nm[n - 1] = 0; /* como Windows */
  char *start = nm;
  while (*start == ' ') start++;
  if (*start && strcmp(start, t->app ? t->label : t->file)) {
    char *p = item_path(t);
    if (t->app) { if (!rename_entry(p, start)) notify_local("dialog-error", "Couldn't rename", t->label); }
    else if (strchr(start, '/')) notify_local("dialog-error", "Couldn't rename", "A name can't contain /");
    else {
      char *np = path_join(D.dir, start);
      if (!access(np, F_OK)) notify_local("dialog-error", "Couldn't rename", "There's already a file with that name");
      else if (rename(p, np) < 0) notify_local("dialog-error", "Couldn't rename", t->label);
      else { free(t->file); t->file = strdup(start); free(t->label); t->label = strdup(start); t->tmp = false; db_save(); } /* conserva su lugar */
      free(np);
    }
    free(p);
  }
  rename_end();
}
static int u8_prev(int i) { while (i > 0 && (R.s[--i] & 0xc0) == 0x80); return i; }
static int u8_next(int i) { int n = strlen(R.s); if (i < n) i++; while (i < n && (R.s[i] & 0xc0) == 0x80) i++; return i; }
static void cut_sel(void) {
  int a = MIN(R.a, R.b), b = MAX(R.a, R.b);
  memmove(R.s + a, R.s + b, strlen(R.s + b) + 1);
  R.cur = R.a = R.b = a;
}
static void rename_key(uint32_t sym, const char *u) {
  int n = strlen(R.s);
  bool sel = R.a != R.b;
  if (sym == XKB_KEY_Escape) { rename_end(); return; }
  if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { rename_commit(); return; }
  if (sym == XKB_KEY_BackSpace || sym == XKB_KEY_Delete) {
    if (!sel) { R.a = R.cur; R.b = sym == XKB_KEY_BackSpace ? u8_prev(R.cur) : u8_next(R.cur); }
    cut_sel();
  } else if (sym == XKB_KEY_Left) R.cur = sel ? MIN(R.a, R.b) : u8_prev(R.cur), R.a = R.b = R.cur;
  else if (sym == XKB_KEY_Right) R.cur = sel ? MAX(R.a, R.b) : u8_next(R.cur), R.a = R.b = R.cur;
  else if (sym == XKB_KEY_Home) R.cur = R.a = R.b = 0;
  else if (sym == XKB_KEY_End) R.cur = R.a = R.b = n;
  else if (kb_ctrl() && (sym == XKB_KEY_a || sym == XKB_KEY_A)) { R.a = 0; R.b = R.cur = n; }
  else if ((unsigned char)u[0] >= 0x20 && u[0] != 0x7f && !kb_ctrl()) {
    if (sel) cut_sel();
    size_t l = strlen(u);
    if (strlen(R.s) + l >= sizeof R.s) return;
    memmove(R.s + R.cur + l, R.s + R.cur, strlen(R.s + R.cur) + 1);
    memcpy(R.s + R.cur, u, l);
    R.cur += l;
    R.a = R.b = R.cur;
  } else return;
  surf_dirty(&R.box);
}

/* ---------- raton ---------- */
enum { DM_OPEN = 1, DM_DELETE, DM_RENAME, DM_EMPTY };
static void menu_pick(int id, void *data) {
  Item *t = data;
  bool alive = false;
  for (int i = 0; i < D.n; i++) alive |= D.it[i] == t;
  if (!alive) return;
  if (id == DM_OPEN) { for (int i = 0; i < D.n; i++) if (D.it[i]->sel) item_open(D.it[i]); }
  else if (id == DM_DELETE) trash_selected();
  else if (id == DM_RENAME) rename_start(t);
  else if (id == DM_EMPTY) { const char *v[] = {"gio", "trash", "--empty", NULL}; spawn(v, -1); }
}
static void item_menu(Item *t, int x, int y) {
  MItem *m = calloc(4, sizeof *m);
  int n = 0;
  m[n++] = (MItem){strdup("Open"), DM_OPEN, true};
  m[n++] = (MItem){strdup(""), 0, false, true};
  if (!t->file) m[n++] = (MItem){strdup("Empty Recycle Bin"), DM_EMPTY, D.trash_full};
  else {
    m[n++] = (MItem){strdup("Delete"), DM_DELETE, true};
    m[n++] = (MItem){strdup("Rename"), DM_RENAME, true};
  }
  menu_show_at(&t->surf, x, y, m, n, menu_pick, t, NULL);
}
static void item_press(Surf *f, int x, int y, uint32_t b, uint32_t serial) {
  Item *t = (Item *)f;
  if (pane_open() || launcher_open()) { panel("close"); return; } /* Wi-Fi, volumen, Inicio...: se cierran como en Windows */
  if (menu_is_open() && b != BTN_RIGHT) { menu_close(); return; }
  if (R.it) { rename_commit(); return; }
  kb_acquire();
  if (b == BTN_RIGHT) {
    if (!t->sel) select_only(t);
    item_menu(t, x, y);
    return;
  }
  if (b != BTN_LEFT) return;
  if (kb_ctrl()) { t->sel = !t->sel; surf_dirty(f); return; }
  uint64_t now = now_ms();
  if (D.last == t && now - D.last_ms < 450) { D.last = NULL; select_only(t); item_open(t); return; }
  D.last = t; D.last_ms = now;
  if (!t->sel) select_only(t);
  D.drag = t; D.ox = x; D.oy = y; D.gx0 = t->x + x; D.gy0 = t->y + y; D.moving = false;
}
static void item_motion(Surf *f, int x, int y) {
  Item *t = (Item *)f;
  if (!t->hover) { t->hover = true; surf_dirty(f); }
  if (D.drag != t) return;
  int gx = t->x + x, gy = t->y + y;
  if (!D.moving && abs(gx - D.gx0) + abs(gy - D.gy0) > 5) {
    D.moving = true;
    for (int i = 0; i < D.n; i++) { /* se arrastran todos los seleccionados juntos */
      Item *o = D.it[i];
      o->mv = o->surf.s && (o == t || (t->sel && o->sel));
      o->sx = o->x; o->sy = o->y;
    }
  }
  if (D.moving)
    for (int i = 0; i < D.n; i++) if (D.it[i]->mv) place(D.it[i], D.it[i]->sx + gx - D.gx0, D.it[i]->sy + gy - D.gy0);
}
static void item_release(Surf *f, int x, int y, uint32_t b) {
  Item *t = (Item *)f;
  if (D.drag != t || b != BTN_LEFT) return;
  D.drag = NULL;
  if (D.moving) { D.moving = false; D.last = NULL; drop(t); }
  else if (!kb_ctrl()) select_only(t);
}
static void item_leave(Surf *f) {
  Item *t = (Item *)f;
  if (t->hover) { t->hover = false; surf_dirty(f); }
}

/* ---------- escritorio vacio: encerrar con el raton para seleccionar, menu del clic derecho ---------- */
static struct { bool on, shown, ctrl; int x0, y0, x1, y1; Surf s; } B;
static void band_paint(Surf *f, Ctx *c) { /* Windows 10: rectangulo del color de acento, translucido */
  fill(c, 0, 0, f->w, f->h, 0x4d000000 | (S.accent & 0xffffff));
  uint32_t bd = 0xff000000 | (S.accent_hi & 0xffffff);
  fill(c, 0, 0, f->w, 1, bd); fill(c, 0, f->h - 1, f->w, 1, bd);
  fill(c, 0, 0, 1, f->h, bd); fill(c, f->w - 1, 0, 1, f->h, bd);
}
static int top_off(void) { return S.bar_top ? BAR_H : 0; } /* el fondo cubre la barra; los iconos no */
static void band_update(void) {
  int x = MIN(B.x0, B.x1), y = MIN(B.y0, B.y1), w = MAX(1, abs(B.x1 - B.x0)), h = MAX(1, abs(B.y1 - B.y0));
  if (!B.shown) {
    B.shown = true;
    surf_init(&B.s);
    B.s.paint = band_paint;
    surf_layer(&B.s, D.out, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, w, h, 0, "desktop-select");
    struct wl_region *none = wl_compositor_create_region(G.comp);
    wl_surface_set_input_region(B.s.s, none); /* los eventos siguen yendo al fondo */
    wl_region_destroy(none);
  }
  zwlr_layer_surface_v1_set_margin(B.s.ls, y, 0, 0, x);
  if (w != B.s.w || h != B.s.h) surf_resize(&B.s, w, h);
  else wl_surface_commit(B.s.s);
  surf_dirty(&B.s);
  for (int i = 0; i < D.n; i++) { /* lo que toca el rectangulo queda seleccionado */
    Item *t = D.it[i];
    if (!t->surf.s) continue;
    bool hit = t->x < x + w && t->x + CW > x && t->y < y + h && t->y + CH - 8 > y;
    bool sel = hit || (B.ctrl && t->was);
    if (sel != t->sel) { t->sel = sel; surf_dirty(&t->surf); }
  }
}
static void band_end(void) {
  B.on = false;
  if (B.shown) { B.shown = false; surf_destroy(&B.s); }
}
/* clic derecho en el escritorio: el menu de labwc (menu.xml), dibujado aqui porque el escritorio ahora recibe los clics */
typedef struct { char **cmd; int n; } DMenu;
static char *xml_attr(const char *tag, const char *end, const char *name) {
  char pat[32];
  snprintf(pat, sizeof pat, "%s=\"", name);
  const char *p = strstr(tag, pat);
  if (!p || p > end) return NULL;
  p += strlen(pat);
  const char *q = strchr(p, '"');
  if (!q || q > end) return NULL;
  char *out = malloc(q - p + 1), *o = out;
  while (p < q) { /* entidades XML */
    static const char *const ent[][2] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
    int k = 0;
    for (; k < 5; k++) if (!strncmp(p, ent[k][0], strlen(ent[k][0]))) { *o++ = ent[k][1][0]; p += strlen(ent[k][0]); break; }
    if (k == 5) *o++ = *p++;
  }
  *o = 0;
  return out;
}
static void dmenu_free(void *d) {
  DMenu *m = d;
  for (int i = 0; i < m->n; i++) free(m->cmd[i]);
  free(m->cmd); free(m);
}
static void dmenu_pick(int id, void *d) {
  DMenu *m = d;
  if (id > 0 && id <= m->n && m->cmd[id - 1]) spawn_sh(m->cmd[id - 1]);
}
static void desk_menu(int x, int y) {
  char *p = path_join(G.cfg, "menu.xml"), *xml = read_file(p, NULL);
  free(p);
  char *r = xml ? strstr(xml, "id=\"root-menu\"") : NULL;
  if (!r) { free(xml); return; }
  r = strchr(r, '>');
  MItem *it = NULL;
  int n = 0, depth = 0;
  DMenu *m = calloc(1, sizeof *m);
  char *label = NULL;
  for (char *t = r ? strchr(r + 1, '<') : NULL; t && depth >= 0; t = strchr(t + 1, '<')) {
    char *e = strchr(t, '>');
    if (!e) break;
    bool self = e[-1] == '/';
    it = realloc(it, (n + 1) * sizeof *it);
    if (!strncmp(t, "</menu", 6)) depth--;
    else if (!strncmp(t, "<menu", 5) && !self) {
      char *l = xml_attr(t, e, "label");
      it[n++] = (MItem){l ? l : strdup(""), 0, true, .indent = depth, .submenu = true};
      depth++;
    } else if (!strncmp(t, "<separator", 10)) it[n++] = (MItem){strdup(""), 0, false, true};
    else if (!strncmp(t, "<item", 5)) { free(label); label = xml_attr(t, e, "label"); }
    else if (!strncmp(t, "<action", 7) && label) {
      char *nm = xml_attr(t, e, "name"), *cmd = nm && !strcmp(nm, "Execute") ? xml_attr(t, e, "command") : NULL;
      free(nm);
      if (cmd) {
        m->cmd = realloc(m->cmd, (m->n + 1) * sizeof *m->cmd);
        m->cmd[m->n++] = cmd;
        it[n++] = (MItem){label, m->n, true, false, false, false, false, depth};
        label = NULL;
      }
    }
  }
  free(label); free(xml);
  if (!n) { free(it); dmenu_free(m); return; }
  menu_show_at(&D.out->wall, x, y, it, n, dmenu_pick, m, dmenu_free);
}
static void wall_press(Surf *f, int x, int y, uint32_t b, uint32_t serial) {
  /* menus, paneles (Wi-Fi, Bluetooth, volumen, bateria...) e Inicio son de este mismo programa: labwc no los cierra solo */
  if (menu_is_open() || pane_open() || launcher_open()) { panel("close"); return; }
  if (R.it) { rename_commit(); return; }
  kb_acquire(); /* el escritorio queda activo: Ctrl+A, Supr, flechas... */
  if (b == BTN_RIGHT) { select_only(NULL); desk_menu(x, y); return; }
  if (b != BTN_LEFT) return;
  B.ctrl = kb_ctrl();
  if (!B.ctrl) select_only(NULL);
  for (int i = 0; i < D.n; i++) D.it[i]->was = D.it[i]->sel;
  B.on = true; B.shown = false;
  B.x0 = B.x1 = x; B.y0 = B.y1 = y - top_off();
}
static void wall_motion(Surf *f, int x, int y) {
  if (!B.on) return;
  B.x1 = x; B.y1 = y - top_off();
  if (B.shown || abs(B.x1 - B.x0) + abs(B.y1 - B.y0) > 4) band_update();
}
static void wall_release(Surf *f, int x, int y, uint32_t b) { if (b == BTN_LEFT) band_end(); }
/* el fondo de la pantalla con iconos recibe los clics; en las demas siguen llegando a labwc */
static void wall_input(Output *o, bool on) {
  if (!o || !o->wall.s) return;
  Surf *w = &o->wall;
  w->press = on ? wall_press : NULL;
  w->motion = on ? wall_motion : NULL;
  w->release = on ? wall_release : NULL;
  struct wl_region *none = on ? NULL : wl_compositor_create_region(G.comp);
  wl_surface_set_input_region(w->s, none);
  if (none) wl_region_destroy(none);
  if (zwlr_layer_shell_v1_get_version(G.layer) >= 4)
    zwlr_layer_surface_v1_set_keyboard_interactivity(w->ls, on ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
                                                               : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
  wl_surface_commit(w->s);
}

/* ---------- teclado ---------- */
static bool is_item(Surf *f) {
  if (D.out && f == &D.out->wall) return true; /* clic en el escritorio vacio */
  for (int i = 0; i < D.n; i++) if (&D.it[i]->surf == f) return true;
  return false;
}
static int leave_fire(sd_event_source *src, uint64_t t, void *u) {
  sd_event_source_unref(src);
  D.leave_t = NULL;
  if (D.kfocus || menu_is_open() || R.it || D.drag) return 0; /* sigue en el escritorio, o el menu/cuadro de nombre lo tiene */
  select_only(NULL); /* clic en otra ventana: como Windows, nada seleccionado */
  kb_release();
  return 0;
}
void desk_kfocus(struct wl_surface *s, bool in) {
  Surf *f = s ? wl_surface_get_user_data(s) : NULL;
  if (!f || !is_item(f)) return;
  if (in) { D.kfocus = true; return; }
  D.kfocus = false;
  /* Al pasar del escritorio a un icono (o de icono a icono) labwc quita el teclado y lo vuelve a dar:
   * esperar un momento antes de deseleccionar, si no se pierde la seleccion de varios al arrastrarlos */
  if (!D.leave_t) D.leave_t = timer_after(80, leave_fire, NULL);
}
bool desk_wants_kb(void) { return D.kfocus || R.it; }
static void move_sel(int dc, int dr) {
  Item *cur = NULL, *best = NULL;
  for (int i = 0; i < D.n && !cur; i++) if (D.it[i]->sel) cur = D.it[i];
  if (!cur) { if (D.n) select_only(D.it[0]); return; }
  int bd = 1 << 30;
  for (int i = 0; i < D.n; i++) {
    Item *x = D.it[i];
    int c = x->col - cur->col, r = x->row - cur->row;
    if (x == cur || x->col < 0 || (dc && (c * dc <= 0)) || (dr && (r * dr <= 0))) continue;
    int d = dc ? abs(c) * 8 + abs(r) * 20 : abs(r) * 8 + abs(c) * 20;
    if (d < bd) { bd = d; best = x; }
  }
  if (best) select_only(best);
}
bool desk_key(uint32_t sym, const char *u) {
  if (R.it) { rename_key(sym, u); return true; }
  if (!D.kfocus) return false;
  if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { for (int i = 0; i < D.n; i++) if (D.it[i]->sel) item_open(D.it[i]); }
  else if (sym == XKB_KEY_Delete) trash_selected();
  else if (sym == XKB_KEY_F2) { for (int i = 0; i < D.n; i++) if (D.it[i]->sel) { rename_start(D.it[i]); break; } }
  else if (sym == XKB_KEY_Escape) select_only(NULL);
  else if (kb_ctrl() && (sym == XKB_KEY_a || sym == XKB_KEY_A)) for (int i = 0; i < D.n; i++) { D.it[i]->sel = true; if (D.it[i]->surf.s) surf_dirty(&D.it[i]->surf); }
  else if (sym == XKB_KEY_Left) move_sel(-1, 0);
  else if (sym == XKB_KEY_Right) move_sel(1, 0);
  else if (sym == XKB_KEY_Up) move_sel(0, -1);
  else if (sym == XKB_KEY_Down) move_sel(0, 1);
  return true;
}

/* ---------- desde fuera ---------- */
/* menu del escritorio de labwc: "panel desk new-folder" / "panel desk new-text" */
/* Ordenar por (clic derecho > Sort by): se reacomodan por columnas desde la esquina, la Papelera primero */
static int sort_by;
static const char *item_ext(const Item *t) {
  const char *d = t->file ? strrchr(t->file, '.') : NULL;
  return d && d != t->file ? d + 1 : "";
}
static int cmp_sort(const void *a, const void *b) {
  Item *x = *(Item *const *)a, *y = *(Item *const *)b;
  if (!x->file != !y->file) return x->file ? 1 : -1;
  if (x->dir != y->dir) return x->dir ? -1 : 1; /* carpetas antes, como Windows */
  int r = 0;
  if (sort_by == 1) { long long u = x->sk, v = y->sk; r = (u > v) - (u < v); }
  else if (sort_by == 2) r = strcasecmp(item_ext(x), item_ext(y));
  else if (sort_by == 3) { long long u = x->sk, v = y->sk; r = (v > u) - (v < u); } /* lo mas nuevo primero */
  return r ? r : strcasecmp(x->label ? x->label : "", y->label ? y->label : "");
}
static void desk_sort(int by) {
  if (!D.out || !D.n) return;
  sort_by = by;
  for (int i = 0; i < D.n && (by == 1 || by == 3); i++) { /* un stat por archivo, no en cada comparacion */
    char *p = item_path(D.it[i]);
    struct stat st;
    D.it[i]->sk = p && !stat(p, &st) ? (by == 1 ? (long long)st.st_size : (long long)st.st_mtime) : 0;
    free(p);
  }
  Item **v = malloc(D.n * sizeof *v);
  memcpy(v, D.it, D.n * sizeof *v);
  qsort(v, D.n, sizeof *v, cmp_sort);
  for (int i = 0; i < D.n; i++) { /* los que no caben: layout les busca hueco */
    v[i]->tmp = false;
    v[i]->col = i / D.rows < D.cols ? i / D.rows : -1;
    v[i]->row = i % D.rows;
  }
  free(v);
  free(D.db); D.db = NULL; /* el orden nuevo reemplaza los lugares guardados */
  db_save();
  layout();
}
void desk_command(const char *what) {
  if (!strncmp(what, "sort-", 5)) {
    static const char *const by[] = {"name", "size", "type", "date"};
    for (int i = 0; i < 4; i++) if (!strcmp(what + 5, by[i])) desk_sort(i);
    return;
  }
  bool folder = !strcmp(what, "new-folder");
  if (!folder && strcmp(what, "new-text")) return;
  char name[96], *p = NULL;
  for (int i = 1; i < 1000; i++) {
    if (folder) snprintf(name, sizeof name, i == 1 ? "New folder" : "New folder (%d)", i);
    else snprintf(name, sizeof name, i == 1 ? "New Text Document.txt" : "New Text Document (%d).txt", i);
    free(p);
    p = path_join(D.dir, name);
    if (access(p, F_OK)) break;
  }
  int ok = folder ? mkdir(p, 0755) : (close(open(p, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644)), 0);
  free(p);
  if (ok < 0) return;
  rescan();
  Item *t = find(name);
  if (t && t->surf.s) { select_only(t); rename_start(t); }
}
void desk_screen(void) { if (D.dir) { if (D.scanned) layout(); else rescan(); } }
void desk_reload(void) { if (D.dir) rescan(); }
void desk_redraw(void) { for (int i = 0; i < D.n; i++) if (D.it[i]->surf.s) surf_dirty(&D.it[i]->surf); }
void desk_output_gone(Output *o) {
  if (D.out != o) return;
  if (R.it) rename_end();
  band_end();
  for (int i = 0; i < D.n; i++) item_hide(D.it[i]);
  D.out = NULL;
}
void desk_init(void) {
  /* carpeta Escritorio de user-dirs.dirs (traducida si el sistema esta en otro idioma) */
  char *ud = path_join(G.cfg, "../user-dirs.dirs"), *s = read_file(ud, NULL), *v = s ? strstr(s, "XDG_DESKTOP_DIR=\"") : NULL;
  free(ud);
  if (v) {
    v += 17;
    v[strcspn(v, "\"")] = 0;
    D.dir = !strncmp(v, "$HOME/", 6) ? path_join(G.home, v + 6) : *v == '/' ? strdup(v) : NULL;
  }
  free(s);
  if (!D.dir || !strcmp(D.dir, G.home)) { free(D.dir); D.dir = path_join(G.home, "Desktop"); }
  mkdirs(D.dir);
  const char *dh = getenv("XDG_DATA_HOME");
  char *data = dh && *dh ? strdup(dh) : path_join(G.home, ".local/share");
  D.trash = path_join(data, "Trash/files");
  free(data);
  mkdirs(D.trash);
  char *db = path_join(G.cfg, "desktop-icons");
  D.db = read_file(db, NULL);
  free(db);
  const char *lc = getenv("LC_ALL");
  if (!lc || !*lc) lc = getenv("LC_MESSAGES");
  if (!lc || !*lc) lc = getenv("LANG");
  if (lc && *lc && strcmp(lc, "C") && strcmp(lc, "POSIX")) {
    snprintf(D.lang, sizeof D.lang, "%s", lc);
    D.lang[strcspn(D.lang, ".@")] = 0;
    snprintf(D.lang2, sizeof D.lang2, "%.*s", (int)strcspn(D.lang, "_"), D.lang);
    if (!strcmp(D.lang, D.lang2)) D.lang2[0] = 0;
  }
  uint32_t m = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB;
  sd_event_add_inotify(G.ev, NULL, D.dir, m, on_dir, NULL);
  sd_event_add_inotify(G.ev, NULL, D.trash, IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO, on_dir, NULL);
}
