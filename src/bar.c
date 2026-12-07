#include <xkbcommon/xkbcommon-keysyms.h>
/* Barra: Inicio, ventanas abiertas, bandeja, red, sonido, idioma, bateria, reloj y botones */
#include "shell.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { K_NONE, K_START, K_TASK, K_PIN, K_METER, K_TRAY, K_DRIVES, K_NET, K_BT, K_VOL, K_LAYOUT, K_BAT, K_CLOCK, K_POWER, K_NOTIF, K_DESK };
typedef struct { int x, w, kind, idx; } Hit;
typedef struct { Hit hit[96]; int n, hk, hi; } BarData;

/* ---------- estado de los modulos ---------- */
static char clock_s[64], net_s[32], vol_s[32], bat_s[32], layout_s[8];
static bool bat_low, have_bat;
static char *layouts[4];
static int nlayouts;
static char *led_paths[8];
static int nleds;

/* ---------- ventanas ---------- */
typedef struct Win {
  struct wl_list link;
  struct zwlr_foreign_toplevel_handle_v1 *h;
  char *title, *app_id, *icon;
  char *desk; /* su archivo .desktop ("firefox.desktop"), para los anclados */
  bool max, min, active, full;
  int hidden; /* mostrar escritorio: 1 estaba visible, 2 ademas activa */
  bool ontop;  /* puesta "siempre encima" desde la barra (labwc no lo informa) */
  bool chg;    /* cambio algo mas que el titulo desde el ultimo "done" */
} Win;
static struct wl_list wins;
/* arrastrar un boton para reordenar; el clic izquierdo actua al soltar */
static struct { Win *w; int x0; bool moved; } drag;
static int nwins;
/* Tras activar una ventana arrastrando un archivo, el teclado no cambia hasta soltarlo (wlroots lo bloquea durante
 * el arrastre): se vuelve a pedir el foco cada poco hasta que ocurra algo mas (otra ventana activa, se cierra...). */
static struct { Win *w; sd_event_source *t; int left; bool seen; } rf;
static struct { Win *w; sd_event_source *t; } spring;
static Win *spring_last; /* la ultima que se abrio: volver a otra (incluida la de origen) si funciona */
static uint64_t spring_last_ms;
static void spring_stop(void);

/* ---------- apps ancladas a la barra (como Windows 10): ~/.config/labwc/taskbar-pins, un .desktop por linea ---------- */
typedef struct { char *id, *icon, *name; } TPin;
static TPin *tpins;
static int ntpins;
static char *pin_path(void) { return path_join(G.cfg, "taskbar-pins"); }
static char *tpin_key(const char *id) { /* "firefox.desktop" -> "firefox" para desktop_lookup */
  size_t n = strlen(id);
  return n > 8 && !strcmp(id + n - 8, ".desktop") ? strndup(id, n - 8) : strdup(id);
}
static void tpin_add(const char *id) {
  char *k = tpin_key(id), *icon = desktop_lookup(k, "Icon"), *name = desktop_lookup(k, "Name");
  free(k);
  if (!name) { free(icon); return; } /* desinstalada */
  tpins = realloc(tpins, (ntpins + 1) * sizeof *tpins);
  tpins[ntpins++] = (TPin){strdup(id), icon ? icon : strdup("application-x-executable"), name};
}
static void tpins_load(void) {
  char *p = pin_path(), *s = read_file(p, NULL);
  free(p);
  for (char *l = s, *e; l && *l; l = e) {
    e = l + strcspn(l, "\n");
    if (*e) *e++ = 0;
    if (*l) tpin_add(l);
  }
  free(s);
}
static void tpins_save(void) {
  char *p = pin_path(), *tmp = path_join(G.cfg, ".taskbar-pins.tmp");
  FILE *f = fopen(tmp, "we");
  if (f) {
    for (int i = 0; i < ntpins; i++) fprintf(f, "%s\n", tpins[i].id);
    fclose(f);
    rename(tmp, p);
  }
  free(p); free(tmp);
}
static int tpin_of(const char *id) {
  for (int i = 0; id && i < ntpins; i++) if (!strcmp(tpins[i].id, id)) return i;
  return -1;
}
bool taskbar_pinned(const char *id) { return tpin_of(id) >= 0; }
void taskbar_pin(const char *id, bool on) {
  int i = tpin_of(id);
  if (on && i < 0) tpin_add(id);
  else if (!on && i >= 0) {
    free(tpins[i].id); free(tpins[i].icon); free(tpins[i].name);
    memmove(&tpins[i], &tpins[i + 1], (ntpins - i - 1) * sizeof *tpins);
    ntpins--;
  } else return;
  tpins_save();
  bar_dirty_all();
}
/* orden en la barra: cada anclada en su lugar (sus ventanas ahi, o el boton solo si esta cerrada) y luego las demas */
typedef struct { Win *w; int pin, idx; } Slot; /* idx: su numero en la lista de ventanas */
static int slots(Slot *out, int max) {
  int n = 0, i;
  Win *w;
  for (int p = 0; p < ntpins && n < max; p++) {
    bool any = false;
    i = 0;
    wl_list_for_each(w, &wins, link) {
      if (n < max && w->desk && !strcmp(w->desk, tpins[p].id)) { out[n++] = (Slot){w, p, i}; any = true; }
      i++;
    }
    if (!any && n < max) out[n++] = (Slot){NULL, p, -1};
  }
  i = 0;
  wl_list_for_each(w, &wins, link) { if (n < max && (!ntpins || tpin_of(w->desk) < 0)) out[n++] = (Slot){w, -1, i}; i++; }
  return n;
}
static void launch_desktop(const char *app_id);
static void tpin_launch(int p) {
  char *k = tpin_key(tpins[p].id);
  launch_desktop(k);
  free(k);
}
static void rf_stop(void) {
  if (rf.t) { sd_event_source_disable_unref(rf.t); rf.t = NULL; }
  rf.w = NULL;
}
static void rf_state(Win *w) {
  if (!rf.w) return;
  if (w == rf.w) { if (w->active) rf.seen = true; else if (rf.seen) rf_stop(); }
  else if (w->active) rf_stop();
}

