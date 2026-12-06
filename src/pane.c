/* Paneles dentro de labwc-shell (sin GTK ni procesos aparte): se dibujan como un popup pegado a la barra.
 * Bateria/brillo/perfil, avisos, sonido, Bluetooth y Wi-Fi. Al cerrarlos no queda nada en memoria
 * (el teclado solo se pide mientras se escribe una contrasena). */
#include "shell.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

extern char **environ;

enum { R_TITLE, R_TEXT, R_SLIDER, R_CHOICE, R_SEP, R_TOGGLE, R_ITEM, R_BUTTON, R_ENTRY };
typedef struct {
  int k, id, val;
  bool on, trash, muted, busy;
  char text[96], sub[160], icon[64], data[160];
} Row;

#define MAXROWS 64
static struct {
  bool open;
  int kind, n, hover, drag, scroll;
  Surf surf, *bar;
  int ax, aw, h;
  Row r[MAXROWS];
  char status[96];
  /* bateria */
  char bl[64];
  long bl_max;
  /* Wi-Fi */
  char asking[96], pw[128];
  bool show_pw, kb;
  /* Bluetooth */
  char adapter[128];
  sd_event_source *scan_timer;
  int scan_ticks;
  bool bt_checked; /* ya se revisaron los audifonos conectados al abrir */
} P = {.hover = -1, .drag = -1};

#define PW 360
#define PAD 12
#define MAXH 560
#define VAL_W 46

static void rebuild(void);

bool pane_open(void) { return P.open; }

/* ---------- filas ---------- */
static int row_h(int k) {
  switch (k) {
  case R_TITLE: return 32;
  case R_TEXT: return 24;
  case R_SLIDER: return 38;
  case R_CHOICE: case R_ITEM: return 44;
  case R_TOGGLE: return 38;
  case R_BUTTON: return 40;
  case R_ENTRY: return 44;
  default: return 13;
  }
}
static int content_h(void) {
  int y = PAD;
  for (int k = 0; k < P.n; k++) y += row_h(P.r[k].k);
  return y + PAD;
}
static int row_y(int i) {
  int y = PAD - P.scroll;
  for (int k = 0; k < i; k++) y += row_h(P.r[k].k);
  return y;
}
static int row_at(int y) {
  for (int i = 0; i < P.n; i++) {
    int t = row_y(i);
    if (y >= t && y < t + row_h(P.r[i].k)) return i;
  }
  return -1;
}
static Row *add(int k, int id, const char *t, const char *s) {
  if (P.n >= MAXROWS) return &P.r[MAXROWS - 1];
  Row *r = &P.r[P.n++];
  memset(r, 0, sizeof *r);
  r->k = k;
  r->id = id;
  snprintf(r->text, sizeof r->text, "%s", t ? t : "");
  snprintf(r->sub, sizeof r->sub, "%s", s ? s : "");
  return r;
}
static void say(const char *s) {
  snprintf(P.status, sizeof P.status, "%s", s ? s : "");
  if (P.open) rebuild();
}

/* ---------- utilidades ---------- */
static char *line_of(const char *dir, const char *name) {
  char p[512];
  snprintf(p, sizeof p, "%s/%s", dir, name);
  char *s = read_file(p, NULL);
  if (s) s[strcspn(s, "\n")] = 0;
  return s;
}
/* ejecuta y devuelve la salida (para datos que llegan en milisegundos al abrir el panel) */
char *run_out(const char *const argv[]) { return run_out_len(argv, NULL); }
char *run_out_len(const char *const argv[], size_t *outlen) {
  int p[2];
  if (pipe2(p, O_CLOEXEC)) return NULL;
  posix_spawn_file_actions_t fa;
  posix_spawnattr_t a;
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
  if (r) { close(p[0]); return NULL; }
  size_t n = 0, cap = 4096;
  char *b = malloc(cap);
  ssize_t k;
  while ((k = read(p[0], b + n, cap - n - 1)) > 0) {
    n += k;
    if (cap - n < 512) b = realloc(b, cap *= 2);
  }
  close(p[0]);
  b[n] = 0;
  if (outlen) *outlen = n;
  while (waitpid(pid, NULL, 0) < 0 && errno == EINTR);
  return b;
}
static void run(const char *const argv[]) { spawn(argv, -1); }
static void after_cmd(const char *out, int st, void *u) {
  const char *ok = u;
  say(st == 0 ? ok : "Something went wrong");
  if (P.open) rebuild();
}

/* ================= bateria ================= */
#define PP "org.freedesktop.UPower.PowerProfiles"
#define PP_PATH "/org/freedesktop/UPower/PowerProfiles"
static const char *const PROF[][3] = {
    {"power-saver", "Power saver", "Longer battery life"},
    {"balanced", "Balanced", "Everyday use"},
    {"performance", "Performance", "Maximum power"},
};
static void battery_rows(void) {
  DIR *d = opendir("/sys/class/power_supply");
  struct dirent *e;
  bool found = false;
  while (d && (e = readdir(d))) {
    if (strncmp(e->d_name, "BAT", 3)) continue;
    char dir[300];
    snprintf(dir, sizeof dir, "/sys/class/power_supply/%s", e->d_name);
    char *cap = line_of(dir, "capacity"), *st = line_of(dir, "status");
    const char *es = !st ? "" : !strcmp(st, "Charging") ? "Charging" : !strcmp(st, "Discharging") ? "On battery"
                              : !strcmp(st, "Full") ? "Full" : "Plugged in";
    char t[96];
    snprintf(t, sizeof t, "Battery %s%%", cap ? cap : "?");
    add(R_TITLE, 0, t, NULL);
    add(R_TEXT, 0, es, NULL);
    free(cap); free(st);
    found = true;
    break;
  }
  if (d) closedir(d);
  if (!found) add(R_TITLE, 0, "Power", NULL);

  if (!P.bl[0]) {
    d = opendir("/sys/class/backlight");
    while (d && (e = readdir(d))) {
      if (e->d_name[0] == '.') continue;
      char dir[300];
      snprintf(dir, sizeof dir, "/sys/class/backlight/%s", e->d_name);
      char *m = line_of(dir, "max_brightness");
      if (m && atol(m) > 0) { snprintf(P.bl, sizeof P.bl, "%s", e->d_name); P.bl_max = atol(m); }
      free(m);
      if (P.bl[0]) break;
    }
    if (d) closedir(d);
  }
  if (P.bl[0]) {
    char dir[300];
    snprintf(dir, sizeof dir, "/sys/class/backlight/%s", P.bl);
    char *c = line_of(dir, "brightness");
    add(R_SEP, 0, NULL, NULL);
    add(R_TEXT, 0, "Brightness", NULL);
    Row *r = add(R_SLIDER, 1, NULL, NULL);
    r->val = c ? (int)((atol(c) * 100 + P.bl_max / 2) / P.bl_max) : 50;
    snprintf(r->icon, sizeof r->icon, "display-brightness-symbolic");
    free(c);
  }

  char *cur = NULL;
  sd_bus_get_property_string(G.sys, PP, PP_PATH, PP, "ActiveProfile", NULL, &cur);
  if (cur) {
    add(R_SEP, 0, NULL, NULL);
    add(R_TEXT, 0, "Power profile", NULL);
    for (int i = 0; i < 3; i++) add(R_CHOICE, 10 + i, PROF[i][1], PROF[i][2])->on = !strcmp(cur, PROF[i][0]);
    free(cur);
  }
}
static void set_brightness(int pct) {
  if (!P.bl[0] || P.bl_max <= 0) return;
  long v = MAX(1, P.bl_max * pct / 100);
  sd_bus_call_method_async(G.sys, NULL, "org.freedesktop.login1", "/org/freedesktop/login1/session/auto",
                           "org.freedesktop.login1.Session", "SetBrightness", NULL, NULL, "ssu", "backlight", P.bl, (uint32_t)v);
}
static void battery_act(Row *r, int part) {
  if (r->id >= 10 && r->id < 13) sd_bus_set_property(G.sys, PP, PP_PATH, PP, "ActiveProfile", NULL, "s", PROF[r->id - 10][0]);
  rebuild();
}

