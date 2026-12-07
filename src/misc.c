/* Fondo de pantalla, bloqueo/suspension por inactividad y guardado del portapapeles */
#include "shell.h"
#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/mman.h>
#include <unistd.h>

/* ---------- fondo ----------
 * Color: buffer de 1x1 estirado (casi 0 memoria). Imagen: se decodifica, se escala y el
 * buffer se libera en cuanto el compositor lo suelta. La imagen va en 16 bits con tramado: se ve
 * practicamente igual y la textura que guarda el compositor ocupa la mitad. Los clics pasan a labwc. */
typedef struct { void *data; size_t size; } Shm;
static void released(void *p, struct wl_buffer *b) {
  Shm *s = p;
  munmap(s->data, s->size);
  free(s);
  wl_buffer_destroy(b);
}
static const struct wl_buffer_listener REL = {released};
static struct wl_buffer *one_shot(int w, int h, bool half, uint32_t **px) {
  int stride = half ? (w * 2 + 3) & ~3 : w * 4;
  size_t size = (size_t)stride * h;
  int fd = memfd_create("wallpaper", MFD_CLOEXEC);
  if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); return NULL; }
  void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (data == MAP_FAILED) { close(fd); return NULL; }
  struct wl_shm_pool *pool = wl_shm_create_pool(G.shm, fd, size);
  struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, half ? WL_SHM_FORMAT_RGB565 : WL_SHM_FORMAT_XRGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);
  Shm *s = malloc(sizeof *s);
  s->data = data; s->size = size;
  wl_buffer_add_listener(b, &REL, s);
  *px = data;
  return b;
}
static uint32_t parse_color(const char *s) {
  unsigned v;
  if (s && *s == '#' && strlen(s) >= 7 && sscanf(s + 1, "%6x", &v) == 1) return v;
  return 0x24344d;
}
static void wall_draw(Surf *f) {
  if (!f->configured || !f->w || !f->h) return;
  char *p = path_join(G.cfg, "wallpaper"), *s = read_file(p, NULL);
  free(p);
  if (s) { char *e = s + strlen(s); while (e > s && (e[-1] == '\n' || e[-1] == ' ' || e[-1] == '\r')) *--e = 0; }
  int sc = f->out ? f->out->scale : 1, W = f->w * sc, H = f->h * sc;
  uint32_t *px;
  struct wl_buffer *b = NULL;
  bool half = G.rgb565;
  if (s && *s && *s != '#' && (b = one_shot(W, H, half, &px))) {
    pixman_image_t *dst = pixman_image_create_bits(half ? PIXMAN_r5g6b5 : PIXMAN_x8r8g8b8, W, H, px, half ? (W * 2 + 3) & ~3 : W * 4);
    if (half) pixman_image_set_dither(dst, PIXMAN_DITHER_ORDERED_BLUE_NOISE_64); /* sin franjas en los degradados */
    bool ok = image_cover(s, dst);
    pixman_image_unref(dst);
    if (!ok) { released(wl_buffer_get_user_data(b), b); b = NULL; }
  }
  if (!b && (b = one_shot(1, 1, false, &px))) *px = parse_color(s);
  free(s);
  malloc_trim(0); /* devolver la memoria de decodificar la imagen */
  desk_screen(); /* ya se sabe el tamano de la pantalla */
  if (!b) return;
  if (f->data) wp_viewport_set_destination(f->data, f->w, f->h);
  wl_surface_attach(f->s, b, 0, 0);
  wl_surface_damage_buffer(f->s, 0, 0, INT32_MAX, INT32_MAX);
  wl_surface_commit(f->s);
}
void wall_create(Output *o) {
  Surf *f = &o->wall;
  f->on_configure = wall_draw;
  surf_layer(f, o, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, 15, 0, 0, -1, "wallpaper");
  struct wl_region *none = wl_compositor_create_region(G.comp);
  wl_surface_set_input_region(f->s, none); /* los clics llegan a labwc */
  wl_region_destroy(none);
  if (G.vp) f->data = wp_viewporter_get_viewport(G.vp, f->s);
  wl_surface_commit(f->s);
}
void wall_reload(void) {
  Output *o;
  wl_list_for_each(o, &G.outputs, link) if (o->wall.configured) wall_draw(&o->wall);
}