/* ---------- menu emergente ---------- */
/* Una lista de renglones; los que tienen "submenu" abren a un lado los que les siguen con mas sangria. */
typedef struct {
  Surf surf;
  MItem *items; /* copias de los renglones visibles (las etiquetas son de M.all) */
  int *map;     /* renglon visible -> indice en M.all */
  int n, hover, pressed;
} MList;
static struct {
  MList top, sub;
  MItem *all;
  int nall, owner; /* owner: renglon de arriba cuyo submenu esta abierto (-1 ninguno) */
  MenuFn fn;
  void *data;
  void (*free_data)(void *);
  bool open, sub_open;
} M;
#define ITEM_H 26
#define SEP_H 9
static bool flag_up(void) {
  char *p = path_join(G.rt, "labwc-bar-up");
  bool e = !access(p, F_OK);
  free(p);
  return e;
}
static void set_layer(void) {
  bool up = M.open || pane_open() || launcher_open() || flag_up();
  Output *o;
  wl_list_for_each(o, &G.outputs, link) {
    if (!o->bar.ls || o->bar_up == up) continue;
    o->bar_up = up;
    zwlr_layer_surface_v1_set_layer(o->bar.ls, up ? ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY : ZWLR_LAYER_SHELL_V1_LAYER_TOP);
    wl_surface_commit(o->bar.s);
  }
}
static bool panel_was_open;
void bar_flag_changed(void) {
  set_layer();
  bool open = flag_up();
  if (panel_was_open && !open) { bar_refresh_volume(); bar_refresh_net(); } /* se cerro un panel: puede haber cambiado algo */
  panel_was_open = open;
}
bool any_menu_open(void) { return M.open || pane_open(); }
void bar_set_layer(void) { set_layer(); }
/* los renglones de M.all desde "from" hasta que la sangria baje de "lvl" (saltando lo que cuelga de submenus) */
static void list_build(MList *l, int from, int lvl) {
  free(l->items); free(l->map);
  l->items = calloc(M.nall + 1, sizeof *l->items);
  l->map = calloc(M.nall + 1, sizeof *l->map);
  l->n = 0; l->hover = l->pressed = -1;
  for (int i = from; i < M.nall && M.all[i].indent >= lvl; i++) {
    if (M.all[i].indent > lvl) continue; /* hijo de un submenu de este nivel */
    l->items[l->n] = M.all[i];
    l->items[l->n].indent = 0;
    l->map[l->n++] = i;
  }
}
static void list_free(MList *l) {
  if (l->surf.s) surf_destroy(&l->surf);
  free(l->items); free(l->map);
  l->items = NULL; l->map = NULL; l->n = 0;
}
static void sub_close(void) {
  if (!M.sub_open) return;
  M.sub_open = false;
  list_free(&M.sub);
  M.owner = -1;
  if (M.top.surf.s) surf_dirty(&M.top.surf);
}
void menu_close(void) {
  if (!M.open) return;
  sub_close();
  M.open = false;
  list_free(&M.top);
  for (int i = 0; i < M.nall; i++) free(M.all[i].label);
  free(M.all);
  if (M.free_data) M.free_data(M.data);
  M.all = NULL; M.nall = 0; M.data = NULL; M.free_data = NULL;
  set_layer();
  kb_release();
  malloc_trim(0); /* lo que se abrio y se cerro vuelve al sistema */
}
bool menu_is_open(void) { return M.open; }
static int item_y(MList *l, int i) {
  int y = 4;
  for (int k = 0; k < i; k++) y += l->items[k].sep ? SEP_H : ITEM_H;
  return y;
}
static void list_paint(Surf *f, Ctx *c) {
  MList *l = f == &M.sub.surf ? &M.sub : &M.top;
  fill(c, 0, 0, f->w, f->h, 0xff7a7a7a);  /* borde fino gris claro, como Windows 10 */
  fill(c, 1, 1, f->w - 2, f->h - 2, C_MENU);
  for (int i = 0; i < l->n; i++) {
    MItem *it = &l->items[i];
    int y = item_y(l, i);
    if (it->sep) { fill(c, 30, y + 4, f->w - 38, 1, 0xff5a5a5a); continue; }
    bool hot = (i == l->hover || (l == &M.top && i == M.owner)) && it->enabled && !it->header;
    if (hot) fill(c, 3, y, f->w - 6, ITEM_H, C_MENU_HOT); /* Windows 10: gris al pasar, no color */
    uint32_t col = hot ? C_WHITE : (!it->enabled || it->header) ? C_DIM : C_FG;
    if (it->toggle && it->checked) text_draw(c, F_NORMAL, 10, y, ITEM_H, 0, col, "✓");
    text_draw(c, it->header ? F_BOLD : F_NORMAL, 32 + it->indent * 12, y, ITEM_H, f->w - 48 - it->indent * 12 - (it->submenu ? 16 : 0), col, it->label);
    if (it->submenu) text_draw(c, F_NORMAL, f->w - 22, y, ITEM_H, 0, col, "›");
  }
}
static int list_at(MList *l, int y) {
  for (int i = 0; i < l->n; i++) {
    int t = item_y(l, i);
    if (y >= t && y < t + (l->items[i].sep ? SEP_H : ITEM_H)) return i;
  }
  return -1;
}
static bool pickable(MList *l, int i) { return i >= 0 && i < l->n && l->items[i].enabled && !l->items[i].sep && !l->items[i].header; }
static void list_size(MList *l, int scale, int *w, int *h) {
  Ctx t = {NULL, scale};
  *w = 160; *h = 8;
  for (int i = 0; i < l->n; i++) {
    if (!l->items[i].sep) *w = MAX(*w, text_width(&t, l->items[i].header ? F_BOLD : F_NORMAL, l->items[i].label) + 64 + (l->items[i].submenu ? 16 : 0));
    *h += l->items[i].sep ? SEP_H : ITEM_H;
  }
  *w = MIN(*w, 480);
}
static void list_motion(Surf *f, int x, int y);
static void list_leave(Surf *f);
static void list_press(Surf *f, int x, int y, uint32_t button, uint32_t serial);
static void list_release(Surf *f, int x, int y, uint32_t button);
static void menu_done(Surf *f) { if (f == &M.sub.surf) sub_close(); else menu_close(); }
static void list_surf(MList *l) {
  surf_init(&l->surf);
  l->surf.paint = list_paint;
  l->surf.motion = list_motion;
  l->surf.leave = list_leave;
  l->surf.press = list_press;
  l->surf.release = list_release;
  l->surf.closed = menu_done;
}
static void sub_open(int i) { /* el submenu del renglon i de arriba */
  if (M.sub_open && M.owner == i) return;
  sub_close();
  if (!pickable(&M.top, i) || !M.top.items[i].submenu) return;
  int a = M.top.map[i];
  list_build(&M.sub, a + 1, M.all[a].indent + 1);
  if (!M.sub.n) return;
  M.sub_open = true;
  M.owner = i;
  int w, h;
  list_size(&M.sub, M.top.surf.scale, &w, &h);
  list_surf(&M.sub);
  surf_subpopup(&M.sub.surf, &M.top.surf, 0, item_y(&M.top, i) - 4, M.top.surf.w - 3, ITEM_H, w, h);
  surf_dirty(&M.top.surf);
}
static void list_run(MList *l, int i) {
  if (l == &M.top && l->items[i].submenu) { sub_open(i); if (M.sub_open) { M.sub.hover = 0; surf_dirty(&M.sub.surf); } return; }
  int id = l->items[i].id;
  MenuFn fn = M.fn;
  void *data = M.data;
  void (*fd)(void *) = M.free_data;
  M.free_data = NULL;
  menu_close();
  fn(id, data);
  if (fd) fd(data);
}
static void list_motion(Surf *f, int x, int y) {
  MList *l = f == &M.sub.surf ? &M.sub : &M.top;
  int h = list_at(l, y);
  if (h != l->hover) { l->hover = h; surf_dirty(f); }
  if (l == &M.top && h >= 0 && !l->items[h].sep) { /* como Windows: pasar por "New ›" lo abre; pasar por otro lo cierra */
    if (l->items[h].submenu) sub_open(h);
    else sub_close();
  }
}
static void list_leave(Surf *f) {
  MList *l = f == &M.sub.surf ? &M.sub : &M.top;
  l->hover = -1;
  surf_dirty(f);
}
static void list_press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  MList *l = f == &M.sub.surf ? &M.sub : &M.top;
  l->pressed = list_at(l, y);
}
/* como en Windows: la opcion se elige al soltar el boton sobre ella */
static void list_release(Surf *f, int x, int y, uint32_t button) {
  MList *l = f == &M.sub.surf ? &M.sub : &M.top;
  int i = list_at(l, y);
  if (i < 0 || i != l->pressed || (button != 0x110 && button != 0x111)) return;
  if (pickable(l, i)) list_run(l, i);
}
void menu_key(uint32_t sym) {
  if (!M.open) return;
  MList *l = M.sub_open && M.sub.hover >= 0 ? &M.sub : &M.top;
  if (sym == XKB_KEY_Escape || (sym == XKB_KEY_Left && l == &M.sub)) {
    if (l == &M.sub) sub_close(); else menu_close();
    return;
  }
  if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space || (sym == XKB_KEY_Right && l == &M.top)) && pickable(l, l->hover)) {
    if (sym == XKB_KEY_Right && !l->items[l->hover].submenu) return;
    list_run(l, l->hover);
    return;
  }
  int d = sym == XKB_KEY_Down || sym == XKB_KEY_Tab ? 1 : sym == XKB_KEY_Up || sym == XKB_KEY_ISO_Left_Tab ? -1 : 0;
  if (!d) return;
  int i = l->hover;
  for (int k = 0; k < l->n; k++) {
    i = i < 0 ? (d > 0 ? 0 : l->n - 1) : (i + d + l->n) % l->n;
    if (pickable(l, i)) break;
  }
  if (pickable(l, i) && i != l->hover) { l->hover = i; surf_dirty(&l->surf); if (l == &M.top) sub_close(); }
}

static void menu_open(Surf *bar, int ax, int ay, int aw, int ah, bool up, MItem *items, int n, MenuFn fn, void *data, void (*free_data)(void *)) {
  menu_close();
  if (!n || !bar->ls) {
    for (int i = 0; i < n; i++) free(items[i].label);
    free(items);
    if (free_data) free_data(data);
    return;
  }
  panel("close"); /* nada de Inicio ni paneles encima del menu */
  M.all = items; M.nall = n; M.fn = fn; M.data = data; M.free_data = free_data; M.open = true; M.owner = -1;
  bool subs = false;
  for (int i = 0; i < n; i++) subs |= items[i].submenu;
  if (subs) list_build(&M.top, 0, 0);
  else { /* sin submenus: todos los renglones; la sangria es solo de dibujo */
    M.top.items = calloc((size_t)MAX(n, 1), sizeof *M.top.items);
    M.top.map = calloc((size_t)MAX(n, 1), sizeof *M.top.map);
    for (int i = 0; i < n; i++) { M.top.items[i] = items[i]; M.top.map[i] = i; }
    M.top.n = n; M.top.hover = M.top.pressed = -1;
  }
  int w, h;
  list_size(&M.top, bar->scale, &w, &h);
  for (int i = 0; i < M.top.n; i++) if (M.top.items[i].indent) w = MIN(480, w + 12 * M.top.items[i].indent);
  list_surf(&M.top);
  set_layer();
  surf_popup(&M.top.surf, bar, ax, ay, aw, ah, w, h, up);
  kb_acquire(); /* Esc y flechas */
}
void menu_show(Surf *bar, int ax, int aw, MItem *items, int n, MenuFn fn, void *data, void (*free_data)(void *)) {
  menu_open(bar, ax, 0, aw, BAR_H, !S.bar_top, items, n, fn, data, free_data);
}
/* menu en el punto del clic (iconos del escritorio) */
void menu_show_at(Surf *parent, int x, int y, MItem *items, int n, MenuFn fn, void *data, void (*free_data)(void *)) {
  menu_open(parent, x, y, 1, 1, false, items, n, fn, data, free_data);
}

