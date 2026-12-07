/* labwc-shell: conexion con Wayland, superficies, buffers, procesos y bucle de eventos */
#include "shell.h"
#include <xkbcommon/xkbcommon.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <signal.h>
#include <spawn.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>

struct G G;
extern char **environ;

/* ---------- utilidades ---------- */
char *path_join(const char *a, const char *b) {
  char *r;
  if (asprintf(&r, "%s/%s", a, b) < 0) abort();
  return r;
}
char *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "re");
  if (!f) return NULL;
  size_t cap = 256, n = 0, k;
  char *s = malloc(cap);
  while ((k = fread(s + n, 1, cap - n - 1, f)) > 0) {
    n += k;
    if (n + 1 >= cap) s = realloc(s, cap *= 2);
  }
  fclose(f);
  s[n] = 0;
  if (len) *len = n;
  return s;
}
bool proc_running(const char *comm) {
  DIR *d = opendir("/proc");
  struct dirent *e;
  bool found = false;
  char p[64], buf[32];
  while (d && !found && (e = readdir(d))) {
    if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
    snprintf(p, sizeof p, "/proc/%s/comm", e->d_name);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) continue;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n > 0) {
      buf[n] = 0;
      buf[strcspn(buf, "\n")] = 0;
      found = !strcmp(buf, comm);
    }
  }
  if (d) closedir(d);
  return found;
}

/* ---------- procesos ---------- */
typedef struct Child {
  struct Child *next;
  pid_t pid;
  void (*fn)(int status, void *data);
  void *data;
} Child;
static Child *children;

pid_t spawn(const char *const argv[], int in_fd) {
  posix_spawnattr_t a;
  posix_spawn_file_actions_t fa;
  sigset_t none;
  sigemptyset(&none);
  posix_spawnattr_init(&a);
  posix_spawnattr_setsigmask(&a, &none);
  posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);
  posix_spawn_file_actions_init(&fa);
  int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
  posix_spawn_file_actions_adddup2(&fa, in_fd >= 0 ? in_fd : nul, 0);
  posix_spawn_file_actions_adddup2(&fa, nul, 1);
  pid_t pid = -1;
  if (posix_spawnp(&pid, argv[0], &fa, &a, (char *const *)argv, environ)) pid = -1;
  posix_spawn_file_actions_destroy(&fa);
  posix_spawnattr_destroy(&a);
  close(nul);
  return pid;
}
pid_t spawn_out(const char *const argv[], int out_fd) {
  posix_spawnattr_t a;
  posix_spawn_file_actions_t fa;
  sigset_t none;
  sigemptyset(&none);
  posix_spawnattr_init(&a);
  posix_spawnattr_setsigmask(&a, &none);
  posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&fa, out_fd, 1);
  pid_t pid = -1;
  if (posix_spawnp(&pid, argv[0], &fa, &a, (char *const *)argv, environ)) pid = -1;
  posix_spawn_file_actions_destroy(&fa);
  posix_spawnattr_destroy(&a);
  return pid;
}
pid_t spawn_sh(const char *cmd) {
  const char *v[] = {"/bin/sh", "-c", cmd, NULL};
  return spawn(v, -1);
}
static void child_watch(pid_t pid, void (*fn)(int, void *), void *data) {
  Child *c = calloc(1, sizeof *c);
  c->pid = pid; c->fn = fn; c->data = data; c->next = children; children = c;
}
static int on_sigchld(sd_event_source *s, const struct signalfd_siginfo *si, void *u) {
  int st;
  pid_t pid;
  while ((pid = waitpid(-1, &st, WNOHANG)) > 0)
    for (Child **p = &children; *p; p = &(*p)->next)
      if ((*p)->pid == pid) {
        Child *c = *p;
        *p = c->next;
        c->fn(st, c->data);
        free(c);
        break;
      }
  return 0;
}
void wait_child(pid_t pid, void (*fn)(int, void *), void *data) { if (pid > 0) child_watch(pid, fn, data); }

typedef struct {
  CaptureFn fn;
  void *data;
  char *out;
  size_t n;
} Cap;
static int cap_read(sd_event_source *s, int fd, uint32_t ev, void *u) {
  Cap *c = u;
  char b[4096];
  ssize_t k = read(fd, b, sizeof b);
  if (k > 0 && c->n < (1 << 20)) {
    c->out = realloc(c->out, c->n + k + 1);
    memcpy(c->out + c->n, b, k);
    c->n += k;
    c->out[c->n] = 0;
    return 0;
  }
  if (k < 0 && errno == EAGAIN) return 0;
  c->fn(c->out ? c->out : "", 0, c->data);
  free(c->out); free(c);
  sd_event_source_disable_unref(s);
  close(fd);
  return 0;
}
void capture(const char *const argv[], CaptureFn fn, void *data) {
  int p[2];
  if (pipe2(p, O_CLOEXEC | O_NONBLOCK)) { fn("", -1, data); return; }
  posix_spawnattr_t a;
  posix_spawn_file_actions_t fa;
  sigset_t none;
  sigemptyset(&none);
  posix_spawnattr_init(&a);
  posix_spawnattr_setsigmask(&a, &none);
  posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK);
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&fa, p[1], 1);
  posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
  pid_t pid;
  int r = posix_spawnp(&pid, argv[0], &fa, &a, (char *const *)argv, environ);
  posix_spawn_file_actions_destroy(&fa);
  posix_spawnattr_destroy(&a);
  close(p[1]);
  if (r) { close(p[0]); fn("", -1, data); return; }
  Cap *c = calloc(1, sizeof *c);
  c->fn = fn; c->data = data;
  sd_event_add_io(G.ev, NULL, p[0], EPOLLIN, cap_read, c);
}
void panel(const char *what) { shell_command(what); }