/* ================= avisos ================= */
static char *rt_file(const char *n) { return path_join(G.rt, n); }
static long notif_mark(void) {
  char *p = rt_file("labwc-notif-cleared"), *s = read_file(p, NULL);
  long v = s ? atol(s) : 0;
  free(p); free(s);
  return v;
}
static bool dnd_on(void) {
  char *p = rt_file("labwc-dnd");
  bool on = !access(p, F_OK);
  free(p);
  return on;
}
static void notif_rows(void) {
  add(R_TITLE, 0, "Notifications", NULL);
  add(R_TOGGLE, 1, "Do not disturb", NULL)->on = dnd_on();
  add(R_SEP, 0, NULL, NULL);
  NoteView v[20];
  int n = notify_history(v, 20), shown = 0;
  long mark = notif_mark(), top = mark;
  for (int i = 0; i < n; i++) {
    if ((long)v[i].id <= mark) continue;
    top = MAX(top, (long)v[i].id);
    const char *app = v[i].app && strcmp(v[i].app, "notify-send") ? v[i].app : "";
    char sub[160];
    snprintf(sub, sizeof sub, "%s%s%s", app, *app && v[i].body && *v[i].body ? " · " : "", v[i].body ? v[i].body : "");
    for (char *c = sub; *c; c++) if (*c == '\n') *c = ' ';
    Row *r = add(R_ITEM, 100 + i, v[i].summary, sub);
    const char *ic = v[i].icon && *v[i].icon && v[i].icon[0] != '/' ? v[i].icon : "preferences-system-notifications-symbolic";
    snprintf(r->icon, sizeof r->icon, "%s", ic);
    snprintf(r->data, sizeof r->data, "%s", v[i].icon && v[i].icon[0] == '/' ? v[i].icon : v[i].entry ? v[i].entry : "");
    r->busy = v[i].icon && v[i].icon[0] == '/'; /* data es un archivo, no una app */
    shown++;
  }
  if (!shown) add(R_TEXT, 0, "No new notifications", NULL);
  else {
    Row *r = add(R_BUTTON, 2, "Clear all", NULL);
    r->val = (int)top;
  }
}
static void notif_act(Row *r, int part) {
  if (r->id == 1) {
    char *p = rt_file("labwc-dnd");
    if (dnd_on()) unlink(p);
    else { int fd = open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0600); if (fd >= 0) close(fd); }
    free(p);
    rebuild();
  } else if (r->id == 2) {
    char *p = rt_file("labwc-notif-cleared");
    FILE *f = fopen(p, "we");
    if (f) { fprintf(f, "%d", r->val); fclose(f); }
    free(p);
    rebuild();
  } else if (r->id >= 100 && r->data[0]) {
    if (r->busy) { const char *a[] = {"xdg-open", r->data, NULL}; run(a); }
    else { const char *a[] = {"gtk-launch", r->data, NULL}; run(a); }
    pane_close();
  }
}

/* ================= sonido ================= */
typedef struct { char name[128], desc[96], port[64]; int vol; bool mute; } Dev;
static int pactl_list(const char *what, Dev *d, int max) {
  const char *a[] = {"env", "LC_ALL=C", "pactl", "list", what, NULL};
  char *out = run_out(a);
  int n = -1;
  for (char *l = out ? strtok(out, "\n") : NULL; l; l = strtok(NULL, "\n")) {
    while (*l == ' ' || *l == '\t') l++;
    if (!strncmp(l, "Sink #", 6) || !strncmp(l, "Source #", 8)) {
      if (n + 1 >= max) break;
      memset(&d[++n], 0, sizeof d[n]);
    } else if (n >= 0 && !strncmp(l, "Name: ", 6)) snprintf(d[n].name, sizeof d[n].name, "%s", l + 6);
    else if (n >= 0 && !strncmp(l, "Description: ", 13)) snprintf(d[n].desc, sizeof d[n].desc, "%s", l + 13);
    else if (n >= 0 && !strncmp(l, "Active Port: ", 13)) snprintf(d[n].port, sizeof d[n].port, "%s", l + 13);
    else if (n >= 0 && !strncmp(l, "Mute: ", 6)) d[n].mute = !strncmp(l + 6, "yes", 3);
    else if (n >= 0 && !strncmp(l, "Volume: ", 8) && !d[n].vol) {
      char *pc = strchr(l, '%');
      if (pc) { char *s = pc; while (s > l && s[-1] >= '0' && s[-1] <= '9') s--; d[n].vol = atoi(s); }
    }
  }
  free(out);
  return n + 1;
}
static char *pactl_default(const char *what) {
  const char *a[] = {"pactl", what, NULL};
  char *o = run_out(a);
  if (o) o[strcspn(o, "\n")] = 0;
  return o;
}
/* Salidas fisicas de las tarjetas. Una tele por HDMI no aparece como "sink" hasta cambiar el perfil
 * de la tarjeta, asi que las que no estan en el perfil activo se ofrecen aparte (como en Windows). */
typedef struct { char card[96], port[64], label[64], tv[64], profile[96]; int prio; bool usable, active; } Out;
static Out outs[24];
static int nouts;
/* audifonos Bluetooth: a veces quedan con el perfil apagado (sin salida) y no salian en la lista */
typedef struct { char addr[24], desc[64]; } BtOut;
static BtOut bts[8];
static int nbts;
/* deja el audifono con audio de alta calidad (A2DP) y como salida predeterminada; $1 = direccion con "_" */
#define BT_AUDIO_SH \
  "c=bluez_card.$1; i=0\n" \
  "while ! pactl list short cards | grep -qF \"$c\"; do i=$((i+1)); [ $i -gt 50 ] && exit 2; sleep .2; done\n" \
  "info=$(LC_ALL=C pactl list cards | awk -v c=\"$c\" '/^Card #/{f=0} $0==\"\\tName: \"c{f=1} f')\n" \
  "case $(printf '%s\\n' \"$info\" | sed -n 's/^\\tActive Profile: //p') in a2dp-sink*|headset-head-unit*) ;; *)\n" \
  "  p=$(printf '%s\\n' \"$info\" | awk '/^\\t\\ta2dp-sink[^:]*: / && !/available: no/{sub(/^\\t\\t/,\"\");sub(/: .*/,\"\");print;exit}')\n" \
  "  [ -z \"$p\" ] && p=$(printf '%s\\n' \"$info\" | awk '/^\\t\\theadset-head-unit[^:]*: / && !/available: no/{sub(/^\\t\\t/,\"\");sub(/: .*/,\"\");print;exit}')\n" \
  "  [ -n \"$p\" ] && pactl set-card-profile \"$c\" \"$p\" ;; esac\n" \
  "i=0; while :; do s=$(pactl list short sinks | awk -v a=\"bluez_output.$1\" 'index($2,a)==1{print $2;exit}')\n" \
  "  [ -n \"$s\" ] && break; i=$((i+1)); [ $i -gt 30 ] && exit 2; sleep .2; done\n" \
  "pactl set-default-sink \"$s\" && echo ok" /* capture() no da el codigo de salida: se avisa por la salida */