/* ---------- acciones sobre ventanas ---------- */
static void activate(Win *w) {
  if (w->min) zwlr_foreign_toplevel_handle_v1_unset_minimized(w->h);
  zwlr_foreign_toplevel_handle_v1_activate(w->h, G.seat);
}
static void launch_desktop(const char *app_id) {
  char *exec = desktop_lookup(app_id, "Exec");
  if (!exec) return;
  char *o = exec, *d = exec; /* quitar %f %u ... */
  for (; *o; o++) {
    if (*o == '%' && o[1]) { if (o[1] == '%') *d++ = '%'; o++; continue; }
    *d++ = *o;
  }
  *d = 0;
  spawn_sh(exec);
  free(exec);
}
enum { A_NEW = 1, A_RESTORE, A_MIN, A_MAX, A_FULL, A_TOP, A_CLOSE, A_PIN };
/* labwc solo cambia "siempre encima" en la ventana activa y con su atajo (Win+Ctrl+T): activarla y pulsarlo */
static Win *top_pending;
static int top_tries;
static int top_fire(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  Win *w, *hit = NULL;
  wl_list_for_each(w, &wins, link) if (w == top_pending) hit = w;
  if (!hit) { top_pending = NULL; return 0; }
  if (!hit->active) { /* esperar a que labwc la active (hasta ~1.5 s) */
    if (++top_tries < 15) timer_after(100, top_fire, NULL); else top_pending = NULL;
    return 0;
  }
  const char *v[] = {"wtype", "-M", "logo", "-M", "ctrl", "-k", "t", "-m", "ctrl", "-m", "logo", NULL};
  if (spawn(v, -1) > 0) hit->ontop = !hit->ontop;
  top_pending = NULL;
  return 0;
}
static void task_action(int id, void *data) {
  Win *w = data, *x;
  bool alive = false;
  wl_list_for_each(x, &wins, link) alive |= x == w;
  if (!alive) return;
  switch (id) {
  case A_NEW: launch_desktop(w->app_id); break;
  case A_RESTORE:
    if (w->full) zwlr_foreign_toplevel_handle_v1_unset_fullscreen(w->h);
    else if (!w->min && w->max) zwlr_foreign_toplevel_handle_v1_unset_maximized(w->h);
    activate(w);
    break;
  case A_MIN: zwlr_foreign_toplevel_handle_v1_set_minimized(w->h); break;
  case A_MAX: activate(w); zwlr_foreign_toplevel_handle_v1_set_maximized(w->h); break;
  case A_FULL:
    activate(w);
    if (w->full) zwlr_foreign_toplevel_handle_v1_unset_fullscreen(w->h);
    else zwlr_foreign_toplevel_handle_v1_set_fullscreen(w->h, NULL);
    break;
  case A_TOP:
    activate(w);
    if (!top_pending) { top_tries = 0; timer_after(150, top_fire, NULL); }
    top_pending = w;
    break;
  case A_CLOSE: zwlr_foreign_toplevel_handle_v1_close(w->h); break;
  case A_PIN: if (w->desk) taskbar_pin(w->desk, !taskbar_pinned(w->desk)); break;
  }
}
static void task_menu(Surf *bar, Win *w, int x, int width) {
  MItem *it = calloc(12, sizeof *it);
  int n = 0;
  char *name = desktop_lookup(w->app_id, "Name");
  it[n++] = (MItem){strdup(name ? name : w->title && *w->title ? w->title : "Window"), 0, false, false, false, false, true};
  free(name);
  char *path = desktop_lookup(w->app_id, "path");
  if (path) { it[n++] = (MItem){strdup("New window"), A_NEW, true}; free(path); }
  if (w->desk) it[n++] = (MItem){strdup(taskbar_pinned(w->desk) ? "Unpin from taskbar" : "Pin to taskbar"), A_PIN, true};
  it[n++] = (MItem){strdup(""), 0, false, true};
  /* solo lo que tiene sentido para el estado actual, sin opciones apagadas */
  if (w->min || w->max) it[n++] = (MItem){strdup("Restore"), A_RESTORE, true};
  if (!w->min) it[n++] = (MItem){strdup("Minimize"), A_MIN, true};
  if (!w->max || w->min) it[n++] = (MItem){strdup("Maximize"), A_MAX, true};
  it[n++] = (MItem){strdup(w->full ? "Exit full screen" : "Full screen"), A_FULL, true};
  it[n++] = (MItem){strdup("Always on top"), A_TOP, true, false, true, w->ontop};
  it[n++] = (MItem){strdup(""), 0, false, true};
  it[n++] = (MItem){strdup("Close window"), A_CLOSE, true};
  menu_show(bar, x, width, it, n, task_action, w, NULL);
}
/* clic derecho en una anclada cerrada: abrirla o quitarla */
static void pin_action(int id, void *data) {
  int p = (int)(intptr_t)data;
  if (p >= ntpins) return;
  if (id == 1) tpin_launch(p);
  else if (id == 2) taskbar_pin(tpins[p].id, false);
}
static void pin_menu(Surf *bar, int p, int x, int width) {
  MItem *it = calloc(2, sizeof *it);
  it[0] = (MItem){strdup(tpins[p].name), 1, true};
  it[1] = (MItem){strdup("Unpin from taskbar"), 2, true};
  menu_show(bar, x, width, it, 2, pin_action, (void *)(intptr_t)p, NULL);
}
static void show_desktop(void);
/* Settings: si ya esta abierto se trae al frente; si no, se abre en la pagina pedida */
void open_settings(const char *page) {
  Win *w;
  wl_list_for_each(w, &wins, link) if (w->app_id && !strcmp(w->app_id, "labwc-settings")) { activate(w); return; }
  char *bin = path_join(G.cfg, "bin/labwc-settings");
  const char *v[] = {bin, page, NULL};
  spawn(v, -1);
  free(bin);
}
static void run_in_term(const char *cmd) { const char *v[] = {"foot", "-e", "sh", "-c", cmd, NULL}; spawn(v, -1); }
enum { X_SETTINGS = 1, X_SYSTEM, X_POWER, X_DISPLAY, X_NET, X_TERM, X_ADMIN, X_TASKS, X_FILES, X_SEARCH, X_LOCK, X_SLEEP, X_HIB,
       X_LOGOUT, X_REBOOT, X_OFF, X_DESK, X_TASKBAR };
static void x_action(int id, void *u) {
  switch (id) {
  case X_SETTINGS: open_settings(NULL); break;
  case X_SYSTEM: open_settings("About"); break;
  case X_POWER: open_settings("Power"); break;
  case X_DISPLAY: open_settings("Display"); break;
  case X_TASKBAR: open_settings("Taskbar"); break;
  case X_NET: bar_key("pane net"); break;
  case X_TERM: { const char *v[] = {"foot", NULL}; spawn(v, -1); break; }
  case X_ADMIN: run_in_term("sudo -i || { echo; echo 'Enter para cerrar'; read x; }"); break;
  case X_TASKS: run_in_term("command -v btop >/dev/null && exec btop || exec top"); break;
  case X_FILES: { char *p = path_join(G.cfg, "files"); const char *v[] = {p, NULL}; spawn(v, -1); free(p); break; }
  case X_SEARCH: panel("start"); break;
  case X_LOCK: { char *p = path_join(G.cfg, "lock"); const char *v[] = {p, NULL}; spawn(v, -1); free(p); break; }
  case X_SLEEP: power_do("suspend"); break;
  case X_HIB: power_do("hibernate"); break;
  case X_LOGOUT: { const char *v[] = {"labwc", "--exit", NULL}; spawn(v, -1); break; }
  case X_REBOOT: { const char *v[] = {"systemctl", "reboot", NULL}; spawn(v, -1); break; }
  case X_OFF: { const char *v[] = {"systemctl", "poweroff", NULL}; spawn(v, -1); break; }
  case X_DESK: show_desktop(); break;
  }
}
#define MI(l, id) (MItem){strdup(l), id, true}
#define MSEP (MItem){strdup(""), 0, false, true}
static void start_menu(Surf *bar, int x, int w) { /* como Win+X en Windows, con lo que hay aqui */
  MItem *it = calloc(32, sizeof *it);
  int n = 0;
  it[n++] = MI("Settings", X_SETTINGS);
  it[n++] = MI("System", X_SYSTEM);
  it[n++] = MI("Power options", X_POWER);
  it[n++] = MI("Display", X_DISPLAY);
  it[n++] = MI("Network connections", X_NET);
  it[n++] = MSEP;
  it[n++] = MI("Terminal", X_TERM);
  it[n++] = MI("Terminal (admin)", X_ADMIN);
  it[n++] = MI("Task Manager", X_TASKS);
  it[n++] = MI("File Explorer", X_FILES);
  it[n++] = MI("Search", X_SEARCH);
  it[n++] = MSEP;
  it[n++] = (MItem){strdup("Shut down or sign out"), 0, false, false, false, false, true};
  it[n++] = (MItem){strdup("Lock"), X_LOCK, true, .indent = 1};
  it[n++] = (MItem){strdup("Sleep"), X_SLEEP, true, .indent = 1};
  if (can_hibernate()) it[n++] = (MItem){strdup("Hibernate"), X_HIB, true, .indent = 1};
  it[n++] = (MItem){strdup("Sign out"), X_LOGOUT, true, .indent = 1};
  it[n++] = (MItem){strdup("Restart"), X_REBOOT, true, .indent = 1};
  it[n++] = (MItem){strdup("Shut down"), X_OFF, true, .indent = 1};
  it[n++] = MSEP;
  it[n++] = MI("Desktop", X_DESK);
  menu_show(bar, x, w, it, n, x_action, NULL, NULL);
}
static void empty_menu(Surf *bar, int x) { /* clic derecho en una parte vacia de la barra */
  MItem *it = calloc(4, sizeof *it);
  int n = 0;
  it[n++] = MI("Task Manager", X_TASKS);
  it[n++] = MSEP;
  it[n++] = MI("Taskbar settings", X_TASKBAR);
  menu_show(bar, x, 1, it, n, x_action, NULL, NULL);
}
static void show_desktop(void) {
  panel("close");
  Win *w, *front = NULL;
  bool any = false;
  wl_list_for_each(w, &wins, link) any |= !w->min;
  if (any) { /* minimizar todo y recordar que estaba a la vista */
    wl_list_for_each(w, &wins, link) {
      w->hidden = w->min ? 0 : w->active ? 2 : 1;
      if (w->hidden) zwlr_foreign_toplevel_handle_v1_set_minimized(w->h);
    }
  } else { /* segunda pulsacion: devolverlas */
    wl_list_for_each(w, &wins, link) {
      if (w->hidden == 2) front = w;
      else if (w->hidden) zwlr_foreign_toplevel_handle_v1_unset_minimized(w->h);
      w->hidden = 0;
    }
    if (front) activate(front);
  }
}

