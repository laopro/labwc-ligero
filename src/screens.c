/* labwc-shell: pantallas que se conectan y desconectan.
 * - Al aparecer una pantalla se le aplica su resolucion/escala guardada (Settings > Display).
 * - Como en Windows: tapa cerrada con pantalla externa = se apaga la de la laptop; al abrirla o
 *   quitar la externa vuelve. Nunca se apaga la unica pantalla que queda. Usa wlr-randr y UPower. */
#include "shell.h"
#include <unistd.h>

static sd_event_source *debounce;
static bool lid_closed;

static bool internal(const char *n) { return !strncmp(n, "eDP", 3) || !strncmp(n, "LVDS", 4) || !strncmp(n, "DSI", 3); }

/* comandos guardados que toca aplicar; se corren en orden, uno tras otro */
static char *cmds[24];
static int ncmds;
static void add_cmd(const char *l) {
  if (ncmds < 20) cmds[ncmds++] = strdup(l);
}
/* solo las lineas "wlr-randr --output ESTA ..." del archivo monitors */
static void saved_mode(const char *conn) {
  char *p = path_join(G.cfg, "monitors"), *s = read_file(p, NULL), *sv = NULL, tag[64];
  free(p);
  snprintf(tag, sizeof tag, "wlr-randr --output %s ", conn);
  for (char *l = s ? strtok_r(s, "\n", &sv) : NULL; l; l = strtok_r(NULL, "\n", &sv))
    if (!strncmp(l, tag, strlen(tag))) add_cmd(l);
  free(s);
}
/* el acomodo guardado para exactamente las pantallas conectadas (archivo layouts) */
static void saved_layout(void) {
  Output *o;
  int count = 0;
  wl_list_for_each(o, &G.outputs, link) count++;
  if (count < 2) return;
  char *p = path_join(G.cfg, "layouts"), *s = read_file(p, NULL), *sv = NULL;
  free(p);
  for (char *l = s ? strtok_r(s, "\n", &sv) : NULL; l; l = strtok_r(NULL, "\n", &sv)) {
    if (strncmp(l, "wlr-randr ", 10)) continue;
    int n = 0;
    for (const char *q = l; (q = strstr(q, "--output ")); q += 9) n++;
    bool all = n == count;
    wl_list_for_each(o, &G.outputs, link) {
      char tag[64];
      snprintf(tag, sizeof tag, "--output %s ", o->conn);
      all = all && strstr(l, tag);
    }
    if (all) { add_cmd(l); break; }
  }
  free(s);
}
static void run_cmds(void) {
  if (!ncmds) return;
  const char *a[32] = {"sh", "-c", /* reintentos: una TV puede tardar en estar lista */
                       "for c; do for i in 1 2 3 4 5; do sh -c \"$c\" && break; sleep 1; done; done", "sh"};
  for (int i = 0; i < ncmds; i++) a[4 + i] = cmds[i];
  spawn(a, -1);
  while (ncmds) free(cmds[--ncmds]);
}
static void randr(const char *conn, const char *arg) {
  const char *a[] = {"wlr-randr", "--output", conn, arg, NULL};
  spawn(a, -1);
}

/* que pantalla de la laptop apagamos nosotros; en un archivo para que sobreviva si la barra se reinicia */
static void lid_policy(void) {
  char *flag = path_join(G.rt, "labwc-lid-off"), *off = read_file(flag, NULL);
  Output *o, *in = NULL;
  int ext = 0;
  wl_list_for_each(o, &G.outputs, link) {
    if (internal(o->conn)) in = o;
    else if (*o->conn) ext++;
  }
  if (lid_closed && in && ext) {
    FILE *f = fopen(flag, "we");
    if (f) { fputs(in->conn, f); fclose(f); }
    randr(in->conn, "--off");
  } else if (off && *off && !in && (!lid_closed || !ext)) {
    randr(off, "--on");
    unlink(flag);
  } else if (off && in && !lid_closed) unlink(flag);
  free(off);
  free(flag);
}

static int settled(sd_event_source *s, uint64_t t, void *u) {
  debounce = sd_event_source_unref(debounce);
  Output *o;
  bool fresh = false;
  wl_list_for_each(o, &G.outputs, link) {
    if (o->applied || !*o->conn) continue;
    o->applied = fresh = true;
    if (!(lid_closed && internal(o->conn))) saved_mode(o->conn);
  }
  if (fresh) saved_layout();
  run_cmds();
  lid_policy();
  if (G.user) notify_screens_changed();
  return 0;
}
/* espera a que el cambio termine (conectar una pantalla llega en varios pasos) */
void screens_changed(void) {
  debounce = sd_event_source_disable_unref(debounce);
  debounce = timer_after(700, settled, NULL);
}

static void lid_read(void) {
  int v = 0;
  if (sd_bus_get_property_trivial(G.sys, "org.freedesktop.UPower", "/org/freedesktop/UPower", "org.freedesktop.UPower", "LidIsClosed", NULL, 'b', &v) >= 0)
    lid_closed = v;
}
static int upower_changed(sd_bus_message *m, void *u, sd_bus_error *e) {
  bool was = lid_closed;
  lid_read();
  if (was != lid_closed) screens_changed();
  return 0;
}
/* al conectarse un audifono Bluetooth pasa a ser la salida, como en Windows */
static void bt_auto_done(const char *out, int st, void *u) { bar_refresh_volume(); }
static int bt_changed(sd_bus_message *m, void *u, sd_bus_error *e) {
  const char *iface = NULL, *path = sd_bus_message_get_path(m), *dev = path ? strstr(path, "/dev_") : NULL;
  if (!dev || sd_bus_message_read(m, "s", &iface) < 0 || strcmp(iface, "org.bluez.Device1")) return 0;
  if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char *k = NULL;
    int on = 0;
    sd_bus_message_read(m, "s", &k);
    if (k && !strcmp(k, "Connected") && sd_bus_message_read(m, "v", "b", &on) >= 0) {
      if (on && strlen(dev + 5) < 24) bt_audio_use(dev + 5, bt_auto_done);
    } else sd_bus_message_skip(m, "v");
    sd_bus_message_exit_container(m);
  }
  return 0;
}
void screens_init(void) {
  if (!G.sys) return;
  lid_read();
  sd_bus_match_signal(G.sys, NULL, "org.freedesktop.UPower", "/org/freedesktop/UPower", "org.freedesktop.DBus.Properties", "PropertiesChanged",
                      upower_changed, NULL);
  sd_bus_add_match(G.sys, NULL, "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='org.bluez.Device1'",
                   bt_changed, NULL);
}
