/* Paneles dentro de labwc-shell (sin GTK ni procesos aparte): se dibujan como un popup pegado a la barra.
 * Bateria/brillo/perfil, avisos, sonido, Bluetooth y Wi-Fi. Al cerrarlos no queda nada en memoria
 * (el teclado solo se pide mientras se escribe una contrasena). */
#include "shell.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

extern char **environ;

/* R_STEPS: deslizador con paradas (modo de energia);
 * R_HEAD: renglon que despliega una lista (dispositivo de sonido); R_LINK: texto azul; R_BTNS: botones a la derecha;
 * R_CAL: el mes del calendario */
enum { R_TITLE, R_TEXT, R_SLIDER, R_CHOICE, R_SEP, R_TOGGLE, R_ITEM, R_BUTTON, R_ENTRY, R_STEPS, R_HEAD, R_LINK, R_BTNS, R_CAL };
typedef struct {
  int k, id, val;
  int x, y, w, h; /* lugar (y sin desplazar; los de abajo, desde el inicio del pie) */
  bool on, trash, muted, busy;
  char text[96], sub[160], icon[64], data[160];
} Row;

#define MAXROWS 64
static struct {
  bool open;
  int kind, n, hover, drag, scroll;
  int hpart;               /* que boton de la fila esta bajo el puntero (R_BTNS) */
  int body_h;
  bool expand, expand_in;  /* lista de salidas / de microfonos desplegada */
  char sel[96];            /* red Wi-Fi desplegada */
  Surf surf, *bar;
  int ax, aw, h;
  Row *r; /* MAXROWS filas, solo mientras el panel esta abierto */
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
  int cal; /* calendario: meses desde el actual */
} P = {.hover = -1, .drag = -1};

#define PW 360
#define PAD 12
#define MAXH 560
#define VAL_W 46
#define CAL_HEAD 40
#define CAL_WD 28
#define CAL_CELL 40
#define CAL_CW ((PW - 2 * PAD) / 7)

static void rebuild(void);

bool pane_open(void) { return P.open; }
int pane_kind(void) { return P.open ? P.kind : 0; }