void bt_audio_use(const char *addr, CaptureFn done) {
  const char *a[] = {"sh", "-c", BT_AUDIO_SH, "sh", addr, NULL};
  capture(a, done, NULL);
}
static void read_cards(void) {
  const char *a[] = {"env", "LC_ALL=C", "pactl", "list", "cards", NULL};
  char *out = run_out(a), *sv = NULL, card[96] = "", active[96] = "";
  struct { char name[96]; int prio; bool ok; } pr[48];
  int npr = 0, sec = 0; /* 1 perfiles, 2 puertos */
  Out *o = NULL;
  nouts = nbts = 0;
  for (char *l = out ? strtok_r(out, "\n", &sv) : NULL; l; l = strtok_r(NULL, "\n", &sv)) {
    int tabs = strspn(l, "\t");
    l += tabs;
    if (!strncmp(l, "Card #", 6)) { card[0] = active[0] = 0; npr = sec = 0; o = NULL; continue; }
    if (tabs == 1) {
      if (!strncmp(l, "Name: ", 6)) snprintf(card, sizeof card, "%s", l + 6);
      sec = !strncmp(l, "Profiles:", 9) ? 1 : !strncmp(l, "Ports:", 6) ? 2 : 0;
      if (!strncmp(l, "Active Profile: ", 16)) snprintf(active, sizeof active, "%s", l + 16);
      o = NULL;
    } else if (sec == 0 && tabs == 2 && !strncmp(card, "bluez_card.", 11) && !strncmp(l, "device.description = \"", 22) && nbts < 8) {
      BtOut *b = &bts[nbts++];
      snprintf(b->addr, sizeof b->addr, "%s", card + 11);
      snprintf(b->desc, sizeof b->desc, "%.*s", (int)strcspn(l + 22, "\""), l + 22);
    } else if (sec == 1 && tabs == 2 && npr < 48) {
      char *e = strstr(l, ": "), *p = strstr(l, "priority: ");
      if (!e || !p) continue;
      snprintf(pr[npr].name, sizeof pr[npr].name, "%.*s", (int)(e - l), l);
      pr[npr].prio = atoi(p + 10);
      pr[npr++].ok = !strstr(p, "available: no");
    } else if (sec == 2 && tabs == 2) {
      o = NULL;
      char *e = strstr(l, ": "), *p = e ? strstr(e, " (type: ") : NULL;
      /* solo salidas de tarjetas ALSA; las de Bluetooth ya salen como dispositivos */
      if (!p || nouts >= 24 || strncmp(card, "alsa_card.", 10) || strstr(l, "input")) continue;
      o = &outs[nouts++];
      memset(o, 0, sizeof *o);
      snprintf(o->card, sizeof o->card, "%s", card);
      snprintf(o->port, sizeof o->port, "%.*s", (int)(e - l), l);
      snprintf(o->label, sizeof o->label, "%.*s", (int)(p - e - 2), e + 2);
      o->usable = !strstr(p, ", not available");
    } else if (o && !strncmp(l, "device.product.name = \"", 23)) {
      snprintf(o->tv, sizeof o->tv, "%.*s", (int)strcspn(l + 23, "\""), l + 23);
    } else if (o && !strncmp(l, "Part of profile(s): ", 20)) {
      char *s2 = NULL;
      for (char *t = strtok_r(l + 20, ",", &s2); t; t = strtok_r(NULL, ",", &s2)) {
        while (*t == ' ') t++;
        if (!strcmp(t, active)) o->active = true;
        for (int i = 0; i < npr; i++)
          if (pr[i].ok && pr[i].prio > o->prio && !strncmp(t, "output:", 7) && !strcmp(t, pr[i].name)) {
            o->prio = pr[i].prio;
            snprintf(o->profile, sizeof o->profile, "%s", t);
          }
      }
      o = NULL;
    }
  }
  free(out);
}
/* la tele o monitor conectado al puerto que usa este dispositivo */
static const char *tv_of(const Dev *d) {
  for (int i = 0; i < nouts; i++)
    if (outs[i].tv[0] && outs[i].active && !strcmp(outs[i].port, d->port) && strstr(d->name, outs[i].card + 10)) return outs[i].tv;
  return NULL;
}
/* cambia el perfil de la tarjeta y deja esa salida como predeterminada */
static void use_output(const Out *o) {
  char sink[256], part[96];
  snprintf(part, sizeof part, "%.*s", (int)strcspn(o->profile + 7, "+"), o->profile + 7);
  snprintf(sink, sizeof sink, "alsa_output.%s.%s", o->card + 10, part);
  const char *a[] = {"sh", "-c",
                     "pactl set-card-profile \"$1\" \"$2\" || exit 1\n"
                     "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do\n"
                     " pactl list short sinks | grep -qF \"$3\" && break; sleep 0.1; done\n"
                     "pactl set-default-sink \"$3\" && pactl set-sink-port \"$3\" \"$4\"",
                     "sh", o->card, o->profile, sink, o->port, NULL};
  char *r = run_out(a);
  free(r);
}
static void sound_section(const char *title, const char *kind, const char *getdef, int slider_id, int base_id) {
  Dev d[16];
  int n = pactl_list(kind, d, 16);
  char *def = pactl_default(getdef);
  add(R_TEXT, 0, title, NULL);
  int di = -1;
  for (int i = 0; i < n; i++) if (def && !strcmp(d[i].name, def)) di = i;
  Row *s = add(R_SLIDER, slider_id, NULL, NULL);
  s->val = di >= 0 ? d[di].vol : 0;
  s->muted = di >= 0 && d[di].mute;
  snprintf(s->icon, sizeof s->icon, "%s", base_id == 200 ? (s->muted ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic")
                                                       : (s->muted ? "microphone-sensitivity-muted-symbolic" : "audio-input-microphone-symbolic"));
  int shown = 0;
  for (int i = 0; i < n; i++) {
    size_t L = strlen(d[i].name);
    if (L > 8 && !strcmp(d[i].name + L - 8, ".monitor")) continue; /* no son microfonos */
    const char *tv = base_id == 200 ? tv_of(&d[i]) : NULL;
    Row *r = add(R_CHOICE, base_id + i, tv ? tv : d[i].desc[0] ? d[i].desc : d[i].name, tv ? d[i].desc : NULL);
    r->on = i == di;
    snprintf(r->data, sizeof r->data, "%s", d[i].name);
    shown++;
  }
  if (base_id == 200)
    for (int i = 0; i < nouts; i++) {
      Out *o = &outs[i];
      if (o->active || !o->usable || !o->profile[0]) continue;
      add(R_CHOICE, 400 + i, o->tv[0] ? o->tv : o->label, o->tv[0] ? o->label : "Click to use this output");
      shown++;
    }
  if (base_id == 200)
    for (int i = 0; i < nbts; i++) { /* audifono conectado sin salida de audio: se ofrece igual */
      bool has = false;
      for (int k = 0; k < n; k++) if (!strncmp(d[k].name, "bluez_output.", 13) && strstr(d[k].name, bts[i].addr)) has = true;
      if (has) continue;
      Row *r = add(R_CHOICE, 500 + i, bts[i].desc, "Bluetooth · click to use");
      (void)r;
      shown++;
    }
  if (!shown) add(R_TEXT, 0, "No devices", NULL);
  free(def);
}
static void sound_rows(void) {
  add(R_TITLE, 0, "Sound", NULL);
  read_cards();
  sound_section("Output", "sinks", "get-default-sink", 1, 200);
  add(R_SEP, 0, NULL, NULL);
  sound_section("Input", "sources", "get-default-source", 2, 300);
  add(R_SEP, 0, NULL, NULL);
  add(R_BUTTON, 3, "Volume mixer (advanced)", NULL);
}
/* arrastrar manda muchos valores: solo un pactl a la vez y al final siempre el ultimo */
static int vol_want[3] = {-1, -1, -1};
static bool vol_busy[3];
static void vol_send(int id);
static void vol_sent(int st, void *u) {
  int id = (int)(intptr_t)u;
  vol_busy[id] = false;
  if (vol_want[id] >= 0) vol_send(id);
  else bar_refresh_volume();
}
static void vol_send(int id) {
  char pct[16];
  snprintf(pct, sizeof pct, "%d%%", vol_want[id]);
  vol_want[id] = -1;
  const char *a[] = {"sh", "-c", "pactl set-$1-mute \"$2\" 0; exec pactl set-$1-volume \"$2\" \"$3\"", "sh", id == 1 ? "sink" : "source",
                     id == 1 ? "@DEFAULT_SINK@" : "@DEFAULT_SOURCE@", pct, NULL};
  pid_t p = spawn(a, -1);
  if (p <= 0) return;
  vol_busy[id] = true;
  wait_child(p, vol_sent, (void *)(intptr_t)id);
}
static void sound_set(int id, int v) {
  vol_want[id] = v;
  if (!vol_busy[id]) vol_send(id);
}
static void mixer_closed(int st, void *u) {
  bar_refresh_volume();
  if (P.open && P.kind == PANE_VOL) rebuild();
}
static void open_mixer(void) {
  const char *a[] = {"sh", "-c",
                     "for m in pavucontrol pavucontrol-qt pwvucontrol; do command -v $m >/dev/null && exec $m; done\n"
                     "exec notify-send 'Volume mixer' 'Install pavucontrol to use it'",
                     NULL};
  wait_child(spawn(a, -1), mixer_closed, NULL);
  pane_close();
}
static void bt_audio_done(const char *out, int st, void *u) {
  bar_refresh_volume();
  if (P.open && P.kind == PANE_VOL) { P.status[0] = 0; rebuild(); }
}
static void sound_act(Row *r, int part) {
  if ((r->id == 1 || r->id == 2) && part == 1) { /* icono: silenciar */
    const char *a[] = {"pactl", r->id == 1 ? "set-sink-mute" : "set-source-mute", r->id == 1 ? "@DEFAULT_SINK@" : "@DEFAULT_SOURCE@", "toggle", NULL};
    char *o = run_out(a);
    free(o);
    bar_refresh_volume();
    rebuild();
  } else if (r->id == 3) {
    open_mixer();
  } else if (r->id >= 500 && r->id - 500 < nbts) {
    snprintf(P.status, sizeof P.status, "Connecting audio...");
    surf_dirty(&P.surf);
    bt_audio_use(bts[r->id - 500].addr, bt_audio_done);
  } else if (r->id >= 400 && r->id - 400 < nouts) {
    Out o = outs[r->id - 400];
    use_output(&o);
    bar_refresh_volume();
    rebuild();
  } else if (r->id >= 200 && r->id < 400 && r->data[0]) {
    const char *a[] = {"pactl", r->id < 300 ? "set-default-sink" : "set-default-source", r->data, NULL};
    char *o = run_out(a);
    free(o);
    bar_refresh_volume();
    rebuild();
  }
}

/* ================= Bluetooth (BlueZ por D-Bus) ================= */
typedef struct { char path[128], name[96], icon[48]; bool paired, connected; int battery; } BtDev;
static int bt_read(BtDev *dv, int max, bool *powered) {
  sd_bus_message *m = NULL;
  int n = 0;
  P.adapter[0] = 0;
  *powered = false;
  if (sd_bus_call_method(G.sys, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL, &m, "") < 0) return -1;
  if (sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}") < 0) { sd_bus_message_unref(m); return -1; }
  while (sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}") > 0) {
    const char *path;
    sd_bus_message_read(m, "o", &path);
    BtDev cur = {0};
    bool is_dev = false;
    cur.battery = -1;
    snprintf(cur.path, sizeof cur.path, "%s", path);
    sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
    while (sd_bus_message_enter_container(m, 'e', "sa{sv}") > 0) {
      const char *iface;
      sd_bus_message_read(m, "s", &iface);
      int which = !strcmp(iface, "org.bluez.Adapter1") ? 1 : !strcmp(iface, "org.bluez.Device1") ? 2 : !strcmp(iface, "org.bluez.Battery1") ? 3 : 0;
      if (which == 1 && !P.adapter[0]) snprintf(P.adapter, sizeof P.adapter, "%s", path);
      if (which == 2) is_dev = true;
      sd_bus_message_enter_container(m, 'a', "{sv}");
      while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *k;
        sd_bus_message_read(m, "s", &k);
        const char *sig = NULL;
        sd_bus_message_peek_type(m, NULL, &sig);
        if (which == 1 && !strcmp(k, "Powered") && sig && !strcmp(sig, "b")) {
          int b; sd_bus_message_read(m, "v", "b", &b); *powered = b;
        } else if (which == 2 && (!strcmp(k, "Alias") || !strcmp(k, "Icon")) && sig && !strcmp(sig, "s")) {
          const char *s; sd_bus_message_read(m, "v", "s", &s);
          if (!strcmp(k, "Alias")) snprintf(cur.name, sizeof cur.name, "%s", s);
          else snprintf(cur.icon, sizeof cur.icon, "%s", s);
        } else if (which == 2 && (!strcmp(k, "Paired") || !strcmp(k, "Connected")) && sig && !strcmp(sig, "b")) {
          int b; sd_bus_message_read(m, "v", "b", &b);
          if (!strcmp(k, "Paired")) cur.paired = b; else cur.connected = b;
        } else if (which == 3 && !strcmp(k, "Percentage") && sig && !strcmp(sig, "y")) {
          uint8_t y; sd_bus_message_read(m, "v", "y", &y); cur.battery = y;
        } else sd_bus_message_skip(m, "v");
        sd_bus_message_exit_container(m);
      }
      sd_bus_message_exit_container(m);
      sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    sd_bus_message_exit_container(m);
    if (is_dev && n < max && cur.name[0]) dv[n++] = cur;
    else if (!is_dev && cur.battery >= 0) /* Battery1 puede venir en el mismo objeto que Device1 */
      for (int i = 0; i < n; i++) if (!strcmp(dv[i].path, cur.path)) dv[i].battery = cur.battery;
  }
  sd_bus_message_unref(m);
  return n;
}
static void bt_rows(void) {
  BtDev dv[24];
  bool on;
  int n = bt_read(dv, 24, &on);
  if (n < 0 || !P.adapter[0]) { add(R_TITLE, 0, "Bluetooth", NULL); add(R_TEXT, 0, "No Bluetooth adapter", NULL); return; }
  add(R_TOGGLE, 1, "Bluetooth", NULL)->on = on;
  if (P.status[0]) add(R_TEXT, 0, P.status, NULL);
  add(R_SEP, 0, NULL, NULL);
  if (!on) { add(R_TEXT, 0, "Bluetooth is off", NULL); return; }
  /* conectados primero, luego emparejados, luego el resto */
  for (int pass = 0; pass < 3; pass++)
    for (int i = 0; i < n; i++) {
      int rank = dv[i].connected ? 0 : dv[i].paired ? 1 : 2;
      if (rank != pass) continue;
      if (rank == 2 && strlen(dv[i].name) == 17 && dv[i].name[2] == '-' && dv[i].name[5] == '-') continue; /* sin nombre */
      char sub[96];
      if (dv[i].connected && dv[i].battery >= 0) snprintf(sub, sizeof sub, "Connected · battery %d%%", dv[i].battery);
      else snprintf(sub, sizeof sub, "%s", dv[i].connected ? "Connected · click to disconnect" : dv[i].paired ? "Paired · click to connect" : "Click to pair");
      if (dv[i].connected && dv[i].paired && !P.bt_checked) bt_ensure(dv[i].path);
      Row *r = add(R_ITEM, 100 + i, dv[i].name, sub);
      r->on = dv[i].connected;
      r->trash = dv[i].paired;
      snprintf(r->icon, sizeof r->icon, "%s", dv[i].icon[0] ? dv[i].icon : "bluetooth-symbolic");
      snprintf(r->data, sizeof r->data, "%s", dv[i].path);
      r->val = dv[i].connected ? 2 : dv[i].paired ? 1 : 0;
    }
  add(R_BUTTON, 2, P.scan_timer ? "Searching..." : "Search for devices", NULL);
  P.bt_checked = true;
}
static int bt_done(sd_bus_message *m, void *u, sd_bus_error *e) {
  const sd_bus_error *err = sd_bus_message_get_error(m);
  say(err ? "Could not do it" : (const char *)u);
  return 0;
}
static char bt_path[128], bt_name[96];
/* el resultado tambien como aviso: el panel puede estar cerrado */
static void bt_tell(const char *title, const char *body) { notify_local("bluetooth", title, body); }
static int bt_tries;
static int bt_connected(sd_bus_message *m, void *u, sd_bus_error *e);
static int bt_retry(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  sd_bus_call_method_async(G.sys, NULL, "org.bluez", bt_path, "org.bluez.Device1", "Connect", bt_connected, u, "");
  return 0;
}
static int bt_connected(sd_bus_message *m, void *u, sd_bus_error *e) {
  const sd_bus_error *err = sd_bus_message_get_error(m);
  if (!err || sd_bus_error_has_name(err, "org.bluez.Error.AlreadyConnected")) {
    say("Connected");
    return 0;
  }
  /* recien emparejados (o recien sacados del estuche) muchos audifonos rechazan el primer intento: reintentar */
  const char *msg = err->message ? err->message : "";
  if (++bt_tries < 5 && (sd_bus_error_has_name(err, "org.bluez.Error.InProgress") || sd_bus_error_has_name(err, "org.bluez.Error.Failed") ||
                         strstr(msg, "busy") || strstr(msg, "socket") || strstr(msg, "refused") || strstr(msg, "page-timeout"))) {
    say("Connecting...");
    timer_after(4000, bt_retry, u);
    return 0;
  }
  /* llaves viejas (p. ej. se emparejo en otro sistema o se reinicio el audifono): olvidar y volver a emparejar */
  if (u && (strstr(err->message ? err->message : "", "key") || sd_bus_error_has_name(err, "org.bluez.Error.AuthenticationFailed") ||
            sd_bus_error_has_name(err, "org.bluez.Error.AuthenticationRejected") || strstr(err->message ? err->message : "", "Permission"))) {
    sd_bus_call_method_async(G.sys, NULL, "org.bluez", P.adapter, "org.bluez.Adapter1", "RemoveDevice", NULL, NULL, "o", (const char *)u);
    say("It needs pairing again: put it in pairing mode and click Search");
    bt_tell(bt_name, "It needs pairing again: put it in pairing mode, open Bluetooth and click Search");
  } else { say("Couldn't connect. Is it turned on and nearby?"); bt_tell(bt_name, "Couldn't connect. Is it turned on, out of its case and nearby?"); }
  return 0;
}
static int bt_paired(sd_bus_message *m, void *u, sd_bus_error *e) {
  /* lo que sigue (confianza, conectar el audio, cambiar la salida, aviso) lo hace screens.c al ver el cambio en BlueZ */
  const sd_bus_error *err = sd_bus_message_get_error(m);
  if (err && !sd_bus_error_has_name(err, "org.bluez.Error.AlreadyExists") && !sd_bus_error_has_name(err, "org.bluez.Error.InProgress")) {
    say("Couldn't pair. Put it in pairing mode (usually hold its button) and try again");
    bt_tell(bt_name, "Couldn't pair. Put it in pairing mode (usually hold its button) and try again");
    return 0;
  }
  say("Paired. Connecting...");
  bt_ensure(bt_path);
  return 0;
}
static int bt_scan_tick(sd_event_source *s, uint64_t t, void *u) {
  if (++P.scan_ticks >= 15 || !P.open || P.kind != PANE_BT) {
    sd_bus_call_method_async(G.sys, NULL, "org.bluez", P.adapter, "org.bluez.Adapter1", "StopDiscovery", NULL, NULL, "");
    sd_event_source_unref(P.scan_timer);
    P.scan_timer = NULL;
    if (P.open && P.kind == PANE_BT) rebuild();
    return 0;
  }
  if (P.open && P.kind == PANE_BT) rebuild();
  uint64_t now;
  sd_event_now(G.ev, CLOCK_MONOTONIC, &now);
  sd_event_source_set_time(s, now + 2000000);
  sd_event_source_set_enabled(s, SD_EVENT_ON);
  return 0;
}
static void bt_act(Row *r, int part) {
  if (r->id == 1) {
    if (!r->on) { const char *a[] = {"rfkill", "unblock", "bluetooth", NULL}; char *o = run_out(a); free(o); }
    sd_bus_set_property(G.sys, "org.bluez", P.adapter, "org.bluez.Adapter1", "Powered", NULL, "b", (int)!r->on);
    rebuild();
  } else if (r->id == 2 && !P.scan_timer && P.adapter[0]) {
    sd_bus_set_property(G.sys, "org.bluez", P.adapter, "org.bluez.Adapter1", "Pairable", NULL, "b", 1);
    sd_bus_call_method_async(G.sys, NULL, "org.bluez", P.adapter, "org.bluez.Adapter1", "StartDiscovery", NULL, NULL, "");
    P.scan_ticks = 0;
    P.scan_timer = timer_after(2000, bt_scan_tick, NULL);
    rebuild();
  } else if (r->id >= 100) {
    if (part == 1 && r->trash) {
      sd_bus_call_method_async(G.sys, NULL, "org.bluez", P.adapter, "org.bluez.Adapter1", "RemoveDevice", bt_done, "Forgotten", "o", r->data);
      say("Forgetting...");
    } else if (r->val == 2) {
      sd_bus_call_method_async(G.sys, NULL, "org.bluez", r->data, "org.bluez.Device1", "Disconnect", bt_done, "Disconnected", "");
      say("Disconnecting...");
    } else if (r->val == 1) {
      snprintf(bt_path, sizeof bt_path, "%s", r->data);
      snprintf(bt_name, sizeof bt_name, "%s", r->text);
      bt_tries = 0;
      sd_bus_call_method_async(G.sys, NULL, "org.bluez", r->data, "org.bluez.Device1", "Connect", bt_connected, bt_path, "");
      say("Connecting...");
    } else {
      /* la busqueda estorba al emparejar; y sin "Pairable" BlueZ no guarda las llaves y luego no reconecta */
      if (P.scan_timer) { sd_event_source_disable_unref(P.scan_timer); P.scan_timer = NULL; }
      sd_bus_call_method_async(G.sys, NULL, "org.bluez", P.adapter, "org.bluez.Adapter1", "StopDiscovery", NULL, NULL, "");
      sd_bus_set_property(G.sys, "org.bluez", P.adapter, "org.bluez.Adapter1", "Pairable", NULL, "b", 1);
      snprintf(bt_path, sizeof bt_path, "%s", r->data);
      snprintf(bt_name, sizeof bt_name, "%s", r->text);
      /* de confianza ANTES de emparejar: al terminar, el audifono abre el audio por su cuenta y BlueZ lo deja
       * pasar sin preguntar (en KDE es la notificacion "Trust this device"; si nadie contesta, el audio se traba) */
      sd_bus_set_property(G.sys, "org.bluez", r->data, "org.bluez.Device1", "Trusted", NULL, "b", 1);
      sd_bus_message *pm = NULL; /* emparejar puede tardar: hasta 40 s */
      if (sd_bus_message_new_method_call(G.sys, &pm, "org.bluez", r->data, "org.bluez.Device1", "Pair") >= 0) {
        sd_bus_call_async(G.sys, NULL, pm, bt_paired, NULL, 40000000);
        sd_bus_message_unref(pm);
      }
      say("Pairing...");
    }
  }
}