/* ---------- ordenes de fuera (atajos de teclado): echo menu > $XDG_RUNTIME_DIR/labwc-shell.fifo ---------- */
static int on_fifo(sd_event_source *s, int fd, uint32_t rev, void *u) {
  static char acc[256];
  static size_t n;
  char b[128];
  ssize_t k;
  while ((k = read(fd, b, sizeof b)) > 0)
    for (ssize_t i = 0; i < k; i++) {
      if (b[i] == '\n') { acc[n] = 0; if (n) shell_command(acc); n = 0; }
      else if (n < sizeof acc - 1) acc[n++] = b[i];
    }
  return 0;
}
static void fifo_init(void) {
  char *p = path_join(G.rt, "labwc-shell.fifo");
  unlink(p);
  if (!mkfifo(p, 0600)) {
    int fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC); /* RDWR: nunca se queda sin lector */
    if (fd >= 0) sd_event_add_io(G.ev, NULL, fd, EPOLLIN, on_fifo, NULL);
  }
  free(p);
}
sd_event_source *timer_after(uint64_t ms, sd_event_time_handler_t fn, void *data) {
  sd_event_source *s = NULL;
  uint64_t now;
  sd_event_now(G.ev, CLOCK_MONOTONIC, &now);
  sd_event_add_time(G.ev, &s, CLOCK_MONOTONIC, now + ms * 1000, 10000, fn, data);
  return s;
}

/* ---------- buffers ---------- */
static void buf_release(void *d, struct wl_buffer *b) { ((Buf *)d)->busy = false; }
static const struct wl_buffer_listener BUF_EV = {buf_release};
static void buf_free(Buf *b) {
  if (b->img) pixman_image_unref(b->img);
  if (b->b) wl_buffer_destroy(b->b);
  if (b->data) munmap(b->data, b->size);
  memset(b, 0, sizeof *b);
}
static bool buf_alloc(Buf *b, int w, int h) {
  buf_free(b);
  size_t size = (size_t)w * h * 4;
  int fd = memfd_create("labwc-shell", MFD_CLOEXEC);
  if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); return false; }
  b->data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (b->data == MAP_FAILED) { b->data = NULL; close(fd); return false; }
  struct wl_shm_pool *pool = wl_shm_create_pool(G.shm, fd, size);
  b->b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);
  wl_buffer_add_listener(b->b, &BUF_EV, b);
  b->size = size; b->w = w; b->h = h;
  b->img = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, w, h, b->data, w * 4);
  return true;
}
static void surf_render(Surf *f) {
  if (!f->configured || !f->paint || !f->w || !f->h) return;
  int W = f->w * f->scale, H = f->h * f->scale;
  Buf *b = !f->buf[0].busy ? &f->buf[0] : !f->buf[1].busy ? &f->buf[1] : NULL;
  if (!b) return; /* ambos en uso: se dibuja al liberarse uno */
  if (b->w != W || b->h != H) {
    if (!buf_alloc(b, W, H)) return;
    /* el otro buffer tiene el tamano viejo: liberarlo si no lo usa el compositor */
    Buf *o = b == &f->buf[0] ? &f->buf[1] : &f->buf[0];
    if (!o->busy) buf_free(o);
  }
  pixman_color_t clear = {0};
  pixman_image_t *src = pixman_image_create_solid_fill(&clear);
  pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, b->img, 0, 0, 0, 0, 0, 0, W, H);
  pixman_image_unref(src);
  Ctx c = {b->img, f->scale};
  f->paint(f, &c);
  f->dirty = false;
  /* Ahorro de bateria: comparar con el dibujo anterior por cuadros de 64 px. Si nada cambio no se manda nada
   * (labwc ni se entera); si cambio un pedazo, solo ese se sube a la GPU. */
  int ntx = (W + 63) / 64, nty = (H + 63) / 64, x0 = ntx, y0 = nty, x1 = -1, y1 = -1;
  bool full = f->force || !f->tiles || f->ntx != ntx || f->nty != nty;
  if (!f->tiles || f->ntx != ntx || f->nty != nty) {
    free(f->tiles);
    f->tiles = calloc((size_t)ntx * nty, sizeof *f->tiles);
    f->ntx = ntx; f->nty = nty;
  }
  const uint32_t *px = b->data;
  for (int ty = 0; ty < nty && f->tiles; ty++)
    for (int tx = 0; tx < ntx; tx++) {
      uint32_t h = 2166136261u;
      for (int y = ty * 64; y < MIN(H, ty * 64 + 64); y++) {
        const uint32_t *r = px + (size_t)y * W;
        for (int x = tx * 64; x < MIN(W, tx * 64 + 64); x++) h = (h ^ r[x]) * 16777619u;
      }
      uint32_t *t = &f->tiles[ty * ntx + tx];
      if (*t != h) { *t = h; x0 = MIN(x0, tx); x1 = MAX(x1, tx); y0 = MIN(y0, ty); y1 = MAX(y1, ty); }
    }
  f->force = false;
  if (!full && x1 < 0) return; /* identico a lo que ya se ve */
  wl_surface_set_buffer_scale(f->s, f->scale);
  wl_surface_attach(f->s, b->b, 0, 0);
  if (full || !f->tiles) wl_surface_damage_buffer(f->s, 0, 0, W, H);
  else wl_surface_damage_buffer(f->s, x0 * 64, y0 * 64, (x1 - x0 + 1) * 64, (y1 - y0 + 1) * 64);
  wl_surface_commit(f->s);
  b->busy = true;
}
void surf_dirty(Surf *f) { f->dirty = true; }