/* ---------- filas ---------- */
static int row_h(int k) {
  switch (k) {
  case R_TITLE: return 32;
  case R_TEXT: case R_LINK: return 24;
  case R_SLIDER: return 38;
  case R_CHOICE: case R_ITEM: case R_HEAD: return 44;
  case R_TOGGLE: return 38;
  case R_BUTTON: case R_BTNS: return 40;
  case R_ENTRY: return 44;
  case R_STEPS: return 50;
  case R_CAL: return CAL_HEAD + CAL_WD + 6 * CAL_CELL + 4;
  default: return 13;
  }
}
/* acomoda las filas una bajo otra */
static void lay(void) {
  int y = PAD;
  for (int i = 0; i < P.n; i++) {
    Row *r = &P.r[i];
    r->x = 0; r->w = PW; r->y = y; r->h = row_h(r->k);
    y += r->h;
  }
  P.body_h = y + PAD;
}
static int content_h(void) { return P.body_h; }
static int body_view(void) { return P.h; }
static int row_y(int i) { return P.r[i].y - P.scroll; }
static int row_at(int x, int y) {
  for (int i = 0; i < P.n; i++) {
    Row *r = &P.r[i];
    int t = row_y(i);
    if (y >= t && y < t + r->h && x >= r->x && x < r->x + r->w) return i;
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
    {"power-saver", "Best battery life", "Longer battery life"},
    {"balanced", "Balanced", "Everyday use"},
    {"performance", "Best performance", "Maximum power"},
};
static int prof_index(void) { /* -1 sin power-profiles-daemon */
  char *cur = NULL;
  int k = -1;
  if (sd_bus_get_property_string(G.sys, PP, PP_PATH, PP, "ActiveProfile", NULL, &cur) >= 0 && cur)
    for (int i = 0; i < 3; i++) if (!strcmp(cur, PROF[i][0])) k = i;
  free(cur);
  return k;
}
static void brightness_row(bool icon) {
  DIR *d;
  struct dirent *e;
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
  if (!P.bl[0]) return;
  char dir[300];
  snprintf(dir, sizeof dir, "/sys/class/backlight/%s", P.bl);
  char *c = line_of(dir, "brightness");
  Row *r = add(R_SLIDER, 1, NULL, NULL);
  r->val = c ? (int)((atol(c) * 100 + P.bl_max / 2) / P.bl_max) : 50;
  if (icon) snprintf(r->icon, sizeof r->icon, "display-brightness-symbolic");
  free(c);
}
/* como Windows 10: porcentaje, tiempo que queda, modo de energia con paradas y brillo */
static void battery_rows(void) {
  DIR *d = opendir("/sys/class/power_supply");
  struct dirent *e;
  bool found = false;
  while (d && (e = readdir(d))) {
    if (strncmp(e->d_name, "BAT", 3)) continue;
    char dir[300];
    snprintf(dir, sizeof dir, "/sys/class/power_supply/%s", e->d_name);
    char *cap = line_of(dir, "capacity"), *st = line_of(dir, "status");
    char t[96], sub[96] = "";
    snprintf(t, sizeof t, "%s%%", cap ? cap : "?");
    int64_t sec = 0;
    bool chg = st && !strcmp(st, "Charging");
    sd_bus_get_property_trivial(G.sys, "org.freedesktop.UPower", "/org/freedesktop/UPower/devices/DisplayDevice", "org.freedesktop.UPower.Device",
                                chg ? "TimeToFull" : "TimeToEmpty", NULL, 'x', &sec);
    int hh = (int)(sec / 3600), mm = (int)(sec % 3600 / 60);
    if (st && !strcmp(st, "Full")) snprintf(sub, sizeof sub, "Fully charged");
    else if (chg && sec > 0) { if (hh) snprintf(sub, sizeof sub, "Charging · %d h %d min until full", hh, mm); else snprintf(sub, sizeof sub, "Charging · %d min until full", mm); }
    else if (chg) snprintf(sub, sizeof sub, "Charging");
    else if (st && !strcmp(st, "Discharging") && sec > 0) { if (hh) snprintf(sub, sizeof sub, "%d h %d min remaining", hh, mm); else snprintf(sub, sizeof sub, "%d min remaining", mm); }
    else snprintf(sub, sizeof sub, "%s", st && !strcmp(st, "Discharging") ? "On battery" : "Plugged in");
    Row *r = add(R_TITLE, 0, t, NULL);
    snprintf(r->icon, sizeof r->icon, "%s", chg ? "battery-good-charging-symbolic" : "battery-good-symbolic");
    add(R_TEXT, 0, sub, NULL);
    free(cap); free(st);
    found = true;
    break;
  }
  if (d) closedir(d);
  if (!found) add(R_TITLE, 0, "Power", NULL);
  int k = prof_index();
  if (k >= 0) {
    char t[96];
    snprintf(t, sizeof t, "Power mode: %s", PROF[k][1]);
    add(R_SEP, 0, NULL, NULL);
    add(R_TEXT, 0, t, NULL);
    add(R_STEPS, 10, NULL, NULL)->val = k;
  }
  {
    int n0 = P.n;
    add(R_SEP, 0, NULL, NULL);
    add(R_TEXT, 0, "Brightness", NULL);
    int n1 = P.n;
    brightness_row(true);
    if (P.n == n1) P.n = n0; /* sin pantalla con brillo: fuera el titulo */
  }
  add(R_LINK, 20, "Power & sleep settings", NULL);
}
static void set_brightness(int pct) {
  if (!P.bl[0] || P.bl_max <= 0) return;
  long v = MAX(1, P.bl_max * pct / 100);
  sd_bus_call_method_async(G.sys, NULL, "org.freedesktop.login1", "/org/freedesktop/login1/session/auto",
                           "org.freedesktop.login1.Session", "SetBrightness", NULL, NULL, "ssu", "backlight", P.bl, (uint32_t)v);
}
static void set_profile(int k) { sd_bus_set_property(G.sys, PP, PP_PATH, PP, "ActiveProfile", NULL, "s", PROF[CLAMP(k, 0, 2)][0]); }
static void battery_act(Row *r, int part) {
  if (r->id == 10) set_profile(r->val);
  else if (r->id == 20) { pane_close(); open_settings("Power"); return; }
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
typedef struct { char path[128], name[96], icon[48]; bool paired, connected; int battery; } BtDev;
#define NM "org.freedesktop.NetworkManager"
static bool wifi_radio(void) { /* propiedad de NetworkManager: sin abrir nmcli */
  int on = 0;
  sd_bus_get_property_trivial(G.sys, NM, "/org/freedesktop/NetworkManager", NM, "WirelessEnabled", NULL, 'b', &on);
  return on;
}
static void wifi_query(bool rescan_sync);
static int wifi_set_done(sd_bus_message *m, void *u, sd_bus_error *e) {
  if (P.open && P.kind == PANE_NET) { wifi_query(false); rebuild(); }
  return 0;
}

/* ---------- calendario (clic en el reloj), como Windows 10: hora, fecha y el mes ---------- */
static void cal_rows(void) {
  time_t t = time(NULL);
  struct tm tm;
  localtime_r(&t, &tm);
  char s[96];
  strftime(s, sizeof s, S.clock24 ? "%H:%M" : "%I:%M %p", &tm);
  add(R_TITLE, 0, s[0] == '0' && !S.clock24 ? s + 1 : s, NULL);
  strftime(s, sizeof s, "%A, %B %e, %Y", &tm);
  char *d = s; /* "%e" deja un espacio delante de los dias de un digito */
  for (char *q = strstr(d, "  "); q; q = strstr(q, "  ")) memmove(q, q + 1, strlen(q));
  add(R_LINK, 1, d, NULL);
  add(R_SEP, 0, NULL, NULL);
  add(R_CAL, 2, NULL, NULL);
}
static void cal_month(int *y, int *m) { /* el mes que se ve */
  time_t t = time(NULL);
  struct tm tm;
  localtime_r(&t, &tm);
  int k = tm.tm_year * 12 + tm.tm_mon + P.cal;
  *y = k / 12 + 1900; *m = k % 12;
}
static int first_wday(void) { /* el primer dia de la semana segun el idioma (1 = domingo) */
  int d = 1;
#ifdef _NL_TIME_FIRST_WEEKDAY
  d = *nl_langinfo(_NL_TIME_FIRST_WEEKDAY);
#endif
  return d >= 1 && d <= 7 ? d - 1 : 0;
}
static void cal_paint(Ctx *c, int y) {
  int yy, mm;
  cal_month(&yy, &mm);
  struct tm tm = {.tm_year = yy - 1900, .tm_mon = mm, .tm_mday = 1, .tm_hour = 12};
  mktime(&tm);
  char s[64];
  strftime(s, sizeof s, "%B %Y", &tm);
  bool hot = P.hover >= 0 && P.r[P.hover].k == R_CAL;
  text_draw(c, F_BOLD, PAD, y, CAL_HEAD, 0, hot && P.hpart == 3 ? C_ACCENT_HI : C_FG, s);
  for (int b = 0; b < 2; b++) { /* flechas: mes anterior (arriba) y siguiente (abajo) */
    int bx = PW - PAD - 64 + b * 32;
    if (hot && P.hpart == b + 1) fill(c, bx, y + 4, 30, CAL_HEAD - 8, C_HOVER);
    for (int k = 0; k < 5; k++) {
      int ry = y + CAL_HEAD / 2 + (b ? k - 2 : 2 - k);
      fill(c, bx + 10 + k, ry, 1, 1, C_FG);
      fill(c, bx + 18 - k, ry, 1, 1, C_FG);
    }
  }
  int fw = first_wday(), cw = CAL_CW, x0 = PAD + (PW - 2 * PAD - 7 * cw) / 2;
  y += CAL_HEAD;
  for (int i = 0; i < 7; i++) {
    struct tm w = {.tm_wday = (fw + i) % 7};
    char a[16];
    strftime(a, sizeof a, "%a", &w);
    a[2] = 0;
    text_draw(c, F_NORMAL, x0 + i * cw + (cw - text_width(c, F_NORMAL, a)) / 2, y, CAL_WD, 0, C_FG, a);
  }
  y += CAL_WD;
  time_t now = time(NULL);
  struct tm today;
  localtime_r(&now, &today);
  static const int DM[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  bool leap = (yy % 4 == 0 && yy % 100) || yy % 400 == 0;
  int pm = (mm + 11) % 12, ppy = mm ? yy : yy - 1;
  bool pleap = (ppy % 4 == 0 && ppy % 100) || ppy % 400 == 0;
  int days = DM[mm] + (mm == 1 && leap), pdays = DM[pm] + (pm == 1 && pleap);
  int lead = (tm.tm_wday - fw + 7) % 7;
  bool this_month = today.tm_year == yy - 1900 && today.tm_mon == mm;
  for (int k = 0; k < 42; k++) {
    int day = k - lead + 1, cx = x0 + k % 7 * cw, cy = y + k / 7 * CAL_CELL;
    bool in = day >= 1 && day <= days, is_today = in && this_month && day == today.tm_mday;
    if (is_today) fill(c, cx + 2, cy + 2, cw - 4, CAL_CELL - 4, C_ACCENT);
    char n[4];
    snprintf(n, sizeof n, "%d", day < 1 ? pdays + day : day > days ? day - days : day);
    text_draw(c, F_NORMAL, cx + (cw - text_width(c, F_NORMAL, n)) / 2, cy, CAL_CELL, 0, in ? C_FG : C_DIM, n);
  }
}
static int cal_part(int x, int y) { /* 1 anterior, 2 siguiente, 3 el titulo (vuelve a hoy) */
  if (y >= CAL_HEAD) return 0;
  if (x >= PW - PAD - 64 && x < PW - PAD - 34) return 1;
  if (x >= PW - PAD - 32 && x < PW - PAD - 2) return 2;
  return x < PW / 2 ? 3 : 0;
}
static void cal_act(Row *r, int part) {
  if (r->id == 1) { pane_close(); open_settings("Taskbar"); return; }
  if (r->k != R_CAL || !part) return;
  P.cal = part == 1 ? P.cal - 1 : part == 2 ? P.cal + 1 : 0;
  surf_dirty(&P.surf);
}
void pane_tick(void) { if (P.open && P.kind == PANE_CAL) rebuild(); }

/* Centro de actividades: avisos y No molestar, de alto completo como Windows 10 */
static void notif_rows(void) {
  Row *title = add(R_TITLE, 2, "Notifications", NULL);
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
    Row *r = add(R_ITEM, 100 + i, v[i].summary, sub); /* sin icono: el Centro de actividades va solo con texto */
    snprintf(r->data, sizeof r->data, "%s", v[i].icon && v[i].icon[0] == '/' ? v[i].icon : v[i].entry ? v[i].entry : "");
    r->busy = v[i].icon && v[i].icon[0] == '/'; /* data es un archivo, no una app */
    shown++;
  }
  if (!shown) add(R_TEXT, 0, "No new notifications", NULL);
  else { snprintf(title->sub, sizeof title->sub, "Clear all"); title->val = (int)top; }
}
static void notif_act(Row *r, int part) {
  if (r->id == 1) {
    char *p = rt_file("labwc-dnd");
    if (dnd_on()) unlink(p);
    else { int fd = open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0600); if (fd >= 0) close(fd); }
    free(p);
    rebuild();
  } else if (r->id == 2) {
    if (!part || !r->sub[0]) return;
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
static Out *outs; /* 24, se piden al leer las tarjetas y se sueltan al cerrar */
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
  if (!outs && !(outs = calloc(24, sizeof *outs))) { free(out); return; }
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
/* como Windows 10: el dispositivo arriba (clic: despliega la lista de salidas) y un solo deslizador */
static void sound_rows(void) {
  Dev d[16];
  int n = pactl_list("sinks", d, 16);
  char *def = pactl_default("get-default-sink");
  /* "pactl list cards" es lo mas pesado: solo con la lista abierta o si el sonido va por HDMI (nombre de la tele) */
  if (P.expand || (def && strstr(def, "hdmi"))) read_cards();
  else nouts = nbts = 0;
  int di = -1;
  for (int i = 0; i < n; i++) if (def && !strcmp(d[i].name, def)) di = i;
  free(def);
  const char *tv = di >= 0 ? tv_of(&d[di]) : NULL;
  Row *h = add(R_HEAD, 4, di < 0 ? "No output device" : tv ? tv : d[di].desc[0] ? d[di].desc : d[di].name, NULL);
  h->on = P.expand;
  if (P.expand) {
    int shown = 0;
    for (int i = 0; i < n; i++) {
      const char *t = tv_of(&d[i]);
      Row *r = add(R_CHOICE, 200 + i, t ? t : d[i].desc[0] ? d[i].desc : d[i].name, t ? d[i].desc : NULL);
      r->on = i == di;
      snprintf(r->data, sizeof r->data, "%s", d[i].name);
      shown++;
    }
    for (int i = 0; i < nouts; i++) {
      Out *o = &outs[i];
      if (o->active || !o->usable || !o->profile[0]) continue;
      add(R_CHOICE, 400 + i, o->tv[0] ? o->tv : o->label, o->tv[0] ? o->label : "Click to use this output");
      shown++;
    }
    for (int i = 0; i < nbts; i++) { /* audifono conectado sin salida de audio: se ofrece igual */
      bool has = false;
      for (int k = 0; k < n; k++) if (!strncmp(d[k].name, "bluez_output.", 13) && strstr(d[k].name, bts[i].addr)) has = true;
      if (has) continue;
      add(R_CHOICE, 500 + i, bts[i].desc, "Bluetooth · click to use");
      shown++;
    }
    if (!shown) add(R_TEXT, 0, "No devices", NULL);
    add(R_SEP, 0, NULL, NULL);
  }
  Row *s = add(R_SLIDER, 1, NULL, NULL);
  s->val = di >= 0 ? d[di].vol : 0;
  s->muted = di >= 0 && d[di].mute;
  snprintf(s->icon, sizeof s->icon, "%s", s->muted ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic");
  /* microfono: igual, su dispositivo arriba (clic: lista) y su deslizador */
  n = pactl_list("sources", d, 16);
  def = pactl_default("get-default-source");
  di = -1;
  for (int i = 0; i < n; i++) if (def && !strcmp(d[i].name, def)) di = i;
  free(def);
  bool mon = di >= 0 && strlen(d[di].name) > 8 && !strcmp(d[di].name + strlen(d[di].name) - 8, ".monitor");
  add(R_SEP, 0, NULL, NULL);
  Row *hm = add(R_HEAD, 5, di < 0 || mon ? "No microphone" : d[di].desc[0] ? d[di].desc : d[di].name, NULL);
  hm->on = P.expand_in;
  if (P.expand_in) {
    int shown = 0;
    for (int i = 0; i < n; i++) {
      size_t L = strlen(d[i].name);
      if (L > 8 && !strcmp(d[i].name + L - 8, ".monitor")) continue; /* no son microfonos */
      Row *r = add(R_CHOICE, 300 + i, d[i].desc[0] ? d[i].desc : d[i].name, NULL);
      r->on = i == di;
      snprintf(r->data, sizeof r->data, "%s", d[i].name);
      shown++;
    }
    if (!shown) add(R_TEXT, 0, "No microphones", NULL);
    add(R_SEP, 0, NULL, NULL);
  }
  if (di >= 0 && !mon) {
    Row *m = add(R_SLIDER, 2, NULL, NULL);
    m->val = d[di].vol;
    m->muted = d[di].mute;
    snprintf(m->icon, sizeof m->icon, "%s", m->muted ? "microphone-sensitivity-muted-symbolic" : "audio-input-microphone-symbolic");
  }
  if (P.status[0]) add(R_TEXT, 0, P.status, NULL);
  add(R_LINK, 3, "Volume mixer", NULL);
}
/* arrastrar manda muchos valores: solo un pactl a la vez y al final siempre el ultimo */
static int vol_want[3] = {-1, -1, -1};
static bool vol_unmute[3];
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
  /* un solo pactl por paso; el silencio se quita aparte y solo si estaba puesto */
  if (vol_unmute[id]) {
    vol_unmute[id] = false;
    const char *u[] = {"pactl", id == 1 ? "set-sink-mute" : "set-source-mute", id == 1 ? "@DEFAULT_SINK@" : "@DEFAULT_SOURCE@", "0", NULL};
    spawn(u, -1);
  }
  const char *a[] = {"pactl", id == 1 ? "set-sink-volume" : "set-source-volume", id == 1 ? "@DEFAULT_SINK@" : "@DEFAULT_SOURCE@", pct, NULL};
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
  } else if (r->id == 4 || r->id == 5) {
    if (r->id == 4) P.expand = !P.expand;
    else P.expand_in = !P.expand_in;
    rebuild();
  } else if (r->id >= 500 && r->id - 500 < nbts) {
    P.expand = false;
    snprintf(P.status, sizeof P.status, "Connecting audio...");
    surf_dirty(&P.surf);
    bt_audio_use(bts[r->id - 500].addr, bt_audio_done);
  } else if (r->id >= 400 && r->id - 400 < nouts) {
    Out o = outs[r->id - 400];
    P.expand = false;
    use_output(&o);
    bar_refresh_volume();
    rebuild();
  } else if (r->id >= 200 && r->id < 400 && r->data[0]) {
    P.expand = P.expand_in = false;
    const char *a[] = {"pactl", r->id < 300 ? "set-default-sink" : "set-default-source", r->data, NULL};
    char *o = run_out(a);
    free(o);
    bar_refresh_volume();
    rebuild();
  }
}

/* ================= Bluetooth (BlueZ por D-Bus) ================= */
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

/* ================= Wi-Fi (NetworkManager por D-Bus: abrir el panel no lanza ningun proceso) ================= */
typedef struct { char ssid[96]; int signal; bool use, secured; } Net;
static bool wifi_on;
static char *wifi_known;    /* "nmcli connection show": solo al desplegar una red (para Olvidar / reconectar) */
static Net *wnets;          /* redes visibles, sin repetir, la conectada primero y luego por senal */
static int nwnets;
static char wdev[128];      /* dispositivo Wi-Fi */
static sd_event_source *wscan;
static void wifi_query(bool unused) {
  wifi_on = wifi_radio();
  free(wnets); wnets = NULL; nwnets = 0;
  wdev[0] = 0;
  sd_bus_message *m = NULL;
  if (!wifi_on || sd_bus_call_method(G.sys, NM, "/org/freedesktop/NetworkManager", NM, "GetDevices", NULL, &m, "") < 0) return;
  const char *dp;
  sd_bus_message_enter_container(m, 'a', "o");
  while (!wdev[0] && sd_bus_message_read(m, "o", &dp) > 0) {
    uint32_t type = 0;
    sd_bus_get_property_trivial(G.sys, NM, dp, NM ".Device", "DeviceType", NULL, 'u', &type);
    if (type == 2) snprintf(wdev, sizeof wdev, "%s", dp); /* 2 = Wi-Fi */
  }
  sd_bus_message_unref(m);
  m = NULL;
  if (!wdev[0]) return;
  char *active = NULL; /* es una ruta de objeto ("o"), no un texto: se lee aparte */
  sd_bus_message *am = NULL;
  const char *ao = NULL;
  if (sd_bus_get_property(G.sys, NM, wdev, NM ".Device.Wireless", "ActiveAccessPoint", NULL, &am, "o") >= 0 && sd_bus_message_read(am, "o", &ao) > 0)
    active = strdup(ao);
  sd_bus_message_unref(am);
  if (sd_bus_call_method(G.sys, NM, wdev, NM ".Device.Wireless", "GetAllAccessPoints", NULL, &m, "") < 0) { free(active); return; }
  wnets = calloc(40, sizeof *wnets);
  const char *ap;
  sd_bus_message_enter_container(m, 'a', "o");
  while (wnets && sd_bus_message_read(m, "o", &ap) > 0) {
    sd_bus_message *r = NULL;
    if (sd_bus_call_method(G.sys, NM, ap, "org.freedesktop.DBus.Properties", "GetAll", NULL, &r, "s", NM ".AccessPoint") < 0) continue;
    char ssid[96] = "";
    int strength = 0;
    uint32_t fl = 0, wpa = 0, rsn = 0;
    sd_bus_message_enter_container(r, 'a', "{sv}");
    while (sd_bus_message_enter_container(r, 'e', "sv") > 0) {
      const char *k;
      sd_bus_message_read(r, "s", &k);
      if (!strcmp(k, "Ssid")) {
        const void *b; size_t n = 0;
        sd_bus_message_enter_container(r, 'v', "ay");
        if (sd_bus_message_read_array(r, 'y', &b, &n) >= 0) snprintf(ssid, sizeof ssid, "%.*s", (int)MIN(n, sizeof ssid - 1), (const char *)b);
        sd_bus_message_exit_container(r);
      } else if (!strcmp(k, "Strength")) { uint8_t y = 0; sd_bus_message_read(r, "v", "y", &y); strength = y; }
      else if (!strcmp(k, "Flags")) sd_bus_message_read(r, "v", "u", &fl);
      else if (!strcmp(k, "WpaFlags")) sd_bus_message_read(r, "v", "u", &wpa);
      else if (!strcmp(k, "RsnFlags")) sd_bus_message_read(r, "v", "u", &rsn);
      else sd_bus_message_skip(r, "v");
      sd_bus_message_exit_container(r);
    }
    sd_bus_message_unref(r);
    if (!ssid[0]) continue; /* red oculta */
    bool use = active && !strcmp(active, ap);
    int j;
    for (j = 0; j < nwnets && strcmp(wnets[j].ssid, ssid); j++);
    if (j == nwnets) { if (nwnets == 40) continue; snprintf(wnets[nwnets++].ssid, sizeof wnets->ssid, "%s", ssid); }
    if (use || strength > wnets[j].signal) wnets[j].signal = strength;
    wnets[j].use |= use;
    wnets[j].secured |= (fl & 1) || wpa || rsn;
  }
  sd_bus_message_unref(m);
  free(active);
  for (int i = 0; i < nwnets; i++) /* en uso primero, luego por senal */
    for (int j = i + 1; j < nwnets; j++)
      if (wnets[j].use > wnets[i].use || (wnets[j].use == wnets[i].use && wnets[j].signal > wnets[i].signal)) { Net t = wnets[i]; wnets[i] = wnets[j]; wnets[j] = t; }
}
static bool is_known(const char *ssid) {
  if (!wifi_known) {
    const char *k[] = {"env", "LC_ALL=C", "nmcli", "--escape", "no", "-t", "-f", "TYPE,NAME", "connection", "show", NULL};
    wifi_known = run_out(k);
    if (!wifi_known) wifi_known = strdup("");
  }
  char want[128];
  snprintf(want, sizeof want, "802-11-wireless:%s\n", ssid);
  return strstr(wifi_known, want) != NULL;
}
/* busqueda nueva en segundo plano; la lista se vuelve a leer cuando NetworkManager ya tiene resultados */
static int wifi_scanned(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  wscan = NULL;
  if (P.open && P.kind == PANE_NET) { wifi_query(false); rebuild(); }
  return 0;
}
static void wifi_scan(void) {
  if (!wdev[0] || wscan) return;
  sd_bus_call_method_async(G.sys, NULL, NM, wdev, NM ".Device.Wireless", "RequestScan", NULL, NULL, "a{sv}", 0);
  wscan = timer_after(3500, wifi_scanned, NULL);
}
static void wifi_rows(void) {
  add(R_TOGGLE, 1, "Wi-Fi", NULL)->on = wifi_on;
  if (P.status[0]) add(R_TEXT, 0, P.status, NULL);
  add(R_SEP, 0, NULL, NULL);
  if (!wifi_on) { add(R_TEXT, 0, "Wi-Fi is turned off", NULL); return; }
  Net *nets = wnets;
  int n = nwnets;
  for (int i = 0; i < n; i++) {
    bool open_ = P.sel[0] && !strcmp(P.sel, nets[i].ssid), k = open_ && is_known(nets[i].ssid);
    const char *lvl = nets[i].signal > 75 ? "excellent" : nets[i].signal > 50 ? "good" : nets[i].signal > 25 ? "ok" : "weak";
    const char *sub = nets[i].use ? (nets[i].secured ? "Connected, secured" : "Connected") : nets[i].secured ? "Secured" : "Open";
    Row *r = add(R_ITEM, 100 + i, nets[i].ssid, sub);
    r->on = nets[i].use || open_;
    r->val = nets[i].use | k << 1 | nets[i].secured << 2;
    snprintf(r->icon, sizeof r->icon, "network-wireless-signal-%s-symbolic", lvl);
    snprintf(r->data, sizeof r->data, "%s", nets[i].ssid);
    if (!open_) continue;
    /* desplegada como en Windows 10: botones a la derecha, o la clave si hace falta */
    if (P.asking[0] && !strcmp(P.asking, nets[i].ssid)) {
      add(R_TEXT, 0, "Enter the network security key", NULL);
      Row *e = add(R_ENTRY, 3, NULL, NULL);
      snprintf(e->data, sizeof e->data, "%s", nets[i].ssid);
      continue;
    }
    Row *b = add(R_BTNS, 6, nets[i].use ? "Disconnect" : "Connect", k ? "Forget" : NULL);
    b->val = r->val;
    snprintf(b->data, sizeof b->data, "%s", nets[i].ssid);
  }
  if (!n) add(R_TEXT, 0, "No networks", NULL);
}
static void wifi_after(const char *out, int st, void *u) {
  free(wifi_known); wifi_known = NULL; /* pudo cambiar (olvidar, conectar a una nueva) */
  wifi_query(false);
  after_cmd(out, st, u);
}
static void wifi_cmd_refresh(const char *const argv[], const char *busy, const char *ok) {
  say(busy);
  capture(argv, wifi_after, (void *)ok);
}
static void wifi_kb_off(void) { /* el teclado vuelve a la app (solo se toma para escribir la clave) */
  if (!P.kb) return;
  P.kb = false;
  if (P.bar && P.bar->ls) {
    zwlr_layer_surface_v1_set_keyboard_interactivity(P.bar->ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    wl_surface_commit(P.bar->s);
  }
  kb_acquire(); /* Esc sigue cerrando el panel */
}
static void wifi_send(void) {
  if (!P.asking[0]) return;
  const char *a[] = {"nmcli", "device", "wifi", "connect", P.asking, "password", P.pw, NULL};
  wifi_cmd_refresh(a, "Connecting...", "Connected");
  P.asking[0] = 0;
  explicit_bzero(P.pw, sizeof P.pw);
  wifi_kb_off();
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
  if (r->id == 1) { /* encender/apagar por D-Bus, sin nmcli */
    r->on = !r->on;
    surf_dirty(&P.surf);
    sd_bus_call_method_async(G.sys, NULL, NM, "/org/freedesktop/NetworkManager", "org.freedesktop.DBus.Properties", "Set", wifi_set_done, NULL,
                             "ssv", NM, "WirelessEnabled", "b", (int)r->on);
  } else if (r->id == 3) {
    if (part == 1) wifi_send();
    else if (part == 2) { P.show_pw = !P.show_pw; rebuild(); }
  } else if (r->id == 6) {
    int f = r->val;
    if (part == 2) {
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
  } else if (r->id >= 100) { /* clic en una red: se despliega (otro clic la pliega) */
    bool same = P.sel[0] && !strcmp(P.sel, r->data);
    snprintf(P.sel, sizeof P.sel, "%s", same ? "" : r->data);
    if (P.asking[0] && strcmp(P.asking, P.sel)) { P.asking[0] = 0; explicit_bzero(P.pw, sizeof P.pw); wifi_kb_off(); }
    rebuild();
  }
}
static void act(Row *r, int part);
static void slide_to(int i, int x);
static int slider_x0(Row *r);
static int slider_w(Row *r);
static bool can_focus(Row *r) {
  return !(r->k == R_TEXT || r->k == R_SEP || r->k == R_ENTRY || (r->k == R_TITLE && !r->sub[0]));
}
/* teclado como Windows: flechas/Tab recorren, Enter o espacio activan, izquierda/derecha mueven deslizadores */
static void pane_nav(uint32_t sym) {
  int n = P.n, i = P.hover;
  if (!n) return;
  if (sym == XKB_KEY_Down || sym == XKB_KEY_Tab || sym == XKB_KEY_Up || sym == XKB_KEY_ISO_Left_Tab) {
    int d = sym == XKB_KEY_Up || sym == XKB_KEY_ISO_Left_Tab || (sym == XKB_KEY_Tab && kb_shift()) ? -1 : 1;
    for (int k = 0; k < n; k++) {
      i = i < 0 ? (d > 0 ? 0 : n - 1) : (i + d + n) % n;
      if (can_focus(&P.r[i])) break;
    }
    P.hover = i;
    Row *r = &P.r[i];
    P.hpart = r->k == R_BTNS || r->k == R_TITLE ? 1 : 0;
    { /* que se vea */
      int y = r->y - P.scroll;
      if (y < 0) P.scroll = r->y;
      else if (y + r->h > body_view()) P.scroll = r->y + r->h - body_view();
    }
    surf_dirty(&P.surf);
    return;
  }
  if (i < 0 || i >= n) return;
  Row *r = &P.r[i];
  if (sym == XKB_KEY_Left || sym == XKB_KEY_Right) {
    int d = sym == XKB_KEY_Right ? 1 : -1;
    if (r->k == R_STEPS) { int v = CLAMP(r->val + d, 0, 2); if (v != r->val) { r->val = v; act(r, 0); } }
    else if (r->k == R_SLIDER) slide_to(i, slider_x0(r) + slider_w(r) * CLAMP(r->val + d * 5, 0, 100) / 100 + (d > 0));
    else if (r->k == R_BTNS && r->sub[0]) { P.hpart = d < 0 ? 2 : 1; surf_dirty(&P.surf); }
    return;
  }
  if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) {
    if (r->k == R_SLIDER) act(r, 1); /* Enter en el volumen: silenciar */
    else if (r->k != R_STEPS) act(r, r->k == R_BTNS || r->k == R_TITLE ? MAX(P.hpart, 1) : 0);
  }
}
void pane_key(uint32_t sym, const char *utf8) {
  if (!P.open) return;
  if (!P.asking[0]) { if (sym == XKB_KEY_Escape) pane_close(); else pane_nav(sym); return; }
  size_t n = strlen(P.pw);
  if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { wifi_send(); return; }
  if (sym == XKB_KEY_Escape) { P.asking[0] = 0; explicit_bzero(P.pw, sizeof P.pw); wifi_kb_off(); rebuild(); return; }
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
    int y = row_y(i), h = r->h, w = f->w - 2 * PAD;
    if (y + h < 0 || y > f->h) continue;
    bool hot = i == P.hover;
    switch (r->k) {
    case R_TITLE: {
      int tx = PAD;
      if (r->icon[0]) { draw_icon(c, r->icon, PAD, y + (h - 20) / 2, 20); tx += 28; }
      text_draw(c, F_BOLD, tx, y, h, w - (tx - PAD) - 70, C_FG, r->text);
      if (r->sub[0]) { /* enlace a la derecha ("Clear all") */
        int lw = text_width(c, F_NORMAL, r->sub);
        text_draw(c, F_NORMAL, PW - PAD - lw, y, h, lw, hot ? C_FG : C_ACCENT_HI, r->sub);
      }
      break;
    }
    case R_LINK: text_draw(c, F_NORMAL, PAD, y, h, w, hot ? C_FG : C_ACCENT_HI, r->text); break;
    case R_HEAD: { /* dispositivo de sonido: clic despliega la lista, con flecha como en Windows 10 */
      if (hot) fill(c, PAD - 6, y + 2, w + 12, h - 4, C_HOVER);
      text_draw(c, F_NORMAL, PAD, y, h, w - 24, C_FG, r->text);
      for (int k = 0; k < 5; k++) { /* flecha de 9 px: hacia arriba desplegado, hacia abajo plegado */
        int yy = y + h / 2 + (r->on ? 2 - k : k - 2);
        fill(c, PW - PAD - 10 + k, yy, 1, 1, C_FG);
        fill(c, PW - PAD - 2 - k, yy, 1, 1, C_FG);
      }
      break;
    }
    case R_BTNS: { /* botones a la derecha: el principal con color */
      int bw = MAX(96, text_width(c, F_NORMAL, r->text) + 28), bx = PW - PAD - bw;
      fill(c, bx, y + 4, bw, h - 8, P.hover == i && P.hpart == 1 ? C_ACCENT_HI : C_ACCENT);
      text_draw(c, F_NORMAL, bx + (bw - text_width(c, F_NORMAL, r->text)) / 2, y + 4, h - 8, bw, C_WHITE, r->text);
      if (r->sub[0]) {
        int sw = MAX(96, text_width(c, F_NORMAL, r->sub) + 28), sx = bx - 8 - sw;
        fill(c, sx, y + 4, sw, h - 8, P.hover == i && P.hpart == 2 ? C_BTN_LINE : C_BTN);
        text_draw(c, F_NORMAL, sx + (sw - text_width(c, F_NORMAL, r->sub)) / 2, y + 4, h - 8, sw, C_FG, r->sub);
      }
      break;
    }
    case R_STEPS: { /* modo de energia: 3 paradas, como el deslizador de Windows 10 */
      int x0 = PAD + 6, sw = PW - 2 * PAD - 12, cy = y + 14, fx = x0 + sw * r->val / 2;
      fill(c, x0, cy - 1, sw, 2, 0xff999999);
      fill(c, x0, cy - 1, fx - x0, 2, C_ACCENT);
      for (int k = 0; k < 3; k++) fill(c, x0 + sw * k / 2 - (k == 2), cy + 6, 1, 5, 0xff999999);
      fill_round(c, fx - 4, cy - 12, 8, 24, 4, i == P.drag ? C_WHITE : C_ACCENT);
      text_draw(c, F_NORMAL, PAD, y + 28, 20, w / 2, C_DIM, "Best battery life");
      int lw = text_width(c, F_NORMAL, "Best performance");
      text_draw(c, F_NORMAL, PW - PAD - lw, y + 28, 20, lw, C_DIM, "Best performance");
      break;
    }
    case R_TEXT: text_draw(c, F_NORMAL, PAD, y, h, w, C_DIM, r->text); break;
    case R_CAL: cal_paint(c, y); break;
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
      int ix = r->icon[0] ? 32 : 4, tw = w - ix - (r->trash ? 28 : 0);
      if (r->icon[0]) draw_icon(c, r->icon, PAD + 2, y + (h - 20) / 2, 20);
      text_draw(c, r->on ? F_BOLD : F_NORMAL, PAD + ix, y + 4, 20, tw, C_FG, r->text);
      text_draw(c, F_NORMAL, PAD + ix, y + 22, 18, tw, C_DIM, r->sub);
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
  case PANE_CAL: cal_act(r, part); break;
  }
}
/* que parte de la fila: 1 = boton principal / enlace / icono, 2 = boton secundario */
static int part_at(Row *r, int x) {
  if (r->k == R_BTNS) {
    int bw = MAX(96, (int)strlen(r->text) * 7 + 28), bx = PW - PAD - bw; /* aprox. al ancho dibujado */
    if (x >= bx) return 1;
    if (r->sub[0] && x >= bx - 8 - MAX(96, (int)strlen(r->sub) * 7 + 28)) return 2;
    return 0;
  }
  if (r->k == R_TITLE) return r->sub[0] && x > PW - PAD - 90 ? 1 : 0;
  if (r->k == R_SLIDER) return r->icon[0] && x < PAD + 24 ? 1 : 0;
  return 0;
}
static void slide_to(int i, int x) {
  Row *r = &P.r[i];
  if (r->k == R_STEPS) {
    int v = CLAMP(((x - PAD - 6) * 2 + (PW - 2 * PAD - 12) / 2) / MAX(1, PW - 2 * PAD - 12), 0, 2);
    if (v != r->val) { r->val = v; surf_dirty(&P.surf); }
    return;
  }
  int v = CLAMP((x - slider_x0(r)) * 100 / MAX(1, slider_w(r)), P.kind == PANE_VOL ? 0 : 1, 100);
  if (v == r->val) return;
  r->val = v;
  if (r->muted && r->id < 3) vol_unmute[r->id] = true;
  r->muted = false;
  if (P.kind == PANE_VOL) sound_set(r->id, v);
  else set_brightness(v);
  surf_dirty(&P.surf);
}
static void pane_press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  int i = row_at(x, y);
  if (i < 0) return;
  Row *r = &P.r[i];
  int part = part_at(r, x);
  switch (r->k) {
  case R_SLIDER:
    if (part) { act(r, 1); return; } /* icono: silenciar */
    P.drag = i;
    slide_to(i, x);
    break;
  case R_STEPS: P.drag = i; slide_to(i, x); break;
  case R_ITEM: act(r, r->trash && x > PW - PAD - 28 ? 1 : 0); break;
  case R_ENTRY: {
    int bw = 78, ew = PW - 2 * PAD - bw - 8 - 30;
    if (x > PW - PAD - bw) act(r, 1);
    else if (x > PAD + ew) act(r, 2);
    break;
  }
  case R_BTNS: case R_TITLE: if (part) act(r, part); break;
  case R_CAL: act(r, cal_part(x, y - row_y(i))); break;
  case R_CHOICE: case R_TOGGLE: case R_BUTTON: case R_HEAD: case R_LINK: act(r, 0); break;
  }
}
static void pane_release(Surf *f, int x, int y, uint32_t button) {
  if (P.drag < 0) return;
  Row *r = &P.r[P.drag];
  P.drag = -1;
  if (r->k == R_STEPS) { act(r, 0); return; } /* el modo se cambia al soltar: un solo aviso a D-Bus */
  if (P.kind == PANE_VOL) bar_refresh_volume();
  surf_dirty(f);
}
static void pane_motion(Surf *f, int x, int y) {
  if (P.drag >= 0) { slide_to(P.drag, x); return; }
  int i = row_at(x, y), part = 0;
  if (i >= 0) {
    Row *r = &P.r[i];
    part = r->k == R_CAL ? cal_part(x, y - row_y(i)) : part_at(r, x);
    int k = r->k;
    if (k == R_TEXT || k == R_SEP || k == R_ENTRY || k == R_STEPS) i = -1;
    else if ((k == R_SLIDER || k == R_BTNS || k == R_TITLE || k == R_CAL) && !part) i = -1;
  }
  if (i != P.hover || part != P.hpart) { P.hover = i; P.hpart = part; surf_dirty(f); }
}
static void pane_leave(Surf *f) {
  P.drag = -1;
  if (P.hover >= 0) { P.hover = -1; surf_dirty(f); }
}
static void pane_scroll(Surf *f, int x, int y, int dir) {
  int i = row_at(x, y);
  if (i >= 0 && P.r[i].k == R_CAL) { P.cal += dir > 0 ? 1 : -1; surf_dirty(f); return; } /* rueda: otro mes */
  if (i >= 0 && P.r[i].k == R_SLIDER) { /* rueda sobre un slider: cambia el valor */
    Row *r = &P.r[i];
    r->val = CLAMP(r->val - dir * 5, P.kind == PANE_VOL ? 0 : 1, 100);
    if (P.kind == PANE_VOL) { if (r->muted && r->id < 3) vol_unmute[r->id] = true; r->muted = false; sound_set(r->id, r->val); }
    else set_brightness(r->val);
    surf_dirty(f);
    return;
  }
  int max = MAX(0, content_h() - body_view());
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
  case PANE_CAL: cal_rows(); break;
  }
  lay();
}
/* Windows 10: todos pegados a la derecha, encima de la barra; el Centro de actividades, de alto completo */
static int want_h(void) {
  if (P.kind == PANE_NOTIF) {
    Output *o = P.bar ? P.bar->out : NULL;
    int full = o && o->wall.h > BAR_H ? o->wall.h - BAR_H : MAXH;
    return full;
  }
  int h = content_h();
  if (P.kind == PANE_NET || P.kind == PANE_BT) h = MAX(h, 300);
  return MIN(h, MAXH);
}
static void place_popup(bool create) {
  int ax = P.bar->w - PW;
  if (create) surf_popup(&P.surf, P.bar, ax, 0, PW, BAR_H, PW, P.h, !S.bar_top);
  else surf_popup_resize(&P.surf, ax, 0, PW, BAR_H, PW, P.h, !S.bar_top);
}
static void rebuild(void) {
  if (!P.open) return;
  int hover = P.hover;
  build_rows();
  int h = want_h();
  if (h != P.h && P.surf.xp && P.kind != PANE_NOTIF) { P.h = h; place_popup(false); } /* la lista crecio o se encogio */
  P.hover = hover < P.n ? hover : -1;
  P.scroll = CLAMP(P.scroll, 0, MAX(0, content_h() - body_view()));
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
  free(P.r); P.r = NULL; P.n = 0;
  free(outs); outs = NULL; nouts = 0;
  free(wnets); wnets = NULL; nwnets = 0;
  if (wscan) { sd_event_source_unref(wscan); wscan = NULL; }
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
  P.cal = 0;
  P.bar = bar;
  P.ax = ax; P.aw = aw;
  P.scroll = 0;
  P.status[0] = 0;
  P.expand = P.expand_in = false;
  P.sel[0] = 0;
  if (!(P.r = calloc(MAXROWS, sizeof *P.r))) return;
  P.open = true; /* los constructores pueden llamar rebuild */
  if (kind == PANE_NET) wifi_query(false);
  if (kind == PANE_NOTIF) notify_seen();
  build_rows();
  if (!P.n) { P.open = false; free(P.r); P.r = NULL; return; }
  P.h = want_h(); /* lo que no cabe se desplaza con la rueda */
  surf_init(&P.surf);
  P.surf.paint = pane_paint;
  P.surf.press = pane_press;
  P.surf.release = pane_release;
  P.surf.motion = pane_motion;
  P.surf.leave = pane_leave;
  P.surf.scroll = pane_scroll;
  P.surf.closed = pane_done;
  bar_set_layer();
  place_popup(true);
  bar_dirty_all(); /* el boton de este panel queda marcado mientras esta abierto */
  kb_acquire(); /* Esc cierra */
  if (kind == PANE_NET) wifi_scan(); /* lista fresca en segundo plano */
}