/* ---------- eventos de ventanas ---------- */
static void t_title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *t) {
  Win *w = d;
  if (w->title && !strcmp(w->title, t)) return;
  if (!w->title) w->chg = true;
  free(w->title);
  w->title = strdup(t);
}
static void t_app_id(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *id) {
  Win *w = d;
  if (w->app_id && !strcmp(w->app_id, id)) return;
  free(w->app_id); free(w->icon); free(w->desk);
  w->chg = true;
  w->app_id = strdup(id);
  w->icon = desktop_lookup(id, "Icon");
  if (!w->icon) w->icon = strdup(id);
  char *path = desktop_lookup(id, "path"), *b = path ? strrchr(path, '/') : NULL;
  w->desk = b ? strdup(b + 1) : NULL;
  free(path);
}
static void t_output(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void t_state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *a) {
  Win *w = d;
  uint32_t *s;
  w->chg = true;
  w->max = w->min = w->active = w->full = false;
  wl_array_for_each(s, a) {
    if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED) w->max = true;
    if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) w->min = true;
    if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) w->active = true;
    if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN) w->full = true;
  }
  if (w->active && w->app_id) { /* Win+V lo usa para pegar con el atajo correcto */
    static char *last;
    if (!last || strcmp(last, w->app_id)) {
      free(last);
      last = strdup(w->app_id);
      char *p = path_join(G.rt, "labwc-active");
      FILE *f = fopen(p, "we");
      if (f) { fputs(last, f); fclose(f); }
      free(p);
    }
  }
  rf_state(w);
}
/* Solo cambio el titulo (terminales y navegadores lo cambian a cada rato): redibujar como mucho cada 2 s */
static sd_event_source *title_t;
static uint64_t title_ms;
static uint64_t mono_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static int title_fire(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  title_t = NULL;
  title_ms = mono_ms();
  bar_dirty_all();
  return 0;
}
static void t_done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
  Win *w = d;
  uint64_t now = mono_ms();
  if (w->chg || now - title_ms >= 2000) { w->chg = false; title_ms = now; bar_dirty_all(); return; }
  if (!title_t) title_t = timer_after(2000 - (now - title_ms), title_fire, NULL);
}
static void t_closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
  Win *w = d;
  if (M.open && M.data == w) menu_close();
  if (drag.w == w) drag.w = NULL;
  if (rf.w == w) rf_stop();
  if (top_pending == w) top_pending = NULL;
  if (spring.w == w) spring_stop();
  if (spring_last == w) spring_last = NULL;
  wl_list_remove(&w->link);
  nwins--;
  zwlr_foreign_toplevel_handle_v1_destroy(w->h);
  free(w->title); free(w->app_id); free(w->icon); free(w->desk); free(w);
  bar_dirty_all();
}
static void t_parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct zwlr_foreign_toplevel_handle_v1 *p) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener WIN_EV = {t_title, t_app_id, t_output, t_output, t_state, t_done, t_closed, t_parent};
static void m_toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h) {
  Win *w = calloc(1, sizeof *w);
  w->h = h;
  w->chg = true;
  wl_list_insert(wins.prev, &w->link);
  nwins++;
  zwlr_foreign_toplevel_handle_v1_add_listener(h, &WIN_EV, w);
}
static void m_finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) {}
static const struct zwlr_foreign_toplevel_manager_v1_listener FTM_EV = {m_toplevel, m_finished};