/* ---------- superficies ---------- */
static void ls_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
  Surf *f = d;
  zwlr_layer_surface_v1_ack_configure(ls, serial);
  bool changed = !f->configured || (int)w != f->w || (int)h != f->h;
  if (w) f->w = w;
  if (h) f->h = h;
  f->configured = true;
  if (f->on_configure) { if (changed) f->on_configure(f); else wl_surface_commit(f->s); }
  else { if (changed && f->on_resize) f->on_resize(f); f->dirty = true; f->force = true; }
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *ls) {
  Surf *f = d;
  if (f->closed) f->closed(f);
}
static const struct zwlr_layer_surface_v1_listener LS_EV = {ls_configure, ls_closed};

void surf_init(Surf *f) { memset(f, 0, sizeof *f); wl_list_init(&f->link); }

/* superficies sin pantalla fija (menu Inicio, avisos): usar la escala de la pantalla donde caen */
static void s_enter(void *d, struct wl_surface *s, struct wl_output *wo) {
  Surf *f = d;
  Output *o;
  wl_list_for_each(o, &G.outputs, link) if (o->wl == wo) {
    f->out = o;
    if (f->scale != o->scale) { f->scale = o->scale; f->dirty = true; f->force = true; }
  }
}
static void s_leave(void *d, struct wl_surface *s, struct wl_output *wo) {}
static const struct wl_surface_listener SURF_EV = {s_enter, s_leave};

static int out_scale(Output *o) {
  if (o) return o->scale;
  Output *x;
  int s = 1;
  wl_list_for_each(x, &G.outputs, link) { s = x->scale; break; }
  return s;
}
void surf_layer(Surf *f, Output *o, uint32_t layer, uint32_t anchor, int w, int h, int zone, const char *ns) {
  f->out = o;
  f->scale = out_scale(o);
  f->s = wl_compositor_create_surface(G.comp);
  wl_surface_add_listener(f->s, &SURF_EV, f);
  f->ls = zwlr_layer_shell_v1_get_layer_surface(G.layer, f->s, o ? o->wl : NULL, layer, ns);
  zwlr_layer_surface_v1_set_anchor(f->ls, anchor);
  zwlr_layer_surface_v1_set_size(f->ls, w, h);
  zwlr_layer_surface_v1_set_exclusive_zone(f->ls, zone);
  zwlr_layer_surface_v1_add_listener(f->ls, &LS_EV, f);
  f->w = w; f->h = h;
  wl_surface_commit(f->s);
  wl_list_remove(&f->link);
  wl_list_insert(&G.surfs, &f->link);
}
void surf_resize(Surf *f, int w, int h) {
  if (f->ls && (w != f->w || h != f->h)) {
    zwlr_layer_surface_v1_set_size(f->ls, w, h);
    f->configured = false;
    wl_surface_commit(f->s);
  }
}

static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
  Surf *f = d;
  xdg_surface_ack_configure(xs, serial);
  f->configured = true;
  f->dirty = true;
  f->force = true;
}
static const struct xdg_surface_listener XS_EV = {xs_configure};
static void xp_configure(void *d, struct xdg_popup *p, int32_t x, int32_t y, int32_t w, int32_t h) {
  Surf *f = d;
  if (w > 0) f->w = w;
  if (h > 0) f->h = h;
}
static void xp_done(void *d, struct xdg_popup *p) {
  Surf *f = d;
  if (f->closed) f->closed(f);
}
static void xp_repositioned(void *d, struct xdg_popup *p, uint32_t t) {}
static struct xdg_positioner *bar_positioner(int ax, int ay, int aw, int ah, int w, int h, bool up);
/* mismo lugar, otro alto (una lista que se despliega); sin soporte se queda como esta y se desplaza */
bool surf_popup_resize(Surf *f, int ax, int ay, int aw, int ah, int w, int h, bool up) {
  if (!f->xp || xdg_popup_get_version(f->xp) < 3) return false;
  if (w == f->w && h == f->h) return true;
  struct xdg_positioner *p = bar_positioner(ax, ay, aw, ah, w, h, up);
  xdg_popup_reposition(f->xp, p, 0);
  xdg_positioner_destroy(p);
  return true;
}
static const struct xdg_popup_listener XP_EV = {xp_configure, xp_done, xp_repositioned};