/* ---------- inactividad: bloquear a los 10 min, suspender a los 30 ----------
 * Los videos lo impiden (idle-inhibit, org.freedesktop.ScreenSaver o un reproductor MPRIS sonando). Antes de suspender se bloquea siempre. */
/* el script "lock" arma swaylock con el fondo y el reloj de Settings */
static pid_t lock_spawn(void) {
  char *p = path_join(G.cfg, "lock");
  const char *v[] = {p, NULL};
  pid_t r = spawn(v, -1);
  free(p);
  return r;
}
static int sleep_fd = -1;
static void lock(void) {
  if (!proc_running("swaylock")) lock_spawn();
}
/* ¿Hay algo reproduciendose? Apps que piden no bloquear (org.freedesktop.ScreenSaver) o un reproductor
 * MPRIS en "Playing" (Firefox, Chrome, mpv, Spotify...). Solo se pregunta al cumplirse el tiempo. */
typedef struct Hold { struct Hold *next; uint32_t cookie; char *owner; } Hold;
static Hold *holds;
static uint32_t next_cookie = 1;
static bool media_playing(void) {
  if (holds) return true;
  if (!G.user) return false;
  char **names = NULL;
  bool playing = false;
  if (sd_bus_list_names(G.user, &names, NULL) < 0) return false;
  for (char **n = names; n && *n; n++) {
    if (!playing && !strncmp(*n, "org.mpris.MediaPlayer2.", 23) && strcmp(*n, "org.mpris.MediaPlayer2.playerctld")) {
      char *st = NULL;
      if (sd_bus_get_property_string(G.user, *n, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", "PlaybackStatus", NULL, &st) >= 0)
        playing = st && !strcmp(st, "Playing");
      free(st);
    }
    free(*n);
  }
  free(names);
  return playing;
}
static int m_inhibit(sd_bus_message *m, void *u, sd_bus_error *e) {
  Hold *h = calloc(1, sizeof *h);
  h->cookie = next_cookie++;
  h->owner = strdup(sd_bus_message_get_sender(m) ? sd_bus_message_get_sender(m) : "");
  h->next = holds; holds = h;
  return sd_bus_reply_method_return(m, "u", h->cookie);
}
static void hold_drop(bool (*match)(Hold *, const void *), const void *k) {
  for (Hold **p = &holds; *p;)
    if (match(*p, k)) { Hold *h = *p; *p = h->next; free(h->owner); free(h); }
    else p = &(*p)->next;
}
static bool by_cookie(Hold *h, const void *k) { return h->cookie == *(const uint32_t *)k; }
static bool by_owner(Hold *h, const void *k) { return !strcmp(h->owner, k); }
static int m_uninhibit(sd_bus_message *m, void *u, sd_bus_error *e) {
  uint32_t c = 0;
  sd_bus_message_read(m, "u", &c);
  hold_drop(by_cookie, &c);
  return sd_bus_reply_method_return(m, "");
}
static int name_gone(sd_bus_message *m, void *u, sd_bus_error *e) { /* la app se cerro sin avisar */
  const char *n = NULL, *old = NULL, *nw = NULL;
  if (holds && sd_bus_message_read(m, "sss", &n, &old, &nw) > 0 && nw && !*nw) hold_drop(by_owner, n);
  return 0;
}
static const sd_bus_vtable SS_VT[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Inhibit", "ss", "u", m_inhibit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("UnInhibit", "u", "", m_uninhibit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};
static void screensaver_init(void) {
  if (!G.user) return;
  sd_bus_add_object_vtable(G.user, NULL, "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", SS_VT, NULL);
  sd_bus_add_object_vtable(G.user, NULL, "/ScreenSaver", "org.freedesktop.ScreenSaver", SS_VT, NULL);
  sd_bus_request_name_async(G.user, NULL, "org.freedesktop.ScreenSaver", 0, NULL, NULL);
  sd_bus_match_signal(G.user, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged", name_gone, NULL);
}

/* tiempo cumplido mientras algo se reproduce: no bloquear y volver a mirar cada minuto */
static sd_event_source *recheck[2];
/* suspender (y luego hibernar si se eligio en Settings), hibernar o apagar, por logind */
static int can_hib = -1, can_sth = -1;
static bool logind_can(const char *m) {
  sd_bus_message *r = NULL;
  const char *v = NULL;
  bool ok = G.sys && sd_bus_call_method(G.sys, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", m, NULL, &r, "") >= 0 &&
            sd_bus_message_read(r, "s", &v) > 0 && !strcmp(v, "yes");
  sd_bus_message_unref(r);
  return ok;
}
bool can_hibernate(void) {
  if (can_hib < 0) can_hib = logind_can("CanHibernate");
  return can_hib;
}
void power_do(const char *what) {
  const char *m = !strcmp(what, "hibernate") ? "Hibernate" : !strcmp(what, "poweroff") ? "PowerOff" : "Suspend";
  if (!strcmp(m, "Suspend") && S.hib_after > 0) {
    if (can_sth < 0) can_sth = logind_can("CanSuspendThenHibernate");
    if (can_sth) m = "SuspendThenHibernate";
  }
  if (!strcmp(m, "Hibernate") && !can_hibernate()) m = "Suspend";
  if (G.sys) sd_bus_call_method_async(G.sys, NULL, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", m, NULL, NULL, "b", 0);
}
static void idle_act(int which) {
  if (which) power_do("suspend");
  else lock();
}
static int idle_recheck(sd_event_source *s, uint64_t t, void *u) {
  int which = (int)(intptr_t)u;
  sd_event_source_unref(s);
  recheck[which] = NULL;
  if (media_playing()) recheck[which] = timer_after(60000, idle_recheck, u);
  else idle_act(which);
  return 0;
}
static void idled(void *d, struct ext_idle_notification_v1 *n) {
  int which = d != NULL;
  if (recheck[which]) return;
  if (media_playing()) recheck[which] = timer_after(60000, idle_recheck, d);
  else idle_act(which);
}
static void resumed(void *d, struct ext_idle_notification_v1 *n) {
  int which = d != NULL;
  if (recheck[which]) { sd_event_source_disable_unref(recheck[which]); recheck[which] = NULL; }
}
static const struct ext_idle_notification_v1_listener IDLE_EV = {idled, resumed};

static void take_inhibitor(void) {
  if (sleep_fd >= 0 || !G.sys) return;
  sd_bus_message *r = NULL;
  int fd;
  if (sd_bus_call_method(G.sys, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Inhibit", NULL, &r, "ssss",
                         "sleep", "labwc", "Lock the screen before sleep", "delay") >= 0 &&
      sd_bus_message_read(r, "h", &fd) > 0)
    sleep_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
  sd_bus_message_unref(r);
}
static void release_inhibitor(void) {
  if (sleep_fd >= 0) close(sleep_fd);
  sleep_fd = -1;
}
static void locked(int st, void *u) { release_inhibitor(); } /* swaylock -f sale cuando ya bloqueo */
static int lock_timeout(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  release_inhibitor();
  return 0;
}
static int prepare_sleep(sd_bus_message *m, void *u, sd_bus_error *e) {
  int start = 0;
  sd_bus_message_read(m, "b", &start);
  if (!start) { take_inhibitor(); return 0; }
  if (proc_running("swaylock")) { release_inhibitor(); return 0; }
  wait_child(lock_spawn(), locked, NULL);
  timer_after(3000, lock_timeout, NULL);
  return 0;
}
static int lock_signal(sd_bus_message *m, void *u, sd_bus_error *e) {
  lock();
  return 0;
}
/* oscurecer antes de bloquear, como Windows 10: brillo al 30 % y se devuelve al tocar algo */
static bool dimmed;
static void undim(void) {
  if (!dimmed) return;
  dimmed = false;
  const char *v[] = {"brightnessctl", "-q", "-r", NULL};
  spawn(v, -1);
}
static void dim_idled(void *d, struct ext_idle_notification_v1 *n) {
  if (dimmed || media_playing()) return;
  DIR *dir = opendir("/sys/class/backlight");
  struct dirent *e;
  long cur = -1;
  while (dir && (e = readdir(dir))) {
    if (e->d_name[0] == '.') continue;
    char p[300];
    snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", e->d_name);
    FILE *f = fopen(p, "re");
    if (f) { if (fscanf(f, "%ld", &cur) != 1) cur = -1; fclose(f); }
    break;
  }
  if (dir) closedir(dir);
  if (cur <= 1) return; /* sin pantalla de laptop o ya al minimo */
  char t[24];
  snprintf(t, sizeof t, "%ld", MAX(1, cur * 3 / 10));
  const char *v[] = {"brightnessctl", "-q", "-s", "set", t, NULL};
  if (spawn(v, -1) > 0) dimmed = true;
}
static void dim_resumed(void *d, struct ext_idle_notification_v1 *n) { undim(); }
static const struct ext_idle_notification_v1_listener DIM_EV = {dim_idled, dim_resumed};
static struct ext_idle_notification_v1 *idle_dim;
static struct ext_idle_notification_v1 *idle_lock, *idle_sleep;
void idle_reload(void) { /* minutos de ajustes; 0 = nunca */
  if (idle_lock) ext_idle_notification_v1_destroy(idle_lock);
  if (idle_sleep) ext_idle_notification_v1_destroy(idle_sleep);
  if (idle_dim) ext_idle_notification_v1_destroy(idle_dim);
  idle_lock = idle_sleep = idle_dim = NULL;
  resumed(NULL, NULL); resumed((void *)1, NULL);
  undim();
  if (!G.idle || !G.seat) return;
  int first = S.lock_min && S.suspend_min ? MIN(S.lock_min, S.suspend_min) : MAX(S.lock_min, S.suspend_min);
  if (S.dim_idle && first) {
    idle_dim = ext_idle_notifier_v1_get_idle_notification(G.idle, first * 60000 - 30000, G.seat);
    ext_idle_notification_v1_add_listener(idle_dim, &DIM_EV, NULL);
  }
  if (S.lock_min) {
    idle_lock = ext_idle_notifier_v1_get_idle_notification(G.idle, S.lock_min * 60000, G.seat);
    ext_idle_notification_v1_add_listener(idle_lock, &IDLE_EV, NULL);
  }
  if (S.suspend_min) {
    idle_sleep = ext_idle_notifier_v1_get_idle_notification(G.idle, S.suspend_min * 60000, G.seat);
    ext_idle_notification_v1_add_listener(idle_sleep, &IDLE_EV, (void *)1);
  }
}
void idle_init(void) {
  idle_reload();
  screensaver_init();
  if (!G.sys) return;
  take_inhibitor();
  sd_bus_match_signal(G.sys, NULL, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "PrepareForSleep",
                      prepare_sleep, NULL);
  /* "loginctl lock-session" */
  sd_bus_message *r = NULL;
  const char *path = NULL, *sid = getenv("XDG_SESSION_ID");
  int ok = sid ? sd_bus_call_method(G.sys, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "GetSession", NULL,
                                    &r, "s", sid)
               : sd_bus_call_method(G.sys, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "GetSessionByPID",
                                    NULL, &r, "u", (uint32_t)getpid());
  if (ok >= 0 && sd_bus_message_read(r, "o", &path) > 0)
    sd_bus_match_signal(G.sys, NULL, "org.freedesktop.login1", path, "org.freedesktop.login1.Session", "Lock", lock_signal, NULL);
  sd_bus_message_unref(r);
}

/* ---------- portapapeles: cada copia se guarda con cliphist (Win+V) ---------- */
typedef struct { struct ext_data_control_offer_v1 *o; char *mime[48]; int n; } Offer;
static struct ext_data_control_device_v1 *dev;
static char *cliphist;
/* Como en Windows, lo copiado sigue disponible aunque se cierre la app de donde vino.
 * - Solo se actua si el portapapeles queda VACIO un rato (las apps lo vacian un instante al copiar).
 * - Se ofrece exactamente la ultima entrada guardada (su id de cliphist) y con su tipo real:
 *   un texto nunca se pega como imagen ni al reves. No se guarda nada en memoria. */
#define MARK "application/x-labwc-shell-restore" /* reconoce nuestra propia oferta */
static char last_id[24], last_type[64]; /* "text" o "image/png", "image/jpeg"... */
static struct ext_data_control_source_v1 *own;
static sd_event_source *restore_timer;
static unsigned store_seq;
static const char *const TEXT[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", NULL};
static void src_send(void *d, struct ext_data_control_source_v1 *src, const char *mime, int fd) {
  bool want_img = !strncmp(mime, "image/", 6), is_img = !strncmp(last_type, "image/", 6);
  if (*last_id && want_img == is_img) {
    const char *v[] = {cliphist, "decode", last_id, NULL};
    spawn_out(v, fd);
  }
  close(fd);
}
static void src_cancelled(void *d, struct ext_data_control_source_v1 *src) {
  ext_data_control_source_v1_destroy(src);
  if (own == src) own = NULL;
}
static const struct ext_data_control_source_v1_listener SRC_EV = {src_send, src_cancelled};
static void restore(void) {
  if (!*last_id || own || !G.dctl || !dev) return;
  own = ext_data_control_manager_v1_create_data_source(G.dctl);
  ext_data_control_source_v1_add_listener(own, &SRC_EV, NULL);
  if (!strncmp(last_type, "image/", 6)) ext_data_control_source_v1_offer(own, last_type);
  else for (int i = 0; TEXT[i]; i++) ext_data_control_source_v1_offer(own, TEXT[i]);
  ext_data_control_source_v1_offer(own, MARK);
  ext_data_control_device_v1_set_selection(dev, own);
}
static Offer *current;
static int restore_later(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(restore_timer);
  restore_timer = NULL;
  if (!current) restore(); /* sigue vacio: la app que copio se cerro */
  return 0;
}
/* despues de guardar: recordar que entrada es y de que tipo, desde cliphist mismo */
static void got_head(const char *out, int st, void *u) {
  if ((uintptr_t)u != store_seq) return; /* ya hubo otra copia despues */
  const char *tab = strchr(out, '\t');
  if (!tab || tab - out >= (long)sizeof last_id) return;
  memcpy(last_id, out, tab - out);
  last_id[tab - out] = 0;
  const char *bin = strstr(tab, "[[ binary data ");
  if (bin) { /* "[[ binary data 6 KiB png 800x40 ]]" */
    char fmt[16] = "png";
    sscanf(bin, "[[ binary data %*s %*s %15s", fmt);
    snprintf(last_type, sizeof last_type, "image/%s", !strcmp(fmt, "jpg") ? "jpeg" : fmt);
  } else snprintf(last_type, sizeof last_type, "text");
}
static void stored(int status, void *u) {
  const char *v[] = {"/bin/sh", "-c", "cliphist list | head -n 1", NULL};
  capture(v, got_head, u);
}

static void offer_free(Offer *f) {
  if (!f) return;
  for (int i = 0; i < f->n; i++) free(f->mime[i]);
  ext_data_control_offer_v1_destroy(f->o);
  free(f);
}
static void o_offer(void *d, struct ext_data_control_offer_v1 *o, const char *mime) {
  Offer *f = d;
  if (f->n < 48) f->mime[f->n++] = strdup(mime);
}
static const struct ext_data_control_offer_v1_listener OFFER_EV = {o_offer};
static void d_offer(void *d, struct ext_data_control_device_v1 *dv, struct ext_data_control_offer_v1 *o) {
  Offer *f = calloc(1, sizeof *f);
  f->o = o;
  ext_data_control_offer_v1_add_listener(o, &OFFER_EV, f);
}
static bool has(Offer *f, const char *m) {
  for (int i = 0; i < f->n; i++) if (!strcmp(f->mime[i], m)) return true;
  return false;
}
static const char *pick(Offer *f) {
  if (has(f, "x-kde-passwordManagerHint")) return NULL; /* contrasenas: no se guardan */
  for (int t = 0; TEXT[t]; t++) if (has(f, TEXT[t])) return TEXT[t];
  for (int i = 0; i < f->n; i++) if (!strcmp(f->mime[i], "image/png")) return f->mime[i];
  for (int i = 0; i < f->n; i++) if (!strncmp(f->mime[i], "image/", 6)) return f->mime[i];
  return NULL;
}
static void d_selection(void *d, struct ext_data_control_device_v1 *dv, struct ext_data_control_offer_v1 *o) {
  Offer *f = o ? ext_data_control_offer_v1_get_user_data(o) : NULL;
  offer_free(current);
  current = f;
  if (!f) { /* vacio: esperar; si una app pone algo enseguida, no se toca nada */
    if (!restore_timer && *last_id && !own) restore_timer = timer_after(1500, restore_later, NULL);
    return;
  }
  if (restore_timer) { sd_event_source_disable_unref(restore_timer); restore_timer = NULL; }
  if (has(f, MARK)) return; /* nuestra propia copia: ya esta en el historial */
  const char *mime = pick(f);
  if (!mime) { *last_id = 0; return; } /* contrasena u otra cosa: no ofrecer nada viejo en su lugar */
  int p[2];
  if (pipe2(p, O_CLOEXEC)) return;
  ext_data_control_offer_v1_receive(o, mime, p[1]);
  wl_display_flush(G.dpy);
  close(p[1]);
  char max[16];
  snprintf(max, sizeof max, "%d", S.clip_max);
  const char *v[] = {cliphist, "-max-items", max, "-max-dedupe-search", "25", "store", NULL};
  *last_id = 0;
  wait_child(spawn(v, p[0]), stored, (void *)(uintptr_t)++store_seq); /* cliphist lee directo de la app */
  close(p[0]);
}
static void d_finished(void *d, struct ext_data_control_device_v1 *dv) {
  ext_data_control_device_v1_destroy(dv);
  dev = NULL;
}
static void d_primary(void *d, struct ext_data_control_device_v1 *dv, struct ext_data_control_offer_v1 *o) {
  if (o) offer_free(ext_data_control_offer_v1_get_user_data(o));
}
static const struct ext_data_control_device_v1_listener DEV_EV = {d_offer, d_selection, d_finished, d_primary};
static char *which(const char *name) {
  const char *path = getenv("PATH");
  char *dirs = strdup(path ? path : "/usr/bin"), *save, *t, *r = NULL;
  for (t = strtok_r(dirs, ":", &save); t && !r; t = strtok_r(NULL, ":", &save)) {
    char *f = path_join(t, name);
    if (!access(f, X_OK)) r = f; else free(f);
  }
  free(dirs);
  return r;
}
void clip_init(void) {
  if (!G.dctl || !G.seat || !(cliphist = which("cliphist"))) return;
  dev = ext_data_control_manager_v1_get_data_device(G.dctl, G.seat);
  ext_data_control_device_v1_add_listener(dev, &DEV_EV, NULL);
}