/* ---------- lecturas del sistema ---------- */
static char *first_line(const char *path) {
  char *s = read_file(path, NULL);
  if (s) s[strcspn(s, "\n")] = 0;
  return s;
}
/* aviso de bateria baja (una vez por descarga) y, en nivel critico, suspender/hibernar/apagar al minuto */
static bool warned_low, warned_crit;
static sd_event_source *crit_timer;
static int bat_pct = 100;
static bool bat_chg = true;
static const char *crit_word(void) {
  const char *a = S.bat_action;
  return !strcmp(a, "hibernate") ? (can_hibernate() ? "hibernate" : "sleep") : !strcmp(a, "poweroff") ? "shut down" : !strcmp(a, "none") ? NULL : "sleep";
}
static int crit_fire(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  crit_timer = NULL;
  bar_refresh_battery();
  if (!bat_chg && S.bat_crit && bat_pct <= S.bat_crit && crit_word()) power_do(S.bat_action);
  return 0;
}
static void battery_warn(int pct, bool chg) {
  bat_pct = pct; bat_chg = chg;
  if (chg) {
    warned_low = warned_crit = false;
    if (crit_timer) { sd_event_source_disable_unref(crit_timer); crit_timer = NULL; }
    return;
  }
  char b[160];
  if (S.bat_crit && pct <= S.bat_crit && !warned_crit) {
    warned_crit = warned_low = true;
    const char *w = crit_word();
    if (w) snprintf(b, sizeof b, "%d%% left. The computer will %s in 1 minute unless you plug it in.", pct, w);
    else snprintf(b, sizeof b, "%d%% left. Plug in your charger now.", pct);
    notify_urgent("battery-caution", "Battery critically low", b);
    if (w && !crit_timer) crit_timer = timer_after(60000, crit_fire, NULL);
  } else if (S.bat_low && pct <= S.bat_low && !warned_low) {
    warned_low = true;
    snprintf(b, sizeof b, "%d%% left. Plug in your charger.", pct);
    notify_urgent("battery-low", "Battery low", b);
  }
}
void bar_refresh_battery(void) {
  DIR *d = opendir("/sys/class/power_supply");
  struct dirent *e;
  char p[300], s[32] = "";
  bool low = false, found = false;
  while (d && !found && (e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    snprintf(p, sizeof p, "/sys/class/power_supply/%s/type", e->d_name);
    char *t = first_line(p);
    if (t && !strcmp(t, "Battery")) {
      snprintf(p, sizeof p, "/sys/class/power_supply/%s/scope", e->d_name);
      char *scope = first_line(p); /* "Device" = raton o mando, no la bateria del equipo */
      if (!scope || strcmp(scope, "Device")) {
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/capacity", e->d_name);
        char *cap = first_line(p);
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/status", e->d_name);
        char *st = first_line(p);
        if (cap) {
          int c = atoi(cap);
          bool chg = st && (!strcmp(st, "Charging") || !strcmp(st, "Full"));
          snprintf(s, sizeof s, "%s %d%%", chg ? "Chg" : "Bat", c);
          low = !chg && c <= MAX(S.bat_low, 15);
          battery_warn(c, chg);
          found = true;
        }
        free(cap); free(st);
      }
      free(scope);
    }
    free(t);
  }
  if (d) closedir(d);
  if (found != have_bat || low != bat_low || strcmp(s, bat_s)) {
    have_bat = found; bat_low = low;
    snprintf(bat_s, sizeof bat_s, "%s", s);
    bar_dirty_all();
  }
}
void bar_refresh_net(void) {
  char iface[32] = "", s[32];
  FILE *f = fopen("/proc/net/route", "re");
  char line[256];
  while (f && fgets(line, sizeof line, f)) {
    char ifn[32];
    unsigned dest, gw, flags;
    if (sscanf(line, "%31s %x %x %x", ifn, &dest, &gw, &flags) == 4 && dest == 0 && (flags & 1)) { snprintf(iface, sizeof iface, "%s", ifn); break; }
  }
  if (f) fclose(f);
  if (!*iface) { /* sin ruta IPv4: probar IPv6 */
    f = fopen("/proc/net/ipv6_route", "re");
    while (f && fgets(line, sizeof line, f)) {
      char dst[40], ifn[32];
      int plen;
      if (sscanf(line, "%39s %x %*s %*s %*s %*s %*s %*s %*s %31s", dst, &plen, ifn) == 3 && plen == 0 && strcmp(ifn, "lo") &&
          !strcmp(dst, "00000000000000000000000000000000")) { snprintf(iface, sizeof iface, "%s", ifn); break; }
    }
    if (f) fclose(f);
  }
  if (!*iface) snprintf(s, sizeof s, "Offline");
  else {
    char p[128];
    snprintf(p, sizeof p, "/sys/class/net/%s/wireless", iface);
    if (access(p, F_OK)) snprintf(s, sizeof s, "Wired");
    else {
      int pct = -1;
      f = fopen("/proc/net/wireless", "re");
      while (f && fgets(line, sizeof line, f)) {
        char *c = strchr(line, ':');
        if (!c) continue;
        *c = 0;
        char *n = line;
        while (*n == ' ') n++;
        if (strcmp(n, iface)) continue;
        float link, level;
        if (sscanf(c + 1, "%*x %f %f", &link, &level) == 2) pct = level < 0 ? CLAMP((int)((level + 90) * 100 / 45), 0, 100) : CLAMP((int)(link * 100 / 70), 0, 100);
      }
      if (f) fclose(f);
      if (pct >= 0) snprintf(s, sizeof s, "Wifi %d%%", pct); else snprintf(s, sizeof s, "Wifi");
    }
  }
  if (strcmp(s, net_s)) { snprintf(net_s, sizeof net_s, "%s", s); bar_dirty_all(); }
}
void bar_set_volume(int pct, int muted) {
  char s[32];
  if (pct < 0) snprintf(s, sizeof s, "Vol");
  else if (muted) snprintf(s, sizeof s, "Muted");
  else snprintf(s, sizeof s, "Vol %d%%", pct);
  if (strcmp(s, vol_s)) { snprintf(vol_s, sizeof vol_s, "%s", s); bar_dirty_all(); }
}
static void vol_got(const char *out, int st, void *u) {
  /* wpctl: "Volume: 0.45 [MUTED]"; pactl: "...  45% ..." y "Mute: yes" */
  const char *v = strstr(out, "Volume: ");
  if (v && !u) { bar_set_volume((int)(atof(v + 8) * 100 + .5), strstr(out, "MUTED") != NULL); return; }
  if (!u) { /* sin wpctl: pulseaudio */
    const char *a[] = {"sh", "-c", "pactl get-sink-volume @DEFAULT_SINK@; pactl get-sink-mute @DEFAULT_SINK@", NULL};
    capture(a, vol_got, (void *)1);
    return;
  }
  const char *p = strchr(out, '%');
  if (!p) { bar_set_volume(-1, 0); return; }
  while (p > out && p[-1] >= '0' && p[-1] <= '9') p--;
  bar_set_volume(atoi(p), strstr(out, "Mute: yes") != NULL);
}
void bar_refresh_volume(void) {
  /* sin servidor de sonido en marcha no se arranca uno solo para leer el volumen */
  /* basta mirar su socket: recorrer /proc cada vez costaba cientos de lecturas */
  char *pw = path_join(G.rt, "pipewire-0"), *pa = path_join(G.rt, "pulse/native");
  bool server = !access(pw, F_OK) || !access(pa, F_OK);
  free(pw); free(pa);
  if (!server) { bar_set_volume(-1, 0); return; }
  const char *a[] = {"wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@", NULL};
  capture(a, vol_got, NULL);
}
static void vol_changed(const char *out, int st, void *u) { bar_refresh_volume(); }
static void volume_step(int dir) {
  const char *a[] = {"wpctl", "set-volume", "-l", "1", "@DEFAULT_AUDIO_SINK@", dir > 0 ? "5%+" : "5%-", NULL};
  capture(a, vol_changed, NULL);
}
static void brightness_step(int dir) {
  DIR *d = opendir("/sys/class/backlight");
  struct dirent *e;
  while (d && (e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    char p[300];
    snprintf(p, sizeof p, "/sys/class/backlight/%s/max_brightness", e->d_name);
    char *m = first_line(p);
    snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", e->d_name);
    char *c = first_line(p);
    if (m && c) {
      long max = atol(m), cur = atol(c), step = MAX(1, max * 5 / 100);
      long v = CLAMP(cur + dir * step, 1, max);
      sd_bus_call_method_async(G.sys, NULL, "org.freedesktop.login1", "/org/freedesktop/login1/session/auto", "org.freedesktop.login1.Session",
                               "SetBrightness", NULL, NULL, "ssu", "backlight", e->d_name, (uint32_t)v);
    }
    free(m); free(c);
    break;
  }
  if (d) closedir(d);
}
static void refresh_layout(void) {
  bool second = false;
  for (int i = 0; i < nleds && !second; i++) {
    char *v = first_line(led_paths[i]);
    second = v && atoi(v);
    free(v);
  }
  const char *s = nlayouts > 1 ? layouts[second ? 1 : 0] : "";
  if (strcmp(s, layout_s)) { snprintf(layout_s, sizeof layout_s, "%s", s); bar_dirty_all(); }
}
static bool layout_told; /* Win+Espacio avisa por el fifo ("panel layout"): no hace falta mirar cada segundo */
bool bar_needs_seconds(void) { return nlayouts > 1 && S.show_layout && !layout_told; }
static int layout_later(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  refresh_layout();
  return 0;
}
void bar_layout_changed(void) { timer_after(150, layout_later, NULL); }
void bar_tick(void) {
  time_t t = time(NULL);
  char s[64];
  const char *fmt = S.clock24 ? (S.show_date ? "%H:%M  %d/%m/%Y" : "%H:%M") : (S.show_date ? "%I:%M %p  %d/%m/%Y" : "%I:%M %p");
  strftime(s, sizeof s, fmt, localtime(&t));
  if (strcmp(s, clock_s)) { snprintf(clock_s, sizeof clock_s, "%s", s); bar_dirty_all(); pane_tick(); }
  refresh_layout();
  static time_t last;
  static time_t last_vol;
  if (t - last >= 60 || t < last) { last = t - t % 60; bar_refresh_battery(); bar_refresh_net(); }
  /* el volumen se lee al momento con las teclas y el panel; esto solo atrapa cambios hechos desde fuera */
  if (t - last_vol >= 300 || t < last_vol) { last_vol = t; bar_refresh_volume(); }
}

/* cambios de red (rtnetlink) y de bateria/cargador (uevent): se actualiza al momento */
static sd_event_source *debounce;
static int debounced(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(debounce);
  debounce = NULL;
  bar_refresh_net();
  bar_refresh_battery();
  return 0;
}
static int on_netlink(sd_event_source *s, int fd, uint32_t ev, void *u) {
  char b[8192] __attribute__((aligned(4)));
  bool hit = false;
  ssize_t k;
  while ((k = recv(fd, b, sizeof b, MSG_DONTWAIT)) > 0) {
    if (u) { hit |= memmem(b, k, "SUBSYSTEM=power_supply", 22) != NULL; continue; }
    /* el Wi-Fi avisa a cada rato (busquedas, senal) sin que la conexion cambie: eso se ignora */
    int len = k;
    for (struct nlmsghdr *h = (struct nlmsghdr *)b; NLMSG_OK(h, len); h = NLMSG_NEXT(h, len))
      hit |= h->nlmsg_type != RTM_NEWLINK || ((struct ifinfomsg *)NLMSG_DATA(h))->ifi_change != 0;
  }
  if (hit && !debounce) debounce = timer_after(700, debounced, NULL);
  return 0;
}
static void watch_netlink(int proto, uint32_t groups, void *tag) {
  int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, proto);
  struct sockaddr_nl a = {.nl_family = AF_NETLINK, .nl_groups = groups};
  if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a)) { if (fd >= 0) close(fd); return; }
  sd_event_add_io(G.ev, NULL, fd, EPOLLIN, on_netlink, tag);
}

void tasks_init(void) {
  wl_list_init(&wins);
  if (G.ftm) zwlr_foreign_toplevel_manager_v1_add_listener(G.ftm, &FTM_EV, NULL);
  const char *l = getenv("XKB_DEFAULT_LAYOUT");
  char *ls = strdup(l && *l ? l : "us"), *save, *t;
  for (t = strtok_r(ls, ",", &save); t && nlayouts < 4; t = strtok_r(NULL, ",", &save)) {
    char *u = strndup(t, 2);
    for (char *q = u; *q; q++) *q = *q >= 'a' && *q <= 'z' ? *q - 32 : *q;
    layouts[nlayouts++] = u;
  }
  free(ls);
  const char *opt = getenv("XKB_DEFAULT_OPTIONS");
  char *p_rc = path_join(G.cfg, "rc.xml"), *rc = read_file(p_rc, NULL);
  layout_told = opt && strstr(opt, "grp:win_space_toggle") && rc && strstr(rc, "panel layout");
  free(rc);
  free(p_rc);
  DIR *d = opendir("/sys/class/leds");
  struct dirent *e;
  while (d && (e = readdir(d)) && nleds < 8)
    if (strstr(e->d_name, "::scrolllock")) {
      char p[300];
      snprintf(p, sizeof p, "/sys/class/leds/%s/brightness", e->d_name);
      led_paths[nleds++] = strdup(p);
    }
  if (d) closedir(d);
  watch_netlink(NETLINK_ROUTE, RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_ROUTE, NULL);
  watch_netlink(NETLINK_KOBJECT_UEVENT, 1, (void *)1);
  tpins_load();
  bar_meters_changed();
}