static struct xdg_positioner *bar_positioner(int ax, int ay, int aw, int ah, int w, int h, bool up) {
  struct xdg_positioner *p = xdg_wm_base_create_positioner(G.wm);
  xdg_positioner_set_size(p, w, h);
  xdg_positioner_set_anchor_rect(p, ax, ay, MAX(aw, 1), MAX(ah, 1));
  xdg_positioner_set_anchor(p, up ? XDG_POSITIONER_ANCHOR_TOP_LEFT : XDG_POSITIONER_ANCHOR_BOTTOM_LEFT);
  xdg_positioner_set_gravity(p, up ? XDG_POSITIONER_GRAVITY_TOP_RIGHT : XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
  xdg_positioner_set_constraint_adjustment(p, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y |
                                                  XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
  return p;
}
void surf_popup(Surf *f, Surf *parent, int ax, int ay, int aw, int ah, int w, int h, bool up) {
  f->out = parent->out;
  f->scale = parent->scale;
  f->w = w; f->h = h;
  f->s = wl_compositor_create_surface(G.comp);
  wl_surface_set_user_data(f->s, f);
  f->xs = xdg_wm_base_get_xdg_surface(G.wm, f->s);
  xdg_surface_add_listener(f->xs, &XS_EV, f);
  struct xdg_positioner *p = bar_positioner(ax, ay, aw, ah, w, h, up);
  f->xp = xdg_surface_get_popup(f->xs, NULL, p);
  xdg_positioner_destroy(p);
  xdg_popup_add_listener(f->xp, &XP_EV, f);
  zwlr_layer_surface_v1_get_popup(parent->ls, f->xp);
  xdg_popup_grab(f->xp, G.seat, G.serial);
  wl_surface_commit(f->s);
  wl_list_remove(&f->link);
  wl_list_insert(&G.surfs, &f->link);
}

/* submenu: popup hijo de otro popup, a la derecha del renglon (a la izquierda si no cabe) */
void surf_subpopup(Surf *f, Surf *parent, int ax, int ay, int aw, int ah, int w, int h) {
  f->out = parent->out;
  f->scale = parent->scale;
  f->w = w; f->h = h;
  f->s = wl_compositor_create_surface(G.comp);
  wl_surface_set_user_data(f->s, f);
  f->xs = xdg_wm_base_get_xdg_surface(G.wm, f->s);
  xdg_surface_add_listener(f->xs, &XS_EV, f);
  struct xdg_positioner *p = xdg_wm_base_create_positioner(G.wm);
  xdg_positioner_set_size(p, w, h);
  xdg_positioner_set_anchor_rect(p, ax, ay, MAX(aw, 1), MAX(ah, 1));
  xdg_positioner_set_anchor(p, XDG_POSITIONER_ANCHOR_TOP_RIGHT);
  xdg_positioner_set_gravity(p, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
  xdg_positioner_set_constraint_adjustment(p, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
  f->xp = xdg_surface_get_popup(f->xs, parent->xs, p);
  xdg_positioner_destroy(p);
  xdg_popup_add_listener(f->xp, &XP_EV, f);
  wl_surface_commit(f->s);
  wl_list_remove(&f->link);
  wl_list_insert(&G.surfs, &f->link);
}

void surf_destroy(Surf *f) {
  if (G.focus == f) G.focus = NULL;
  wl_list_remove(&f->link);
  wl_list_init(&f->link);
  if (f->xp) xdg_popup_destroy(f->xp);
  if (f->xs) xdg_surface_destroy(f->xs);
  if (f->ls) zwlr_layer_surface_v1_destroy(f->ls);
  if (f->s) wl_surface_destroy(f->s);
  buf_free(&f->buf[0]);
  buf_free(&f->buf[1]);
  free(f->tiles);
  f->tiles = NULL;
  f->xp = NULL; f->xs = NULL; f->ls = NULL; f->s = NULL;
  f->configured = false;
}

/* ---------- teclado: solo mientras un panel pide escribir (contrasena Wi-Fi) ---------- */
static struct wl_keyboard *kbd;
static struct xkb_context *xkb_ctx;
static struct xkb_keymap *xkb_map;
static struct xkb_state *xkb_st;
static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) {
  if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
  char *m = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (m == MAP_FAILED) return;
  if (!xkb_ctx) xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  struct xkb_keymap *km = xkb_ctx ? xkb_keymap_new_from_string(xkb_ctx, m, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
  munmap(m, size);
  if (!km) return;
  if (xkb_st) xkb_state_unref(xkb_st);
  if (xkb_map) xkb_keymap_unref(xkb_map);
  xkb_map = km;
  xkb_st = xkb_state_new(km);
}
static int rep_rate = 25, rep_delay = 600;
static uint32_t rep_key;
static sd_event_source *rep_timer;
static void key_dispatch(uint32_t key) {
  if (!xkb_st) return;
  char u[16] = "";
  xkb_keysym_t sym = xkb_state_key_get_one_sym(xkb_st, key + 8);
  xkb_state_key_get_utf8(xkb_st, key + 8, u, sizeof u);
  if (snip_open()) snip_key(sym);
  else if (launcher_open()) launcher_key(sym, u);
  else if (menu_is_open()) menu_key(sym);
  else if (desk_key(sym, u)) {}
  else pane_key(sym, u);
}
static void rep_stop(void) {
  if (rep_timer) { sd_event_source_disable_unref(rep_timer); rep_timer = NULL; }
  rep_key = 0;
}
static int rep_fire(sd_event_source *s, uint64_t t, void *u) {
  if (!rep_key || !kbd) { rep_stop(); return 0; }
  key_dispatch(rep_key);
  uint64_t now;
  sd_event_now(G.ev, CLOCK_MONOTONIC, &now);
  sd_event_source_set_time(s, now + 1000000 / MAX(1, rep_rate));
  sd_event_source_set_enabled(s, SD_EVENT_ON);
  return 0;
}
bool kb_ctrl(void) { return xkb_st && xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0; }
bool kb_shift(void) { return xkb_st && xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0; }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) { desk_kfocus(s, true); }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
  rep_stop();
  launcher_focus_lost(s);
  desk_kfocus(s, false);
}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
  if (state != WL_KEYBOARD_KEY_STATE_PRESSED) { if (key == rep_key) rep_stop(); return; }
  if (!xkb_st) return;
  rep_stop();
  key_dispatch(key);
  if (kbd && xkb_map && xkb_keymap_key_repeats(xkb_map, key + 8) && rep_rate > 0) {
    rep_key = key;
    rep_timer = timer_after(rep_delay, rep_fire, NULL);
  }
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
  if (xkb_st) xkb_state_update_mask(xkb_st, dep, lat, lock, 0, 0, group);
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) { rep_rate = rate; rep_delay = delay; }
static const struct wl_keyboard_listener K_EV = {k_keymap, k_enter, k_leave, k_key, k_mods, k_repeat};
static bool want_kb, has_kb; /* has_kb: el asiento tiene teclado (en sesiones sin teclado pedirlo es un error) */
static void kb_bind(void) {
  if (kbd || !G.seat || !has_kb) return;
  kbd = wl_seat_get_keyboard(G.seat);
  wl_keyboard_add_listener(kbd, &K_EV, NULL);
}
void kb_acquire(void) {
  want_kb = true;
  kb_bind();
}
void kb_release(void) {
  if (launcher_open() || snip_open() || pane_open() || menu_is_open() || desk_wants_kb()) return; /* otro lo sigue usando */
  want_kb = false;
  rep_stop();
  if (kbd) { wl_keyboard_release(kbd); kbd = NULL; }
  if (xkb_st) { xkb_state_unref(xkb_st); xkb_st = NULL; }
  if (xkb_map) { xkb_keymap_unref(xkb_map); xkb_map = NULL; }
  if (xkb_ctx) { xkb_context_unref(xkb_ctx); xkb_ctx = NULL; }
}

/* ---------- puntero ---------- */
static int dir_acc;
static uint32_t enter_serial;
/* cambiar la forma del puntero mientras esta encima (bordes para cambiar el tamano del Inicio) */
void surf_cursor(Surf *f, int shape) {
  if (f->cursor == shape) return;
  f->cursor = shape;
  if (G.cursor_dev && G.focus == f) wp_cursor_shape_device_v1_set_shape(G.cursor_dev, enter_serial, shape ? shape : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
}
static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
  enter_serial = serial;
  G.focus = s ? wl_surface_get_user_data(s) : NULL;
  G.px = wl_fixed_to_int(x); G.py = wl_fixed_to_int(y);
  if (G.cursor_dev) wp_cursor_shape_device_v1_set_shape(G.cursor_dev, serial, G.focus && G.focus->cursor ? G.focus->cursor : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
  if (G.focus && G.focus->motion) G.focus->motion(G.focus, G.px, G.py);
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
  Surf *f = s ? wl_surface_get_user_data(s) : NULL;
  if (f && f->leave) f->leave(f);
  if (G.focus == f) G.focus = NULL;
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
  G.px = wl_fixed_to_int(x); G.py = wl_fixed_to_int(y);
  if (G.focus && G.focus->motion) G.focus->motion(G.focus, G.px, G.py);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
  G.serial = serial;
  if (state == WL_POINTER_BUTTON_STATE_PRESSED && G.focus && G.focus->press) G.focus->press(G.focus, G.px, G.py, button, serial);
  else if (state == WL_POINTER_BUTTON_STATE_RELEASED && G.focus && G.focus->release) G.focus->release(G.focus, G.px, G.py, button);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
  if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
  dir_acc += wl_fixed_to_int(v);
  while (abs(dir_acc) >= 10) {
    int dir = dir_acc > 0 ? 1 : -1;
    dir_acc -= dir * 10;
    if (G.focus && G.focus->scroll) G.focus->scroll(G.focus, G.px, G.py, dir);
  }
}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_source(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { dir_acc = 0; }
static void p_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener P_EV = {p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_source, p_stop, p_discrete};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
  has_kb = caps & WL_SEAT_CAPABILITY_KEYBOARD;
  if (has_kb && want_kb) kb_bind();
  else if (!has_kb && kbd) { rep_stop(); wl_keyboard_release(kbd); kbd = NULL; }
  bool has = caps & WL_SEAT_CAPABILITY_POINTER;
  if (has && !G.pointer) {
    G.pointer = wl_seat_get_pointer(s);
    wl_pointer_add_listener(G.pointer, &P_EV, NULL);
    if (G.cursor) G.cursor_dev = wp_cursor_shape_manager_v1_get_pointer(G.cursor, G.pointer);
  } else if (!has && G.pointer) {
    if (G.cursor_dev) wp_cursor_shape_device_v1_destroy(G.cursor_dev);
    wl_pointer_release(G.pointer);
    G.pointer = NULL; G.cursor_dev = NULL;
  }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener SEAT_EV = {seat_caps, seat_name};

/* ---------- arrastrar y soltar: solo para saber sobre que boton de la barra pasa el archivo ---------- */
static struct wl_data_offer *dnd_offer, *new_offer;
static Surf *dnd_surf;
static void dnd_drop_offer(void) {
  if (dnd_offer) wl_data_offer_destroy(dnd_offer);
  dnd_offer = NULL; dnd_surf = NULL;
  bar_dnd_end();
}
static void dd_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *o) {
  if (new_offer) wl_data_offer_destroy(new_offer); /* nunca se uso */
  new_offer = o;
}
static void dd_enter(void *d, struct wl_data_device *dd, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o) {
  dnd_drop_offer();
  dnd_offer = o;
  if (o == new_offer) new_offer = NULL;
  dnd_surf = s ? wl_surface_get_user_data(s) : NULL;
  if (dnd_surf && dnd_surf->data) bar_dnd_motion(dnd_surf, wl_fixed_to_int(x), wl_fixed_to_int(y));
}
static void dd_leave(void *d, struct wl_data_device *dd) { dnd_drop_offer(); }
static void dd_motion(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
  if (dnd_surf && dnd_surf->data) bar_dnd_motion(dnd_surf, wl_fixed_to_int(x), wl_fixed_to_int(y));
}
static void dd_drop(void *d, struct wl_data_device *dd) { dnd_drop_offer(); }
static void dd_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *o) { /* portapapeles: no nos interesa */
  if (o && o == new_offer) { wl_data_offer_destroy(o); new_offer = NULL; }
}
static const struct wl_data_device_listener DD_EV = {dd_offer, dd_enter, dd_leave, dd_motion, dd_drop, dd_selection};

/* ---------- pantallas ---------- */
static void o_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t t) {}
static void o_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {}
static void o_done(void *d, struct wl_output *wo) {
  Output *o = d;
  if (!o->wall.s) wall_create(o);
  screens_changed();
  if (!o->bar.s) bar_create(o);
  else if (o->bar.scale != o->scale) {
    o->bar.scale = o->scale; o->bar.dirty = true;
    o->wall.scale = o->scale;
    if (o->wall.on_configure) o->wall.on_configure(&o->wall);
  }
}
static void o_scale(void *d, struct wl_output *wo, int32_t s) { ((Output *)d)->scale = s; }
static void o_name(void *d, struct wl_output *o, const char *n) { snprintf(((Output *)d)->conn, sizeof ((Output *)d)->conn, "%s", n); }
static void o_desc(void *d, struct wl_output *o, const char *n) {}
static const struct wl_output_listener OUT_EV = {o_geometry, o_mode, o_done, o_scale, o_name, o_desc};

