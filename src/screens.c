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
/* Bluetooth como en Windows, sin importar como se emparejo (panel, el propio audifono, otro programa):
 * todo dispositivo emparejado queda "de confianza" (se reconecta solo) y, si es de audio, se asegura
 * que el audio de verdad quede conectado y pase a ser la salida. Solo reacciona a avisos de BlueZ. */
/* OJO: aqui nada espera a BlueZ (todo asincrono). Mientras empareja, BlueZ le pregunta cosas a nuestro agente;
 * si la barra estuviera esperando una respuesta de BlueZ no le contestaria y el audio se quedaria trabado. */
static struct { char path[128], name[96]; int tries; bool busy; } bta;
static void bt_done_all(void) { bta.path[0] = 0; bta.busy = false; }
static int bt_ensure_later(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  bta.busy = false;
  if (bta.path[0]) bt_ensure(bta.path);
  return 0;
}
static int bt_reconnect(sd_event_source *s, uint64_t t, void *u);
static int bt_conn_reply(sd_bus_message *m, void *u, sd_bus_error *e) {
  /* el primer intento tras desconectar suele fallar al instante: se reintenta; si no, se vuelve a mirar */
  if (sd_bus_message_is_method_error(m, NULL) && ++bta.tries <= 8) { timer_after(4000, bt_reconnect, NULL); return 0; }
  timer_after(3000, bt_ensure_later, NULL);
  return 0;
}
static int bt_reconnect(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  sd_bus_call_method_async(G.sys, NULL, "org.bluez", bta.path, "org.bluez.Device1", "Connect", bt_conn_reply, NULL, "");
  return 0;
}
static int bt_disc_reply(sd_bus_message *m, void *u, sd_bus_error *e) {
  timer_after(3000, bt_reconnect, NULL);
  return 0;
}
static void bt_audio_ready(const char *out, int st, void *u) {
  bar_refresh_volume();
  if (out && !strncmp(out, "ok", 2)) { /* el audio ya sale por ahi */
    notify_local("bluetooth", bta.name[0] ? bta.name : "Bluetooth", "Connected and ready to use");
    bt_done_all();
    return;
  }
  if (++bta.tries > 8) {
    notify_local("bluetooth", bta.name[0] ? bta.name : "Bluetooth", "Couldn't connect the audio. Put it back in its case, take it out and try again");
    bt_done_all();
    return;
  }
  /* conectado "a medias" (sin audio): asi se quedan muchos audifonos al emparejar (p. ej. Redmi Buds) y
   * "Connect" solo responde "busy". Lo que si funciona es desconectar y volver a conectar. */
  sd_bus_call_method_async(G.sys, NULL, "org.bluez", bta.path, "org.bluez.Device1", "Disconnect", bt_disc_reply, NULL, "");
}
/* respuesta de GetAll(Device1): decide que hacer */
static int bt_got(sd_bus_message *m, void *u, sd_bus_error *e) {
  int paired = 0, bonded = 0, conn = 0, trusted = 0;
  bool audio = false;
  if (sd_bus_message_is_method_error(m, NULL) || sd_bus_message_enter_container(m, 'a', "{sv}") < 0) { bt_done_all(); return 0; }
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char *k = NULL, *sig = NULL;
    sd_bus_message_read(m, "s", &k);
    sd_bus_message_peek_type(m, NULL, &sig);
    int *b = !strcmp(k, "Paired") ? &paired : !strcmp(k, "Bonded") ? &bonded : !strcmp(k, "Connected") ? &conn : !strcmp(k, "Trusted") ? &trusted : NULL;
    if (b && sig && !strcmp(sig, "b")) sd_bus_message_read(m, "v", "b", b);
    else if ((!strcmp(k, "Alias") || !strcmp(k, "Icon")) && sig && !strcmp(sig, "s")) {
      const char *v = NULL;
      sd_bus_message_read(m, "v", "s", &v);
      if (!strcmp(k, "Alias")) snprintf(bta.name, sizeof bta.name, "%s", v);
      else if (v && !strncmp(v, "audio-", 6)) audio = true;
    } else if (!strcmp(k, "UUIDs") && sig && !strcmp(sig, "as")) {
      sd_bus_message_enter_container(m, 'v', "as");
      sd_bus_message_enter_container(m, 'a', "s");
      const char *id;
      while (sd_bus_message_read(m, "s", &id) > 0)
        if (!strncmp(id, "0000110b", 8) || !strncmp(id, "0000111e", 8) || !strncmp(id, "00001108", 8)) audio = true; /* audio, manos libres, auricular */
      sd_bus_message_exit_container(m);
      sd_bus_message_exit_container(m);
    } else sd_bus_message_skip(m, "v");
    sd_bus_message_exit_container(m);
  }
  if (!conn) { bt_done_all(); return 0; }
  if (!paired && !bonded) { /* se conecto antes de terminar de emparejar: volver a mirar en un rato */
    if (++bta.tries <= 10) timer_after(2000, bt_ensure_later, NULL); else bt_done_all();
    return 0;
  }
  if (!trusted) /* "de confianza": se reconecta solo la proxima vez, como en Windows */
    sd_bus_call_method_async(G.sys, NULL, "org.bluez", bta.path, "org.freedesktop.DBus.Properties", "Set", NULL, NULL, "ssv", "org.bluez.Device1", "Trusted", "b", 1);
  const char *dev = strstr(bta.path, "/dev_");
  if (!audio || !dev || strlen(dev + 5) >= 24) { bt_done_all(); return 0; }
  bt_audio_use(dev + 5, bt_audio_ready);
  return 0;
}
void bt_ensure(const char *path) {
  if (bta.busy) { if (strcmp(bta.path, path)) return; return; } /* ya se esta encargando (de uno a la vez) */
  if (!path || path == bta.path || !*path) path = bta.path; /* bt_ensure_later pasa bta.path: no copiarlo sobre si mismo */
  else {
    if (strcmp(bta.path, path)) { bta.tries = 0; bta.name[0] = 0; }
    snprintf(bta.path, sizeof bta.path, "%s", path);
  }
  if (!bta.path[0]) return;
  bta.busy = true;
  if (sd_bus_call_method_async(G.sys, NULL, "org.bluez", bta.path, "org.freedesktop.DBus.Properties", "GetAll", bt_got, NULL, "s", "org.bluez.Device1") < 0)
    bt_done_all(); /* nunca quedarse "ocupado" sin nada en marcha */
}
static int bt_changed(sd_bus_message *m, void *u, sd_bus_error *e) {
  const char *iface = NULL, *path = sd_bus_message_get_path(m);
  if (!path || !strstr(path, "/dev_") || sd_bus_message_read(m, "s", &iface) < 0 || strcmp(iface, "org.bluez.Device1")) return 0;
  if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
  bool act = false;
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char *k = NULL;
    int on = 0;
    sd_bus_message_read(m, "s", &k);
    if (k && (!strcmp(k, "Connected") || !strcmp(k, "Paired") || !strcmp(k, "Bonded") || !strcmp(k, "ServicesResolved")) && sd_bus_message_read(m, "v", "b", &on) >= 0) {
      if (on) act = true;
    } else {
      if (k && !strcmp(k, "UUIDs")) act = true; /* servicios recien leidos */
      sd_bus_message_skip(m, "v");
    }
    sd_bus_message_exit_container(m);
  }
  if (act) bt_ensure(path);
  return 0;
}
/* Agente de Bluetooth: sin uno, BlueZ no puede emparejar casi nada (audifonos, mandos...). Como en Windows,
 * lo pide el usuario desde el panel, asi que se acepta solo (sin PIN que escribir). */