/* ---------- barritas de RAM, CPU y red: se leen cada 2 s de /proc solo si alguna esta encendida ---------- */
static int meter_v[3]; /* 0..100 */
static char meter_tip[3][64]; /* el valor exacto, para el globo al pasar el raton */
static void tip_update(void);
static void tip_hide(void);
static sd_event_source *meter_t;
static unsigned long long cpu_busy, cpu_all, net_bytes;
static uint64_t net_ms;
static unsigned long long read_ull(const char *s, const char *key) {
  const char *p = strstr(s, key);
  return p ? strtoull(p + strlen(key), NULL, 10) : 0;
}
/* los archivos de /proc quedan abiertos mientras haya barritas: cada lectura es un solo pread */
static int meter_fd[3] = {-1, -1, -1};
static const char *const METER_FILE[3] = {"/proc/meminfo", "/proc/stat", "/proc/net/dev"};
static int meter_read(int i, char *buf, size_t cap) {
  if (meter_fd[i] < 0) meter_fd[i] = open(METER_FILE[i], O_RDONLY | O_CLOEXEC);
  ssize_t n = meter_fd[i] < 0 ? -1 : pread(meter_fd[i], buf, cap - 1, 0);
  if (n < 0) return 0;
  buf[n] = 0;
  return 1;
}
static void meter_sample(void) {
  char buf[8192];
  int v[3] = {0};
  if (S.meter[0] && meter_read(0, buf, sizeof buf)) {
    unsigned long long tot = read_ull(buf, "MemTotal:"), av = read_ull(buf, "MemAvailable:");
    v[0] = tot ? (int)((tot - MIN(av, tot)) * 100 / tot) : 0;
    snprintf(meter_tip[0], sizeof meter_tip[0], "Memory: %.1f GB of %.1f GB (%d%%)", (tot - MIN(av, tot)) / 1048576.0, tot / 1048576.0, v[0]);
  }
  if (S.meter[1] && meter_read(1, buf, 512)) { /* solo hace falta el primer renglon */
    unsigned long long a[8] = {0};
    if (sscanf(buf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7]) == 8) {
      unsigned long long all = 0, idle = a[3] + a[4];
      for (int i = 0; i < 8; i++) all += a[i];
      unsigned long long busy = all - idle;
      if (cpu_all && all > cpu_all) v[1] = (int)((busy - cpu_busy) * 100 / (all - cpu_all));
      snprintf(meter_tip[1], sizeof meter_tip[1], "Processor: %d%%", v[1]);
      cpu_busy = busy; cpu_all = all;
    }
  }
  if (S.meter[2] && meter_read(2, buf, sizeof buf)) {
    unsigned long long sum = 0, srx = 0;
    static unsigned long long last_rx;
    for (char *ln = buf, *nx; ln && *ln; ln = nx) {
      nx = strchr(ln, '\n');
      if (nx) *nx++ = 0;
      char *c = strchr(ln, ':'), *nm = ln;
      if (!c) continue;
      while (*nm == ' ') nm++;
      if (!strncmp(nm, "lo:", 3)) continue;
      unsigned long long rx = 0, tx = 0, x;
      if (sscanf(c + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu", &rx, &x, &x, &x, &x, &x, &x, &x, &tx) == 9) { sum += rx + tx; srx += rx; }
    }
    uint64_t now = mono_ms();
    if (net_ms && now > net_ms && sum >= net_bytes) { /* escala logaritmica: 1 KB/s apenas se ve, 12 MB/s llena */
      double kbs = (double)(sum - net_bytes) / (now - net_ms);
      v[2] = CLAMP((int)(log10(1 + kbs) / log10(1 + 12500.0) * 100), 0, 100);
      double down = srx >= last_rx ? (double)(srx - last_rx) / (now - net_ms) : 0, up = MAX(0, kbs - down); /* KB/s */
      char a[24], b2[24];
      snprintf(a, sizeof a, down >= 1000 ? "%.1f MB/s" : "%.0f KB/s", down >= 1000 ? down / 1000 : down);
      snprintf(b2, sizeof b2, up >= 1000 ? "%.1f MB/s" : "%.0f KB/s", up >= 1000 ? up / 1000 : up);
      snprintf(meter_tip[2], sizeof meter_tip[2], "Network: down %s, up %s", a, b2);
    }
    last_rx = srx;
    net_bytes = sum; net_ms = now;
  }
  bool dirty = false;
  for (int i = 0; i < 3; i++) {
    if (abs(v[i] - meter_v[i]) >= 3 || (!v[i]) != (!meter_v[i])) { meter_v[i] = v[i]; dirty = true; } /* cambios de 1-2 % no se notan */
  }
  if (dirty) bar_dirty_all();
  tip_update();
}
static int meter_fire(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  meter_t = NULL;
  if (!S.meter[0] && !S.meter[1] && !S.meter[2]) return 0;
  meter_sample();
  meter_t = timer_after(2000, meter_fire, NULL);
  return 0;
}
void bar_meters_changed(void) {
  bool on = S.meter[0] || S.meter[1] || S.meter[2];
  if (on && !meter_t) { cpu_all = 0; net_ms = 0; meter_sample(); meter_t = timer_after(2000, meter_fire, NULL); }
  else if (!on && meter_t) { sd_event_source_disable_unref(meter_t); meter_t = NULL; tip_hide(); }
  for (int i = 0; i < 3; i++) if (!S.meter[i] && meter_fd[i] >= 0) { close(meter_fd[i]); meter_fd[i] = -1; }
  bar_dirty_all();
}

/* ---------- dibujo de la barra ---------- */
static void hit_add(BarData *b, int x, int w, int kind, int idx) {
  if (b->n < 96) b->hit[b->n++] = (Hit){x, w, kind, idx};
}
static bool hot(BarData *b, int kind, int idx) { return b->hk == kind && b->hi == idx; }
/* como Windows 10: el boton queda marcado mientras su panel esta abierto */
static bool shown(int kind) {
  int p = pane_kind();
  return p && ((kind == K_NET && p == PANE_NET) || (kind == K_BT && p == PANE_BT) || (kind == K_VOL && p == PANE_VOL) ||
               (kind == K_BAT && p == PANE_BAT) || (kind == K_NOTIF && p == PANE_NOTIF) || (kind == K_CLOCK && p == PANE_CAL));
}
static int text_mod(Ctx *c, BarData *b, int right, int pad, const char *s, int kind, uint32_t bg) {
  int w = text_width(c, F_NORMAL, s) + 2 * pad, x = right - w;
  if (bg) fill(c, x, 0, w, BAR_H, bg);
  else if (shown(kind)) fill(c, x, 0, w, BAR_H, C_ACTIVE);
  else if (hot(b, kind, 0) && kind != K_LAYOUT) fill(c, x, 0, w, BAR_H, C_HOVER);
  text_draw(c, F_NORMAL, x + pad, 0, BAR_H, 0, C_FG, s);
  hit_add(b, x, w, kind, 0);
  return x - 4;
}
/* reloj como Windows 10: hora arriba y fecha abajo (si la barra es alta y se muestra la fecha) */
static int clock_mod(Ctx *c, BarData *b, int right) {
  char *sep = strstr(clock_s, "  ");
  if (!sep || BAR_H < 36) return text_mod(c, b, right, 9, clock_s, K_CLOCK, 0);
  char t[32];
  snprintf(t, sizeof t, "%.*s", (int)(sep - clock_s), clock_s);
  const char *d = sep + 2;
  int tw = text_width(c, F_NORMAL, t), dw = text_width(c, F_NORMAL, d), w = MAX(tw, dw) + 18, x = right - w, h = BAR_H / 2;
  if (shown(K_CLOCK)) fill(c, x, 0, w, BAR_H, C_ACTIVE);
  else if (hot(b, K_CLOCK, 0)) fill(c, x, 0, w, BAR_H, C_HOVER);
  text_draw(c, F_NORMAL, x + (w - tw) / 2, 2, h, 0, C_FG, t);
  text_draw(c, F_NORMAL, x + (w - dw) / 2, h - 2, h, 0, C_FG, d);
  hit_add(b, x, w, K_CLOCK, 0);
  return x - 4;
}
/* globo del Centro de actividades: vacio sin avisos, con rayas si hay avisos vistos, lleno si hay nuevos */
static int notif_mod(Ctx *c, BarData *b, int right) {
  int w = 40, x = right - w, bx = x + 12, by = (BAR_H - 14) / 2, unread = notify_unread();
  if (shown(K_NOTIF)) fill(c, x, 0, w, BAR_H, C_ACTIVE);
  else if (hot(b, K_NOTIF, 0)) fill(c, x, 0, w, BAR_H, C_HOVER);
  uint32_t col = C_WHITE;
  if (unread) fill(c, bx, by, 16, 11, col);
  else {
    fill(c, bx, by, 16, 1, col); fill(c, bx, by + 10, 16, 1, col);
    fill(c, bx, by, 1, 11, col); fill(c, bx + 15, by, 1, 11, col);
    if (notify_count()) for (int i = 0; i < 3; i++) fill(c, bx + 4, by + 3 + i * 2, 8, 1, col);
  }
  fill(c, bx + 3, by + 11, 3, 1, col); fill(c, bx + 3, by + 12, 2, 1, col); fill(c, bx + 3, by + 13, 1, 1, col); /* colita */
  if (unread) { /* numero de avisos nuevos */
    char t[8];
    snprintf(t, sizeof t, "%d", MIN(unread, 9));
    text_draw(c, F_NORMAL, bx + 4, by - 3, 16, 10, C_BAR, t);
  }
  hit_add(b, x, w, K_NOTIF, 0);
  return x - 4;
}
/* globo con el valor exacto (como los de Windows): sale tras medio segundo sobre la barrita, sin tomar el raton */
static struct { Surf s; int i, x; Output *out; sd_event_source *t; } tip = {.i = -1};
static void tip_paint(Surf *f, Ctx *c) {
  fill(c, 0, 0, f->w, f->h, C_BORDER);
  fill(c, 1, 1, f->w - 2, f->h - 2, C_BG);
  if (tip.i >= 0) text_draw(c, F_NORMAL, 8, 0, f->h, 0, C_FG, meter_tip[tip.i]);
}
static void tip_hide(void) {
  if (tip.t) { sd_event_source_disable_unref(tip.t); tip.t = NULL; }
  if (tip.s.s) surf_destroy(&tip.s);
  tip.i = -1;
}
static void tip_update(void) {
  if (tip.i < 0 || !tip.s.s) return;
  Ctx t = {NULL, tip.s.scale ? tip.s.scale : 1};
  int w = text_width(&t, F_NORMAL, meter_tip[tip.i]) + 16;
  if (w != tip.s.w) surf_resize(&tip.s, w, tip.s.h);
  surf_dirty(&tip.s);
}
static int tip_fire(sd_event_source *src, uint64_t now, void *u) {
  sd_event_source_unref(src);
  tip.t = NULL;
  if (tip.i < 0 || !meter_tip[tip.i][0] || !tip.out) return 0;
  Ctx t = {NULL, 1};
  int w = text_width(&t, F_NORMAL, meter_tip[tip.i]) + 16, h = 28;
  surf_init(&tip.s);
  tip.s.paint = tip_paint;
  surf_layer(&tip.s, tip.out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
             (S.bar_top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, w, h, 0, "tooltip");
  int x = MAX(0, tip.x - w / 2);
  zwlr_layer_surface_v1_set_margin(tip.s.ls, 6, 0, 6, x); /* encima de la barra: el espacio de la barra ya se descuenta */
  struct wl_region *none = wl_compositor_create_region(G.comp);
  wl_surface_set_input_region(tip.s.s, none);
  wl_region_destroy(none);
  wl_surface_commit(tip.s.s);
  return 0;
}
static void tip_hover(Surf *bar, int i, int cx) {
  if (i == tip.i) return;
  tip_hide();
  if (i < 0) return;
  tip.i = i; tip.x = cx; tip.out = bar->out;
  tip.t = timer_after(500, tip_fire, NULL);
}

/* barrita vertical con su texto a la derecha; clic: administrador de tareas */
static int meters_mod(Ctx *c, BarData *b, int right) {
  for (int i = 2; i >= 0; i--) {
    if (!S.meter[i]) continue;
    const char *t = S.meter_text[i];
    int tw = *t ? text_width(c, F_NORMAL, t) + 5 : 0, w = 6 + tw + 12, x = right - w;
    if (hot(b, K_METER, i)) fill(c, x, 0, w, BAR_H, C_HOVER);
    int bh = BAR_H - 16, by = 8, fh = bh * meter_v[i] / 100;
    fill(c, x + 6, by, 6, bh, 0xff3a3a3a);
    fill(c, x + 6, by + bh - fh, 6, fh, meter_v[i] >= 90 ? C_RED : C_ACCENT_HI);
    if (*t) text_draw(c, F_NORMAL, x + 6 + 6 + 5, 0, BAR_H, 0, C_FG, t);
    hit_add(b, x, w, K_METER, i);
    right = x;
  }
  return right - 4;
}
static int icon_mod(Ctx *c, BarData *b, int right, int pad, const char *icon, int kind, bool line) {
  int w = 16 + 2 * pad, x = right - w;
  if (hot(b, kind, 0)) fill(c, x, 0, w, BAR_H, C_HOVER);
  if (line) fill(c, x, 0, 1, BAR_H, C_BORDER);
  pixman_image_t *img = icon_get(icon, 16 * c->s, NULL);
  if (img) icon_draw(c, img, x + pad, (BAR_H - 16) / 2, 16);
  else text_draw(c, F_NORMAL, x + 4, 0, BAR_H, w - 8, C_FG, kind == K_NOTIF ? "!" : "▯");
  hit_add(b, x, w, kind, 0);
  return x - 4;
}
static void bar_paint(Surf *f, Ctx *c) {
  BarData *b = f->data;
  b->n = 0;
  fill(c, 0, 0, f->w, f->h, C_BAR);
  /* derecha, de fuera hacia dentro */
  int r = f->w;
  if (S.show_desk) { /* "mostrar escritorio" de Windows 10: una franja angosta al final, sin icono */
    r -= 6;
    fill(c, r, 0, 1, BAR_H, 0xff5a5a5a);
    if (hot(b, K_DESK, 0)) fill(c, r + 1, 0, 5, BAR_H, C_HOVER);
    hit_add(b, r, 6, K_DESK, 0);
  }
  r = notif_mod(c, b, r);
  if (S.show_power) r = text_mod(c, b, r, 9, "Power", K_POWER, 0);
  r = clock_mod(c, b, r);
  if (have_bat) r = text_mod(c, b, r, 9, bat_s, K_BAT, bat_low ? C_RED : 0);
  if (*layout_s && S.show_layout) r = text_mod(c, b, r, 9, layout_s, K_LAYOUT, 0);
  r = text_mod(c, b, r, 9, vol_s, K_VOL, 0);
  if (S.show_bt) r = text_mod(c, b, r, 9, "BT", K_BT, 0);
  r = text_mod(c, b, r, 9, net_s, K_NET, 0);
  r = meters_mod(c, b, r); /* a la izquierda del Wi-Fi */
  if (mount_count()) r = icon_mod(c, b, r, 10, "drive-removable-media-symbolic", K_DRIVES, false);
  int nt = tray_count();
  if (nt) {
    int w = tray_width(), x = r - w;
    tray_paint(c, x, BAR_H);
    for (int i = 0; i < nt; i++) hit_add(b, x + 9 + i * 26 - 4, 26, K_TRAY, i);
    r = x - 4;
  }
  /* izquierda: Inicio y ventanas */
  /* boton de Inicio: icono y/o texto a gusto (Settings > Taskbar); sin nada, "Start" */
  int is = CLAMP(BAR_H - 12, 16, 32);
  pixman_image_t *si = icon_get(S.start_icon, is * c->s, NULL);
  const char *stx = *S.start_text || !si ? (*S.start_text ? S.start_text : "Start") : NULL;
  int tw = stx ? text_width(c, F_NORMAL, stx) : 0;
  int sw = 32 + (si ? is : 0) + (si && stx ? 8 : 0) + tw;
  /* Windows 10: el boton de Inicio no tiene fondo; gris al pasar o con el menu abierto */
  if (hot(b, K_START, 0) || launcher_open()) fill(c, 0, 0, sw, BAR_H, launcher_open() ? C_ACTIVE : C_HOVER);
  if (si) icon_draw(c, si, 16, (BAR_H - is) / 2, is);
  if (stx) text_draw(c, F_NORMAL, 16 + (si ? is + 8 : 0), 0, BAR_H, 0, C_WHITE, stx);
  hit_add(b, 0, sw, K_START, 0);
  int x = sw + 2, avail = r - x;
  Slot sl[64];
  int ns = slots(sl, 64), nw = 0, np = 0;
  for (int k = 0; k < ns; k++) { if (sl[k].w) nw++; else np++; }
  if (!ns) return;
  const int PINW = 48;
  int w = nw ? CLAMP((avail - np * (PINW + 2)) / nw - 2, 38, 190) : 0;
  for (int k = 0; k < ns; k++) {
    Win *win = sl[k].w;
    if (!win) { /* anclada y cerrada: solo el icono, sin raya */
      if (x + PINW > r) break;
      if (hot(b, K_PIN, sl[k].pin)) fill(c, x, 0, PINW, BAR_H, C_HOVER);
      pixman_image_t *ic = icon_get(tpins[sl[k].pin].icon, 24 * c->s, NULL);
      if (!ic) ic = icon_get("application-x-executable", 24 * c->s, NULL);
      icon_draw(c, ic, x + (PINW - 24) / 2, (BAR_H - 24) / 2, 24);
      hit_add(b, x, PINW, K_PIN, sl[k].pin);
      x += PINW + 2;
      continue;
    }
    if (x + w > r) break;
    int i = sl[k].idx;
    /* Windows 10: sin fondo; la activa mas clara con raya completa, las demas con raya corta */
    bool h = hot(b, K_TASK, i) || win == drag.w;
    if (win->active) fill(c, x, 0, w, BAR_H, h ? 0xff454545 : C_ACTIVE);
    else if (h) fill(c, x, 0, w, BAR_H, C_HOVER);
    if (win->active) fill(c, x, BAR_H - 2, w, 2, C_ACCENT_HI);
    else fill(c, x + 6, BAR_H - 2, w - 12, 2, C_ACCENT_HI);
    pixman_image_t *ic = icon_get(win->icon, 20 * c->s, NULL);
    if (!ic) ic = icon_get("application-x-executable", 20 * c->s, NULL);
    int ix = w >= 70 ? x + 8 : x + (w - 20) / 2;
    icon_draw(c, ic, ix, (BAR_H - 20) / 2, 20);
    if (w >= 70) text_draw(c, F_NORMAL, x + 36, 0, BAR_H - 2, w - 44, C_FG, win->title ? win->title : "");
    hit_add(b, x, w, K_TASK, i);
    x += w + 2;
  }
}
static Hit *hit_at(BarData *b, int x) {
  for (int i = 0; i < b->n; i++) if (x >= b->hit[i].x && x < b->hit[i].x + b->hit[i].w) return &b->hit[i];
  return NULL;
}
static Win *win_at(int idx);

/* Arrastrar un archivo sobre el boton de una ventana la abre (como en Windows) para poder soltarlo ahi. */
static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}
static void spring_stop(void) {
  if (spring.t) { sd_event_source_disable_unref(spring.t); spring.t = NULL; }
  spring.w = NULL;
}
static int rf_fire(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  rf.t = NULL;
  Win *w;
  bool ok = false;
  wl_list_for_each(w, &wins, link) if (w == rf.w) ok = true;
  if (!ok || --rf.left <= 0) { rf.w = NULL; return 0; }
  activate(rf.w);
  rf.t = timer_after(350, rf_fire, NULL);
  return 0;
}
static int spring_fire(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  spring.t = NULL;
  Win *w;
  wl_list_for_each(w, &wins, link) if (w == spring.w) {
    activate(w);
    spring_last = w; spring_last_ms = now_ms();
    rf_stop();
    rf.w = w; rf.left = 60; rf.seen = false;
    rf.t = timer_after(350, rf_fire, NULL);
    break;
  }
  spring.w = NULL;
  return 0;
}
void bar_dnd_motion(Surf *f, int x, int y) {
  Output *o;
  bool is_bar = false;
  wl_list_for_each(o, &G.outputs, link) if (&o->bar == f) is_bar = true;
  if (!is_bar) { spring_stop(); return; }
  BarData *b = f->data;
  Hit *h = b ? hit_at(b, x) : NULL;
  Win *w = h && h->kind == K_TASK ? win_at(h->idx) : NULL;
  if (spring_last && now_ms() - spring_last_ms > 8000) spring_last = NULL; /* otro arrastre */
  if (w == spring.w) return;
  spring_stop();
  if (w && w != spring_last) { spring.w = w; spring.t = timer_after(450, spring_fire, NULL); }
}
void bar_dnd_end(void) { spring_stop(); }

static void bar_motion(Surf *f, int x, int y) {
  BarData *b = f->data;
  if (drag.w) {
    if (!drag.moved && abs(x - drag.x0) < 8) return;
    drag.moved = true;
    Hit *t = hit_at(b, x);
    Win *o = t && t->kind == K_TASK ? win_at(t->idx) : NULL;
    if (o && o != drag.w) { /* ocupar el lugar del boton que esta debajo */
      bool right = false;
      Win *w;
      wl_list_for_each(w, &wins, link) { if (w == drag.w) { right = true; break; } if (w == o) break; }
      wl_list_remove(&drag.w->link);
      if (right) wl_list_insert(&o->link, &drag.w->link); /* venia de la izquierda: va detras */
      else wl_list_insert(o->link.prev, &drag.w->link);
      bar_dirty_all();
    }
    return;
  }
  Hit *h = hit_at(b, x);
  int k = h ? h->kind : K_NONE, i = h ? h->idx : 0;
  if (k != b->hk || i != b->hi) { b->hk = k; b->hi = i; surf_dirty(f); tip_hover(f, k == K_METER ? i : -1, h ? h->x + h->w / 2 : 0); }
}
static void bar_leave(Surf *f) {
  BarData *b = f->data;
  if (b->hk) { b->hk = K_NONE; surf_dirty(f); }
  tip_hide();
}
static Win *win_at(int idx) {
  Win *w;
  int i = 0;
  wl_list_for_each(w, &wins, link) if (i++ == idx) return w;
  return NULL;
}
#define BTN_LEFT 0x110
#define BTN_RIGHT 0x111
#define BTN_MIDDLE 0x112
static void bar_press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  BarData *b = f->data;
  Hit *h = hit_at(b, x);
  tip_hide();
  if (!h) { if (button == BTN_RIGHT) empty_menu(f, x); return; }
  bool left = button == BTN_LEFT;
  switch (h->kind) {
  case K_START: if (left) panel("menu"); else if (button == BTN_RIGHT) start_menu(f, h->x, h->w); break;
  case K_TASK: {
    Win *w = win_at(h->idx);
    if (!w) break;
    if (left) { drag.w = w; drag.x0 = x; drag.moved = false; }
    else if (button == BTN_MIDDLE) zwlr_foreign_toplevel_handle_v1_close(w->h);
    else if (button == BTN_RIGHT) task_menu(f, w, h->x, h->w);
    break;
  }
  case K_PIN:
    if (h->idx >= ntpins) break;
    if (button == BTN_RIGHT) pin_menu(f, h->idx, h->x, h->w);
    else tpin_launch(h->idx);
    break;
  case K_TRAY: tray_press(f, h->x, h->idx, button); break;
  case K_DRIVES: mount_menu(f, h->x, h->w); break;
  case K_NET: if (left) pane_toggle(PANE_NET, f, h->x, h->w); break;
  case K_BT: if (left) pane_toggle(PANE_BT, f, h->x, h->w); break;
  case K_VOL: if (left) pane_toggle(PANE_VOL, f, h->x, h->w); break;
  case K_BAT: if (left) pane_toggle(PANE_BAT, f, h->x, h->w); break;
  case K_POWER: if (left) panel("power"); break;
  case K_NOTIF: if (left) pane_toggle(PANE_NOTIF, f, h->x, h->w); break;
  case K_CLOCK: if (left) pane_toggle(PANE_CAL, f, h->x, h->w); break;
  case K_METER: if (left) spawn_sh("foot -e btop"); break;
  case K_DESK: if (left) show_desktop(); break;
  }
}
static void bar_release(Surf *f, int x, int y, uint32_t button) {
  Win *w = drag.w;
  bool moved = drag.moved;
  drag.w = NULL;
  if (!w || button != BTN_LEFT) return;
  if (moved) { bar_dirty_all(); return; }
  if (w->active && !w->min) zwlr_foreign_toplevel_handle_v1_set_minimized(w->h);
  else activate(w);
}
static void bar_scroll(Surf *f, int x, int y, int dir) {
  Hit *h = hit_at(f->data, x);
  if (!h) return;
  if (h->kind == K_VOL) volume_step(-dir);
  else if (h->kind == K_BAT) brightness_step(-dir);
  else if (h->kind == K_TRAY) tray_scroll(h->idx, dir);
}
static void bar_closed(Surf *f) { surf_destroy(f); }