static void shm_format(void *d, struct wl_shm *s, uint32_t f) { if (f == WL_SHM_FORMAT_RGB565) G.rgb565 = true; }
static const struct wl_shm_listener SHM_EV = {shm_format};

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }
static const struct xdg_wm_base_listener WM_EV = {wm_ping};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
#define IS(x) !strcmp(iface, x##_interface.name)
#define BIND(x, v) wl_registry_bind(r, name, &x##_interface, MIN(ver, v))
  if (IS(wl_compositor)) G.comp = BIND(wl_compositor, 4);
  else if (IS(wl_shm)) { G.shm = BIND(wl_shm, 1); wl_shm_add_listener(G.shm, &SHM_EV, NULL); }
  else if (IS(zwlr_layer_shell_v1)) G.layer = BIND(zwlr_layer_shell_v1, 4);
  else if (IS(xdg_wm_base)) { G.wm = BIND(xdg_wm_base, 3); /* 3: un popup puede cambiar de tamano (reposition) */ xdg_wm_base_add_listener(G.wm, &WM_EV, NULL); }
  else if (IS(wp_viewporter)) G.vp = BIND(wp_viewporter, 1);
  else if (IS(zwlr_foreign_toplevel_manager_v1)) G.ftm = BIND(zwlr_foreign_toplevel_manager_v1, 3);
  else if (IS(wp_cursor_shape_manager_v1)) G.cursor = BIND(wp_cursor_shape_manager_v1, 1);
  else if (IS(ext_idle_notifier_v1)) G.idle = BIND(ext_idle_notifier_v1, 1);
  else if (IS(ext_data_control_manager_v1)) G.dctl = BIND(ext_data_control_manager_v1, 1);
  else if (IS(wl_data_device_manager)) G.ddm = BIND(wl_data_device_manager, 3);
  else if (IS(wl_seat) && !G.seat) { G.seat = BIND(wl_seat, 7); wl_seat_add_listener(G.seat, &SEAT_EV, NULL); }
  else if (IS(wl_output)) {
    Output *o = calloc(1, sizeof *o);
    o->name = name; o->scale = 1;
    surf_init(&o->bar); surf_init(&o->wall);
    o->wl = BIND(wl_output, 4);
    wl_output_add_listener(o->wl, &OUT_EV, o);
    wl_list_insert(G.outputs.prev, &o->link);
  }
}
static void global_remove(void *d, struct wl_registry *r, uint32_t name) {
  Output *o, *t;
  wl_list_for_each_safe(o, t, &G.outputs, link) if (o->name == name) {
    /* cerrar lo abierto antes de destruir la barra de la que cuelga */
    menu_close();
    pane_close();
    launcher_close();
    snip_close();
    bar_destroy(o);
    desk_output_gone(o);
    if (o->wall.data) wp_viewport_destroy(o->wall.data);
    surf_destroy(&o->wall);
    wl_output_release(o->wl);
    Surf *f;
    wl_list_for_each(f, &G.surfs, link) if (f->out == o) f->out = NULL;
    wl_list_remove(&o->link);
    free(o);
    screens_changed();
    desk_screen(); /* los iconos pasan a otra pantalla */
  }
}
static const struct wl_registry_listener REG_EV = {global, global_remove};