/* ================= Wi-Fi (nmcli) ================= */
typedef struct { char ssid[96]; int signal; bool use, secured; } Net;
static bool wifi_on;
static char *wifi_nets, *wifi_known;
static void wifi_query(bool rescan_sync) {
  const char *r[] = {"env", "LC_ALL=C", "nmcli", "radio", "wifi", NULL};
  char *o = run_out(r);
  wifi_on = o && !strncmp(o, "enabled", 7);
  free(o);
  const char *l[] = {"env", "LC_ALL=C", "nmcli", "--escape", "no", "-t", "-f", "IN-USE,SIGNAL,SECURITY,SSID", "device", "wifi", "list", "--rescan", rescan_sync ? "auto" : "no", NULL};
  free(wifi_nets);
  wifi_nets = run_out(l);
  const char *k[] = {"env", "LC_ALL=C", "nmcli", "--escape", "no", "-t", "-f", "TYPE,NAME", "connection", "show", NULL};
  free(wifi_known);
  wifi_known = run_out(k);
}
static bool is_known(const char *ssid) {
  if (!wifi_known) return false;
  char want[128];
  snprintf(want, sizeof want, "802-11-wireless:%s\n", ssid);
  return strstr(wifi_known, want) != NULL;
}
static void wifi_rows(void) {
  add(R_TOGGLE, 1, "Wi-Fi", NULL)->on = wifi_on;
  if (P.status[0]) add(R_TEXT, 0, P.status, NULL);
  add(R_SEP, 0, NULL, NULL);
  if (!wifi_on) { add(R_TEXT, 0, "Wi-Fi is off", NULL); return; }
  Net nets[40];
  int n = 0;
  char *copy = wifi_nets ? strdup(wifi_nets) : NULL;
  for (char *l = copy ? strtok(copy, "\n") : NULL; l && n < 40; l = strtok(NULL, "\n")) {
    char *f[4] = {0};
    char *p = l;
    for (int i = 0; i < 3 && p; i++) { f[i] = p; p = strchr(p, ':'); if (p) *p++ = 0; }
    f[3] = p;
    if (!f[3] || !*f[3]) continue;
    int j;
    for (j = 0; j < n && strcmp(nets[j].ssid, f[3]); j++);
    bool use = *f[0] == '*';
    if (j == n) { memset(&nets[n], 0, sizeof nets[n]); snprintf(nets[n].ssid, sizeof nets[n].ssid, "%s", f[3]); n++; }
    if (use || !nets[j].signal) { nets[j].use = use; nets[j].signal = atoi(f[1]); nets[j].secured = *f[2] && strcmp(f[2], "--"); }
  }
  free(copy);
  /* en uso primero, luego por senal */
  for (int i = 0; i < n; i++)
    for (int j = i + 1; j < n; j++)
      if (nets[j].use > nets[i].use || (nets[j].use == nets[i].use && nets[j].signal > nets[i].signal)) { Net t = nets[i]; nets[i] = nets[j]; nets[j] = t; }
  for (int i = 0; i < n; i++) {
    bool k = is_known(nets[i].ssid);
    const char *lvl = nets[i].signal > 75 ? "excellent" : nets[i].signal > 50 ? "good" : nets[i].signal > 25 ? "ok" : "weak";
    char sub[96];
    snprintf(sub, sizeof sub, "%s · %d%%", nets[i].use ? "Connected · click to disconnect" : k ? "Saved" : nets[i].secured ? "Secured" : "Open", nets[i].signal);
    Row *r = add(R_ITEM, 100 + i, nets[i].ssid, sub);
    r->on = nets[i].use;
    r->trash = k;
    r->val = nets[i].use | k << 1 | nets[i].secured << 2;
    snprintf(r->icon, sizeof r->icon, "network-wireless-signal-%s-symbolic", lvl);
    snprintf(r->data, sizeof r->data, "%s", nets[i].ssid);
    if (P.asking[0] && !strcmp(P.asking, nets[i].ssid)) {
      Row *e = add(R_ENTRY, 3, NULL, NULL);
      snprintf(e->data, sizeof e->data, "%s", nets[i].ssid);
    }
  }
  if (!n) add(R_TEXT, 0, "No networks", NULL);
  add(R_BUTTON, 2, "Search for networks", NULL);
}
static void wifi_refresh_done(const char *out, int st, void *u) {
  if (!P.open || P.kind != PANE_NET) return;
  wifi_query(false);
  if (!strcmp(P.status, "Searching for networks...")) P.status[0] = 0;
  rebuild();
}
static void wifi_after(const char *out, int st, void *u) {
  wifi_query(false);
  after_cmd(out, st, u);
}
static void wifi_cmd_refresh(const char *const argv[], const char *busy, const char *ok) {
  say(busy);
  capture(argv, wifi_after, (void *)ok);
}
static void wifi_send(void) {
  if (!P.asking[0]) return;
  const char *a[] = {"nmcli", "device", "wifi", "connect", P.asking, "password", P.pw, NULL};
  wifi_cmd_refresh(a, "Connecting...", "Connected");
  P.asking[0] = 0;
  explicit_bzero(P.pw, sizeof P.pw);
  if (P.kb) { kb_release(); P.kb = false; if (P.bar && P.bar->ls) { zwlr_layer_surface_v1_set_keyboard_interactivity(P.bar->ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE); wl_surface_commit(P.bar->s); } }
}
static void wifi_ask(const char *ssid) {
  snprintf(P.asking, sizeof P.asking, "%s", ssid);
  P.pw[0] = 0;
  P.show_pw = false;
  if (!P.kb && P.bar && P.bar->ls) { /* la barra toma el teclado solo mientras se escribe */
    zwlr_layer_surface_v1_set_keyboard_interactivity(P.bar->ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    wl_surface_commit(P.bar->s);
    kb_acquire();
    P.kb = true;
  }
  rebuild();
}
static void wifi_act(Row *r, int part) {
  if (r->id == 1) {
    const char *a[] = {"nmcli", "radio", "wifi", r->on ? "off" : "on", NULL};
    wifi_cmd_refresh(a, r->on ? "Turning off..." : "Turning on...", "");
  } else if (r->id == 2) {
    const char *a[] = {"nmcli", "device", "wifi", "rescan", NULL};
    say("Searching for networks...");
    capture(a, wifi_refresh_done, NULL);
  } else if (r->id == 3) {
    if (part == 1) wifi_send();
    else if (part == 2) { P.show_pw = !P.show_pw; rebuild(); }
  } else if (r->id >= 100) {
    int f = r->val;
    if (part == 1 && r->trash) {
      const char *a[] = {"nmcli", "connection", "delete", "id", r->data, NULL};
      wifi_cmd_refresh(a, "Forgetting...", "Network forgotten");
    } else if (f & 1) {
      const char *a[] = {"nmcli", "connection", "down", "id", r->data, NULL};
      wifi_cmd_refresh(a, "Disconnecting...", "Disconnected");
    } else if (f & 2) {
      const char *a[] = {"nmcli", "connection", "up", "id", r->data, NULL};
      wifi_cmd_refresh(a, "Connecting...", "Connected");
    } else if (f & 4) wifi_ask(r->data);
    else {
      const char *a[] = {"nmcli", "device", "wifi", "connect", r->data, NULL};
      wifi_cmd_refresh(a, "Connecting...", "Connected");
    }
  }
}
void pane_key(uint32_t sym, const char *utf8) {
  if (!P.open) return;
  if (!P.asking[0]) { if (sym == XKB_KEY_Escape) pane_close(); return; }
  size_t n = strlen(P.pw);
  if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { wifi_send(); return; }
  if (sym == XKB_KEY_Escape) { P.asking[0] = 0; P.pw[0] = 0; rebuild(); return; }
  if (sym == XKB_KEY_BackSpace) {
    while (n > 0 && (P.pw[n - 1] & 0xc0) == 0x80) n--; /* borrar el caracter completo */
    if (n > 0) n--;
    P.pw[n] = 0;
  } else if (utf8 && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f && n + strlen(utf8) < sizeof P.pw - 1) {
    strcat(P.pw, utf8);
  } else return;
  surf_dirty(&P.surf);
}

/* ================= dibujo ================= */
static void draw_switch(Ctx *c, int x, int y, bool on) {
  if (on) {
    fill_round(c, x, y, 38, 20, 10, C_ACCENT);
    fill_round(c, x + 23, y + 5, 10, 10, 5, C_WHITE);
  } else {
    fill_round(c, x, y, 38, 20, 10, 0xffcccccc);  /* apagado: contorno claro, como Windows 10 */
    fill_round(c, x + 2, y + 2, 34, 16, 8, C_BG);
    fill_round(c, x + 5, y + 5, 10, 10, 5, 0xffcccccc);
  }
}
static void draw_icon(Ctx *c, const char *name, int x, int y, int px) {
  pixman_image_t *img = icon_get(name, px * c->s, NULL);
  if (img) icon_draw(c, img, x, y, px);
}
static int slider_x0(Row *r) { return PAD + (r->icon[0] ? 30 : 2); }
static int slider_w(Row *r) { return PW - PAD - VAL_W - 4 - slider_x0(r); }

static void pane_paint(Surf *f, Ctx *c) {
  /* mismo color que la barra; borde fino solo en los lados que no tocan la barra */
  fill(c, 0, 0, f->w, f->h, C_BG);
  fill(c, 0, 0, 1, f->h, C_BORDER);
  fill(c, f->w - 1, 0, 1, f->h, C_BORDER);
  if (S.bar_top) fill(c, 0, f->h - 1, f->w, 1, C_BORDER);
  else fill(c, 0, 0, f->w, 1, C_BORDER);
  for (int i = 0; i < P.n; i++) {
    Row *r = &P.r[i];
    int y = row_y(i), h = row_h(r->k), w = f->w - 2 * PAD;
    if (y + h < 0 || y > f->h) continue;
    bool hot = i == P.hover;
    switch (r->k) {
    case R_TITLE: text_draw(c, F_BOLD, PAD, y, h, w, C_FG, r->text); break;
    case R_TEXT: text_draw(c, F_NORMAL, PAD, y, h, w, C_DIM, r->text); break;
    case R_SEP: fill(c, PAD, y + h / 2, w, 1, C_BORDER); break;
    case R_TOGGLE:
      if (hot) fill_round(c, PAD - 6, y + 2, w + 12, h - 4, 0, C_HOVER);
      text_draw(c, F_BOLD, PAD, y, h, w - 50, C_FG, r->text);
      draw_switch(c, PW - PAD - 38, y + (h - 20) / 2, r->on);
      break;
    case R_SLIDER: {
      int x0 = slider_x0(r), sw = slider_w(r), cy = y + h / 2, fx = x0 + sw * CLAMP(r->val, 0, 100) / 100;
      if (r->icon[0]) {
        if (hot && P.drag < 0) fill_round(c, PAD - 4, cy - 13, 26, 26, 0, C_HOVER);
        draw_icon(c, r->icon, PAD, cy - 9, 18);
      }
      fill(c, x0, cy - 1, sw, 2, 0xff999999);                       /* deslizador de Windows 10 */
      if (!r->muted) fill(c, x0, cy - 1, fx - x0, 2, C_ACCENT);
      fill_round(c, fx - 4, cy - 12, 8, 24, 4, r->muted ? 0xff999999 : i == P.drag ? C_WHITE : C_ACCENT);
      char t[16];
      snprintf(t, sizeof t, r->muted ? "Muted" : "%d%%", r->val);
      text_draw(c, F_NORMAL, PW - PAD - VAL_W + 6, y, h, VAL_W, r->muted ? C_DIM : C_FG, t);
      break;
    }
    case R_CHOICE:
      if (hot) fill_round(c, PAD - 6, y + 2, w + 12, h - 4, 0, C_HOVER);
      if (r->on) fill(c, PAD - 6, y + 10, 3, h - 20, C_ACCENT);
      if (r->sub[0]) {
        text_draw(c, r->on ? F_BOLD : F_NORMAL, PAD + 4, y + 4, 20, w - 4, C_FG, r->text);
        text_draw(c, F_NORMAL, PAD + 4, y + 22, 18, w - 4, C_DIM, r->sub);
      } else text_draw(c, r->on ? F_BOLD : F_NORMAL, PAD + 4, y, h, w - 4, C_FG, r->text);
      break;
    case R_ITEM: {
      if (hot) fill_round(c, PAD - 6, y + 2, w + 12, h - 4, 0, C_HOVER);
      if (r->on) fill(c, PAD - 6, y + 10, 3, h - 20, C_ACCENT);
      draw_icon(c, r->icon, PAD + 2, y + (h - 20) / 2, 20);
      int tw = w - 32 - (r->trash ? 28 : 0);
      text_draw(c, r->on ? F_BOLD : F_NORMAL, PAD + 32, y + 4, 20, tw, C_FG, r->text);
      text_draw(c, F_NORMAL, PAD + 32, y + 22, 18, tw, C_DIM, r->sub);
      if (r->trash) text_draw(c, F_NORMAL, PW - PAD - 18, y, h, 20, hot ? C_FG : C_DIM, "×");
      break;
    }
    case R_BUTTON: {
      int bw = text_width(c, F_NORMAL, r->text) + 32, bx = (PW - bw) / 2;
      fill_round(c, bx, y + 5, bw, h - 10, 4, hot ? C_HOVER : C_BTN);
      text_draw(c, F_NORMAL, bx + 16, y + 5, h - 10, bw - 32, C_FG, r->text);
      break;
    }
    case R_ENTRY: {
      int bw = 78, ew = w - bw - 8 - 30;
      fill_round(c, PAD, y + 6, ew, h - 12, 0, C_ACCENT);
      fill_round(c, PAD + 1, y + 7, ew - 2, h - 14, 0, C_BTN);
      char shown[160];
      if (P.show_pw) snprintf(shown, sizeof shown, "%s", P.pw);
      else { size_t n = 0; for (const char *s = P.pw; *s && n + 4 < sizeof shown; s++) if ((*s & 0xc0) != 0x80) { memcpy(shown + n, "\xe2\x80\xa2", 3); n += 3; } shown[n] = 0; }
      int tx = PAD + 10, tw = text_draw(c, F_NORMAL, tx, y + 6, h - 12, ew - 24, *P.pw ? C_FG : C_DIM, *P.pw ? shown : "Password");
      if (*P.pw) fill(c, MIN(tx + tw + 1, PAD + ew - 8), y + 14, 1, h - 28, C_FG);
      else fill(c, tx, y + 14, 1, h - 28, C_FG);
      draw_icon(c, P.show_pw ? "view-conceal-symbolic" : "view-reveal-symbolic", PAD + ew + 6, y + (h - 18) / 2, 18);
      fill_round(c, PW - PAD - bw, y + 6, bw, h - 12, 0, C_ACCENT);
      text_draw(c, F_NORMAL, PW - PAD - bw + 10, y + 6, h - 12, bw - 20, C_WHITE, "Connect");
      break;
    }
    }
  }
}

/* ================= entrada ================= */
static void act(Row *r, int part) {
  switch (P.kind) {
  case PANE_BAT: battery_act(r, part); break;
  case PANE_NOTIF: notif_act(r, part); break;
  case PANE_VOL: sound_act(r, part); break;
  case PANE_BT: bt_act(r, part); break;
  case PANE_NET: wifi_act(r, part); break;
  }
}
static void slide_to(int i, int x) {
  Row *r = &P.r[i];
  int v = CLAMP((x - slider_x0(r)) * 100 / MAX(1, slider_w(r)), P.kind == PANE_BAT ? 1 : 0, 100);
  if (v == r->val) return;
  r->val = v;
  r->muted = false;
  if (P.kind == PANE_BAT) set_brightness(v);
  else if (P.kind == PANE_VOL) sound_set(r->id, v);
  surf_dirty(&P.surf);
}
static void pane_press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  int i = row_at(y);
  if (i < 0) return;
  Row *r = &P.r[i];
  switch (r->k) {
  case R_SLIDER:
    if (r->icon[0] && x < PAD + 24) { act(r, 1); return; } /* icono: silenciar */
    P.drag = i;
    slide_to(i, x);
    break;
  case R_ITEM: act(r, r->trash && x > PW - PAD - 28 ? 1 : 0); break;
  case R_ENTRY: {
    int bw = 78, ew = PW - 2 * PAD - bw - 8 - 30;
    if (x > PW - PAD - bw) act(r, 1);
    else if (x > PAD + ew) act(r, 2);
    break;
  }
  case R_CHOICE: case R_TOGGLE: case R_BUTTON: act(r, 0); break;
  }
}
static void pane_release(Surf *f, int x, int y, uint32_t button) {
  if (P.drag >= 0) {
    P.drag = -1;
    if (P.kind == PANE_VOL) bar_refresh_volume();
    surf_dirty(f);
  }
}
static void pane_motion(Surf *f, int x, int y) {
  if (P.drag >= 0) { slide_to(P.drag, x); return; }
  int i = row_at(y);
  if (i >= 0) {
    int k = P.r[i].k;
    if (k == R_TITLE || k == R_TEXT || k == R_SEP || k == R_ENTRY) i = -1;
    else if (k == R_SLIDER && !(P.r[i].icon[0] && x < PAD + 24)) i = -1;
  }
  if (i != P.hover) { P.hover = i; surf_dirty(f); }
}
static void pane_leave(Surf *f) {
  P.drag = -1;
  if (P.hover >= 0) { P.hover = -1; surf_dirty(f); }
}
static void pane_scroll(Surf *f, int x, int y, int dir) {
  int i = row_at(y);
  if (i >= 0 && P.r[i].k == R_SLIDER) { /* rueda sobre un slider: cambia el valor */
    Row *r = &P.r[i];
    r->val = CLAMP(r->val - dir * 5, P.kind == PANE_BAT ? 1 : 0, 100);
    if (P.kind == PANE_BAT) set_brightness(r->val);
    else if (P.kind == PANE_VOL) { r->muted = false; sound_set(r->id, r->val); }
    surf_dirty(f);
    return;
  }
  int max = MAX(0, content_h() - P.h);
  int s = CLAMP(P.scroll + dir * 44, 0, max);
  if (s != P.scroll) { P.scroll = s; surf_dirty(f); }
}
static void pane_done(Surf *f) { pane_close(); }