void bar_create(Output *o) {
  Surf *f = &o->bar;
  f->paint = bar_paint;
  f->motion = bar_motion;
  f->leave = bar_leave;
  f->press = bar_press;
  f->release = bar_release;
  f->scroll = bar_scroll;
  f->closed = bar_closed;
  f->data = calloc(1, sizeof(BarData));
  surf_layer(f, o, ZWLR_LAYER_SHELL_V1_LAYER_TOP,
             (S.bar_top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
             0, BAR_H, BAR_H, "panel");
  o->bar_up = false;
  set_layer();
}
void bars_rebuild(void) {
  menu_close();
  drag.w = NULL;
  Output *o;
  wl_list_for_each(o, &G.outputs, link) if (o->bar.s) { bar_destroy(o); bar_create(o); }
}
void bar_destroy(Output *o) {
  if (tip.out == o) tip_hide();
  if (M.open && M.top.surf.out == o) menu_close();
  surf_destroy(&o->bar);
  free(o->bar.data);
  o->bar.data = NULL;
}

/* atajos de Windows por el fifo: "task N" (Win+1..9) y "pane net|bt|vol|bat|notif" (Win+A, Win+N...) */
void bar_key(const char *what) {
  Output *o, *out = NULL;
  wl_list_for_each(o, &G.outputs, link) if (o->bar.ls) { out = o; break; }
  if (!out) return;
  if (!strncmp(what, "task ", 5)) { /* Win+1..9: el N-esimo boton, anclados incluidos */
    Slot sl[64];
    int n = slots(sl, 64), k = atoi(what + 5) - 1;
    if (k < 0 || k >= n) return;
    if (!sl[k].w) { tpin_launch(sl[k].pin); return; }
    Win *w = sl[k].w;
    if (w->active && !w->min) zwlr_foreign_toplevel_handle_v1_set_minimized(w->h);
    else activate(w);
    return;
  }
  static const char *names[] = {"bat", "net", "bt", "vol", "notif", "cal"};
  static const int kinds[] = {K_BAT, K_NET, K_BT, K_VOL, K_NOTIF, K_CLOCK}, panes[] = {PANE_BAT, PANE_NET, PANE_BT, PANE_VOL, PANE_NOTIF, PANE_CAL};
  BarData *b = out->bar.data;
  for (int i = 0; i < 6; i++) {
    if (strcmp(what + 5, names[i])) continue;
    int x = out->bar.w - 40, w = 40; /* si el boton esta oculto, se abre a la derecha */
    for (int k = 0; b && k < b->n; k++) if (b->hit[k].kind == kinds[i]) { x = b->hit[k].x; w = b->hit[k].w; }
    pane_toggle(panes[i], &out->bar, x, w);
  }
}