void bar_dirty_all(void) {
  Output *o;
  wl_list_for_each(o, &G.outputs, link) o->bar.dirty = true;
}

/* ---------- bucle ---------- */
static int on_wayland(sd_event_source *s, int fd, uint32_t ev, void *u) {
  /* error de protocolo = fallo nuestro: salir con 1 para que el vigilante reabra; compositor cerrado = 0 */
  if ((ev & (EPOLLERR | EPOLLHUP)) || wl_display_dispatch(G.dpy) < 0) sd_event_exit(G.ev, wl_display_get_error(G.dpy) == EPROTO);
  return 0;
}
/* Tras 3 s sin dibujar nada se sueltan los buffers que labwc ya copio (lo que se ve queda en labwc):
 * la barra, los iconos y lo que este abierto no guardan dos copias de si mismos mientras no cambian. */
static sd_event_source *trim_t;
static uint64_t last_draw;
static int trim_fire(sd_event_source *s, uint64_t t, void *u) {
  uint64_t now;
  sd_event_now(G.ev, CLOCK_MONOTONIC, &now);
  if (now - last_draw < 3000000) { /* se dibujo hace poco: esperar */
    sd_event_source_set_time(s, last_draw + 3000000);
    sd_event_source_set_enabled(s, SD_EVENT_ONESHOT);
    return 0;
  }
  sd_event_source_unref(s);
  trim_t = NULL;
  Surf *f;
  wl_list_for_each(f, &G.surfs, link) if (!f->dirty)
    for (int i = 0; i < 2; i++) if (f->buf[i].b && !f->buf[i].busy) buf_free(&f->buf[i]);
  malloc_trim(0);
  return 0;
}
static int on_post(sd_event_source *s, void *u) {
  wl_display_dispatch_pending(G.dpy);
  Surf *f;
  bool drew = false;
  wl_list_for_each(f, &G.surfs, link) if (f->dirty) { surf_render(f); drew = true; }
  if (drew) {
    sd_event_now(G.ev, CLOCK_MONOTONIC, &last_draw);
    if (!trim_t) trim_t = timer_after(3000, trim_fire, NULL);
  }
  if (wl_display_flush(G.dpy) < 0 && errno != EAGAIN) sd_event_exit(G.ev, 0);
  return 0;
}
/* la barra despierta al cambiar el minuto; cada segundo solo si hay que vigilar el idioma del teclado */
static sd_event_source *tick;
static uint64_t next_tick(void) {
  uint64_t now;
  sd_event_now(G.ev, CLOCK_REALTIME, &now);
  uint64_t step = bar_needs_seconds() ? 1000000 : 60000000;
  return (now / step + 1) * step;
}
static int on_tick(sd_event_source *s, uint64_t t, void *u) {
  bar_tick();
  sd_event_source_set_time(s, next_tick());
  sd_event_source_set_enabled(s, SD_EVENT_ON);
  return 0;
}
void tick_now(void) {
  if (!tick) return;
  bar_tick();
  sd_event_source_set_time(tick, next_tick());
  sd_event_source_set_enabled(tick, SD_EVENT_ON);
}
static int on_runtime(sd_event_source *s, const struct inotify_event *e, void *u) {
  if (e->len && !strcmp(e->name, "labwc-bar-up")) bar_flag_changed();
  return 0;
}
static int on_config(sd_event_source *s, const struct inotify_event *e, void *u) {
  if (e->len && !strcmp(e->name, "wallpaper")) wall_reload();
  if (e->len && !strcmp(e->name, "settings.ini")) { settings_load(); tick_now(); }
  return 0;
}
static int on_quit(sd_event_source *s, const struct signalfd_siginfo *si, void *u) {
  sd_event_exit(G.ev, 0);
  return 0;
}