static void build_rows(void) {
  P.n = 0;
  switch (P.kind) {
  case PANE_BAT: battery_rows(); break;
  case PANE_NOTIF: notif_rows(); break;
  case PANE_VOL: sound_rows(); break;
  case PANE_BT: bt_rows(); break;
  case PANE_NET: wifi_rows(); break;
  }
}
static void rebuild(void) {
  if (!P.open) return;
  int hover = P.hover;
  build_rows();
  P.hover = hover < P.n ? hover : -1;
  P.scroll = CLAMP(P.scroll, 0, MAX(0, content_h() - P.h));
  surf_dirty(&P.surf);
}

void pane_close(void) {
  if (!P.open) return;
  P.open = false;
  P.drag = P.hover = -1;
  P.asking[0] = 0;
  explicit_bzero(P.pw, sizeof P.pw);
  kb_release();
  if (P.kb) {
    P.kb = false;
    if (P.bar && P.bar->ls) {
      zwlr_layer_surface_v1_set_keyboard_interactivity(P.bar->ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
      wl_surface_commit(P.bar->s);
    }
  }
  surf_destroy(&P.surf);
  free(wifi_nets); wifi_nets = NULL;
  free(wifi_known); wifi_known = NULL;
  bar_set_layer();
  bar_dirty_all(); /* el icono de avisos puede haber cambiado */
  malloc_trim(0); /* lo que se abrio y se cerro vuelve al sistema */
}

void pane_toggle(int kind, Surf *bar, int ax, int aw) {
  if (P.open && P.kind == kind) { pane_close(); return; }
  pane_close();
  menu_close();
  panel("close"); /* cierra Inicio y los paneles viejos */
  if (!bar->ls) return;
  P.kind = kind;
  P.bt_checked = false;
  P.bar = bar;
  P.ax = ax; P.aw = aw;
  P.scroll = 0;
  P.status[0] = 0;
  P.open = true; /* los constructores pueden llamar rebuild */
  if (kind == PANE_NET) wifi_query(false);
  if (kind == PANE_NOTIF) notify_seen();
  build_rows();
  if (!P.n) { P.open = false; return; }
  /* altura fija al abrir (con margen para listas que crecen); lo que no cabe se desplaza con la rueda */
  int h = content_h();
  if (kind == PANE_NET || kind == PANE_BT) h = MAX(h, 300);
  P.h = MIN(h, MAXH);
  surf_init(&P.surf);
  P.surf.paint = pane_paint;
  P.surf.press = pane_press;
  P.surf.release = pane_release;
  P.surf.motion = pane_motion;
  P.surf.leave = pane_leave;
  P.surf.scroll = pane_scroll;
  P.surf.closed = pane_done;
  bar_set_layer();
  surf_popup(&P.surf, bar, ax, 0, aw, BAR_H, PW, P.h, !S.bar_top);
  kb_acquire(); /* Esc cierra */
  if (kind == PANE_NET) { /* lista fresca en segundo plano */
    const char *a[] = {"nmcli", "device", "wifi", "list", "--rescan", "auto", NULL};
    capture(a, wifi_refresh_done, NULL);
  }
}