static int ag_ok(sd_bus_message *m, void *u, sd_bus_error *e) { return sd_bus_reply_method_return(m, ""); }
static int ag_pin(sd_bus_message *m, void *u, sd_bus_error *e) { return sd_bus_reply_method_return(m, "s", "0000"); }
static int ag_passkey(sd_bus_message *m, void *u, sd_bus_error *e) { return sd_bus_reply_method_return(m, "u", 0); }
static const sd_bus_vtable AGENT[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Release", "", "", ag_ok, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPinCode", "o", "s", ag_pin, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPinCode", "os", "", ag_ok, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPasskey", "o", "u", ag_passkey, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPasskey", "ouq", "", ag_ok, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestConfirmation", "ou", "", ag_ok, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestAuthorization", "o", "", ag_ok, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AuthorizeService", "os", "", ag_ok, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Cancel", "", "", ag_ok, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};
static int ag_registered(sd_bus_message *m, void *u, sd_bus_error *e) {
  if (!sd_bus_message_is_method_error(m, NULL))
    sd_bus_call_method_async(G.sys, NULL, "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent", NULL, NULL, "o", "/labwc/agent");
  return 0;
}
static void bt_agent(void) {
  sd_bus_add_object_vtable(G.sys, NULL, "/labwc/agent", "org.bluez.Agent1", AGENT, NULL);
  sd_bus_call_method_async(G.sys, NULL, "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent", ag_registered, NULL, "os", "/labwc/agent",
                           "NoInputNoOutput");
}
/* si BlueZ se reinicia (o arranca despues que la barra) hay que volver a registrarse */
static int bluez_owner(sd_bus_message *m, void *u, sd_bus_error *e) {
  const char *name, *old, *now;
  if (sd_bus_message_read(m, "sss", &name, &old, &now) >= 0 && now && *now) bt_agent();
  return 0;
}
void screens_init(void) {
  if (!G.sys) return;
  lid_read();
  sd_bus_match_signal(G.sys, NULL, "org.freedesktop.UPower", "/org/freedesktop/UPower", "org.freedesktop.DBus.Properties", "PropertiesChanged",
                      upower_changed, NULL);
  sd_bus_add_match(G.sys, NULL, "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='org.bluez.Device1'",
                   bt_changed, NULL);
  sd_bus_add_match(G.sys, NULL, "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.bluez'", bluez_owner, NULL);
  bt_agent();
}