/* Vigilante: si el proceso falla se vuelve a abrir en 1 s; termina con la sesion (salida 0).
 * Es solo un fork que espera: no carga nada mas. */
static pid_t child;
static void forward(int sig) { if (child > 0) kill(child, sig); _exit(0); }
static void supervise(void) {
  if (getenv("LABWC_SHELL_NO_RESTART")) return;
  signal(SIGTERM, forward); signal(SIGINT, forward); signal(SIGHUP, forward);
  for (int fast = 0;;) {
    time_t t0 = time(NULL);
    child = fork();
    if (child == 0) { signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGHUP, SIG_DFL); return; }
    if (child < 0) return;
    int st;
    while (waitpid(child, &st, 0) < 0 && errno == EINTR);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0) _exit(0);
    fast = time(NULL) - t0 < 5 ? fast + 1 : 0;
    if (fast >= 10) _exit(1); /* falla al arrancar una y otra vez: no insistir */
    sleep(1);
  }
}

int main(void) {
  supervise();
  const char *h = getenv("HOME"), *rt = getenv("XDG_RUNTIME_DIR"), *c = getenv("XDG_CONFIG_HOME");
  G.home = strdup(h ? h : "/");
  G.rt = strdup(rt ? rt : "/tmp");
  G.cfg = c && *c ? path_join(c, "labwc") : path_join(G.home, ".config/labwc");
  wl_list_init(&G.outputs);
  wl_list_init(&G.surfs);
  sigset_t m;
  sigemptyset(&m);
  sigaddset(&m, SIGCHLD); sigaddset(&m, SIGTERM); sigaddset(&m, SIGINT); sigaddset(&m, SIGHUP);
  sigprocmask(SIG_BLOCK, &m, NULL);
  signal(SIGPIPE, SIG_IGN);
  mallopt(M_ARENA_MAX, 1);
  mallopt(M_TRIM_THRESHOLD, 128 * 1024);
  mallopt(M_MMAP_THRESHOLD, 64 * 1024); /* lo grande (imagenes, buffers) vuelve al sistema al liberarlo */

  G.dpy = wl_display_connect(NULL);
  if (!G.dpy) { fprintf(stderr, "labwc-shell: no Wayland display\n"); return 0; }
  sd_event_default(&G.ev);
  G.reg = wl_display_get_registry(G.dpy);
  wl_registry_add_listener(G.reg, &REG_EV, NULL);
  wl_display_roundtrip(G.dpy);
  if (!G.comp || !G.shm || !G.layer || !G.wm) { fprintf(stderr, "labwc-shell: compositor without layer-shell\n"); return 1; }
  settings_load();
  draw_init();
  if (sd_bus_open_user(&G.user) >= 0) sd_bus_attach_event(G.user, G.ev, 0);
  if (sd_bus_open_system(&G.sys) >= 0) sd_bus_attach_event(G.sys, G.ev, 0);

  if (G.ddm && G.seat) wl_data_device_add_listener(wl_data_device_manager_get_data_device(G.ddm, G.seat), &DD_EV, NULL);
  tasks_init();
  if (G.user) { notify_init(); tray_init(); }
  if (G.sys) mount_init();
  idle_init();
  clip_init();
  screens_init();
  desk_init();
  wl_display_roundtrip(G.dpy); /* pantallas: crea barra y fondo en cada una */

  sd_event_add_io(G.ev, NULL, wl_display_get_fd(G.dpy), EPOLLIN, on_wayland, NULL);
  sd_event_add_post(G.ev, NULL, on_post, NULL);
  sd_event_add_time(G.ev, &tick, CLOCK_REALTIME, next_tick(), 250000, on_tick, NULL); /* hasta 0.25 s tarde: deja juntar despertares */
  sd_event_source_set_enabled(tick, SD_EVENT_ON);
  sd_event_add_signal(G.ev, NULL, SIGCHLD, on_sigchld, NULL);
  fifo_init();
  sd_event_add_signal(G.ev, NULL, SIGTERM, on_quit, NULL);
  sd_event_add_signal(G.ev, NULL, SIGINT, on_quit, NULL);
  sd_event_add_signal(G.ev, NULL, SIGHUP, on_quit, NULL);
  sd_event_add_inotify(G.ev, NULL, G.rt, IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_CLOSE_WRITE, on_runtime, NULL);
  sd_event_add_inotify(G.ev, NULL, G.cfg, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE, on_config, NULL);
  bar_tick();
  malloc_trim(0);
  return sd_event_loop(G.ev) != 0;
}
