/* labwc-popup: paneles de bateria, wifi, bluetooth y sonido. Solo existe mientras esta abierto. */
#include <gtk/gtk.h>
#include <gio/gdesktopappinfo.h>
#include <gtk-layer-shell.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <pulse/pulseaudio.h>
#include <pulse/glib-mainloop.h>
#include <json-glib/json-glib.h>
#include <stdlib.h>
#include <string.h>

#include "settings.h"
static int BAR = 40; static gboolean BAR_TOP; /* se leen de settings.ini */

static GtkWidget *body, *status, *head, *list, *sw, *entry;
static gulong sw_id;
static void (*refresh)(void);

/* ---------- utilidades de interfaz ---------- */
static void css_class(GtkWidget *w, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(w), c); }

static GtkWidget *label(const char *text, const char *cls) {
  GtkWidget *l = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(l), 30);
  if (cls) css_class(l, cls);
  return l;
}

static void say(const char *text) {
  gtk_label_set_text(GTK_LABEL(status), text);
  gtk_widget_set_visible(status, *text != 0);
}

static GtkWidget *vbox(int gap) { return gtk_box_new(GTK_ORIENTATION_VERTICAL, gap); }
static GtkWidget *hbox(int gap) { return gtk_box_new(GTK_ORIENTATION_HORIZONTAL, gap); }
static void add(GtkWidget *box, GtkWidget *w) { gtk_box_pack_start(GTK_BOX(box), w, FALSE, FALSE, 0); }
static void grow(GtkWidget *box, GtkWidget *w) { gtk_box_pack_start(GTK_BOX(box), w, TRUE, TRUE, 0); }
static void clear(GtkWidget *box) { gtk_container_foreach(GTK_CONTAINER(box), (GtkCallback)gtk_widget_destroy, NULL); }
static GtkWidget *icon(const char *name) { return gtk_image_new_from_icon_name(name, GTK_ICON_SIZE_MENU); }

/* accion ligada a un boton: funcion + hasta dos textos + una bandera */
typedef struct Act { void (*fn)(struct Act *); char *a, *b; int flag; } Act;
static void act_free(gpointer p, GClosure *c) { Act *x = p; g_free(x->a); g_free(x->b); g_free(x); }
static void act_run(GtkWidget *w, Act *x) {
  Act copy = {x->fn, g_strdup(x->a), g_strdup(x->b), x->flag}; /* la accion puede destruir el boton */
  copy.fn(&copy);
  g_free(copy.a); g_free(copy.b);
}
static void on_click(GtkWidget *b, void (*fn)(Act *), const char *a, const char *s, int flag) {
  Act *x = g_new0(Act, 1);
  x->fn = fn; x->a = g_strdup(a); x->b = g_strdup(s); x->flag = flag;
  g_signal_connect_data(b, "clicked", G_CALLBACK(act_run), x, act_free, 0);
}

static GtkWidget *row(const char *ico, const char *name, const char *sub, gboolean active, GtkWidget **main_btn) {
  GtkWidget *line = hbox(4), *b = gtk_button_new(), *h = hbox(10), *t = vbox(0);
  css_class(b, "row");
  if (active) css_class(b, "active");
  add(h, icon(ico));
  add(t, label(name, NULL));
  if (sub) add(t, label(sub, "dim"));
  grow(h, t);
  gtk_container_add(GTK_CONTAINER(b), h);
  grow(line, b);
  *main_btn = b;
  return line;
}

/* papelera: borrar pide un segundo clic */
static void trash_click(GtkWidget *b, gpointer armed_needed) {
  if (!g_object_get_data(G_OBJECT(b), "armed")) {
    g_object_set_data(G_OBJECT(b), "armed", b);
    css_class(b, "danger");
    say("Click the trash icon again to forget");
    g_signal_stop_emission_by_name(b, "clicked");
  }
}
static void add_trash(GtkWidget *line, void (*fn)(Act *), const char *a, const char *s) {
  GtkWidget *b = gtk_button_new();
  gtk_container_add(GTK_CONTAINER(b), icon("user-trash-symbolic"));
  g_signal_connect(b, "clicked", G_CALLBACK(trash_click), NULL); /* va primero: puede frenar la accion */
  on_click(b, fn, a, s, 0);
  add(line, b);
}

static void busy(const char *text) { say(text); gtk_widget_set_sensitive(body, FALSE); }
static void done(const char *text) { gtk_widget_set_sensitive(body, TRUE); say(text); if (refresh) refresh(); }

static GtkWidget *scroller(int max) {
  GtkWidget *s = gtk_scrolled_window_new(NULL, NULL), *b = vbox(2);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(s), TRUE);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(s), max);
  gtk_container_add(GTK_CONTAINER(s), b);
  add(body, s);
  return b;
}

/* ---------- procesos y D-Bus, siempre sin bloquear la ventana ---------- */
typedef void (*CmdDone)(gboolean ok, const char *out, const char *err, gpointer data);
typedef struct { CmdDone fn; gpointer data; } Cmd;

static void cmd_finish(GObject *src, GAsyncResult *res, gpointer p) {
  Cmd *c = p; char *out = NULL, *err = NULL;
  gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, &err, NULL) &&
                g_subprocess_get_successful(G_SUBPROCESS(src));
  if (c->fn) c->fn(ok, out ? out : "", err && *err ? err : out ? out : "", c->data);
  g_free(out); g_free(err); g_free(c); g_object_unref(src);
}
static void cmd(const char *const *argv, const char *input, CmdDone fn, gpointer data) {
  GError *e = NULL;
  GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
  if (!p) { if (fn) fn(FALSE, "", e->message, data); g_error_free(e); return; }
  Cmd *c = g_new(Cmd, 1); c->fn = fn; c->data = data;
  g_subprocess_communicate_utf8_async(p, input, NULL, cmd_finish, c);
}
#define CMD(input, fn, data, ...) do { const char *v_[] = {__VA_ARGS__, NULL}; cmd(v_, input, fn, data); } while (0)

static GDBusConnection *bus;
static void dbus(const char *name, const char *path, const char *iface, const char *method, GVariant *args, GAsyncReadyCallback cb, gpointer data) {
  if (bus) g_dbus_connection_call(bus, name, path, iface, method, args, NULL, G_DBUS_CALL_FLAGS_NONE, 40000, NULL, cb, data);
}
/* respuesta generica: muestra el resultado y refresca */
static void dbus_done(GObject *s, GAsyncResult *res, gpointer ok_text) {
  GError *e = NULL;
  GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(s), res, &e);
  if (v) { g_variant_unref(v); done(ok_text); return; }
  g_dbus_error_strip_remote_error(e);
  char *m = g_strconcat("Error: ", e->message, NULL);
  done(m); g_free(m); g_error_free(e);
}

/* ---------- bateria y brillo ---------- */
#define PP "org.freedesktop.UPower.PowerProfiles"
#define PP_PATH "/org/freedesktop/UPower/PowerProfiles"
static char *bl_name;
static long bl_max;
static GtkWidget *pct, *profiles;

static char *read_file(const char *dir, const char *f) {
  char *p = g_build_filename(dir, f, NULL), *s = NULL;
  g_file_get_contents(p, &s, NULL, NULL);
  g_free(p);
  return s ? g_strstrip(s) : NULL;
}
static char *first_entry(const char *dir, const char *prefix) {
  GDir *d = g_dir_open(dir, 0, NULL); const char *n; char *r = NULL;
  while (d && (n = g_dir_read_name(d)))
    if (g_str_has_prefix(n, prefix)) { r = g_strdup(n); break; }
  if (d) g_dir_close(d);
  return r;
}
static void brightness_moved(GtkRange *r) {
  int v = gtk_range_get_value(r); char t[8];
  g_snprintf(t, sizeof t, "%d%%", v); gtk_label_set_text(GTK_LABEL(pct), t);
  dbus("org.freedesktop.login1", "/org/freedesktop/login1/session/auto", "org.freedesktop.login1.Session", "SetBrightness",
       g_variant_new("(ssu)", "backlight", bl_name, (guint32)MAX(1, bl_max * v / 100)), NULL, NULL);
}
static void profile_set(Act *x) {
  busy("Switching...");
  dbus(PP, PP_PATH, "org.freedesktop.DBus.Properties", "Set",
       g_variant_new("(ssv)", PP, "ActiveProfile", g_variant_new_string(x->a)), dbus_done, "");
}
static void profile_got(GObject *s, GAsyncResult *res, gpointer u) {
  GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(s), res, NULL), *in = NULL;
  clear(profiles);
  if (!v) { add(profiles, label("Power profiles not available", "dim")); gtk_widget_show_all(profiles); return; }
  g_variant_get(v, "(v)", &in);
  const char *cur = g_variant_get_string(in, NULL);
  static const char *P[][4] = {{"power-saver", "power-profile-power-saver-symbolic", "Power saver", "Longer battery life"},
                               {"balanced", "power-profile-balanced-symbolic", "Balanced", "Everyday use"},
                               {"performance", "power-profile-performance-symbolic", "Performance", "Maximum power"}};
  for (int i = 0; i < 3; i++) {
    GtkWidget *b, *line = row(P[i][1], P[i][2], P[i][3], !strcmp(cur, P[i][0]), &b);
    on_click(b, profile_set, P[i][0], NULL, 0);
    add(profiles, line);
  }
  gtk_widget_show_all(profiles);
  g_variant_unref(in); g_variant_unref(v);
}
static void battery_refresh(void) {
  dbus(PP, PP_PATH, "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", PP, "ActiveProfile"), profile_got, NULL);
}
static void battery_build(void) {
  char *bat = first_entry("/sys/class/power_supply", "BAT");
  if (bat) {
    char *dir = g_build_filename("/sys/class/power_supply", bat, NULL), *cap = read_file(dir, "capacity"), *st = read_file(dir, "status");
    const char *es = !g_strcmp0(st, "Charging") ? "Charging" : !g_strcmp0(st, "Discharging") ? "On battery" : !g_strcmp0(st, "Full") ? "Full" : "Plugged in";
    char *t = g_strdup_printf("%s%% · %s", cap ? cap : "?", es);
    add(body, label(t, "dim"));
    g_free(t); g_free(dir); g_free(cap); g_free(st); g_free(bat);
  }
  bl_name = first_entry("/sys/class/backlight", "");
  if (bl_name) {
    char *dir = g_build_filename("/sys/class/backlight", bl_name, NULL), *m = read_file(dir, "max_brightness"), *n = read_file(dir, "brightness");
    bl_max = m ? atol(m) : 100;
    int now = n && bl_max ? (int)((atol(n) * 100 + bl_max / 2) / bl_max) : 50;
    add(body, label("Brightness", "section"));
    GtkWidget *h = hbox(8), *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(s), FALSE);
    gtk_range_set_value(GTK_RANGE(s), now);
    char t[8]; g_snprintf(t, sizeof t, "%d%%", now);
    pct = gtk_label_new(t); gtk_label_set_width_chars(GTK_LABEL(pct), 4); gtk_label_set_xalign(GTK_LABEL(pct), 1);
    g_signal_connect(s, "value-changed", G_CALLBACK(brightness_moved), NULL);
    add(h, icon("display-brightness-symbolic")); grow(h, s); add(h, pct); add(body, h);
    g_free(dir); g_free(m); g_free(n);
  }
  add(body, label("Power profile", "section"));
  profiles = vbox(2); add(body, profiles);
  refresh = battery_refresh;
}

/* ---------- interruptor comun ---------- */
static void set_switch(gboolean on) {
  g_signal_handler_block(sw, sw_id);
  gtk_switch_set_active(GTK_SWITCH(sw), on);
  g_signal_handler_unblock(sw, sw_id);
}
static void radio_base(const char *search, void (*find)(Act *), const char *tool, void (*toggled)(GObject *, GParamSpec *));
static void advanced(Act *x) {
  const char *v[] = {"foot", "-e", x->a, NULL};
  g_spawn_async(NULL, (char **)v, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
  gtk_main_quit();
}
static void radio_base(const char *search, void (*find)(Act *), const char *tool, void (*toggled)(GObject *, GParamSpec *)) {
  sw = gtk_switch_new(); gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
  sw_id = g_signal_connect(sw, "notify::active", G_CALLBACK(toggled), NULL);
  gtk_box_pack_end(GTK_BOX(head), sw, FALSE, FALSE, 0);
  list = scroller(300);
  add(list, label("Loading...", "dim"));
  GtkWidget *f = hbox(6), *a = gtk_button_new_with_label(search), *b = gtk_button_new_with_label("Advanced");
  gtk_box_set_homogeneous(GTK_BOX(f), TRUE);
  on_click(a, find, NULL, NULL, 0); on_click(b, advanced, tool, NULL, 0);
  grow(f, a); grow(f, b); add(body, f);
}

/* ---------- wifi (via nmcli) ---------- */
typedef struct { char *ssid; int use, signal, secured; } Net;
static struct { int pending, gen; gboolean on; char *nets, *known; } W;
static char *asking;

static void net_free(gpointer p) { Net *n = p; g_free(n->ssid); g_free(n); }
static gboolean is_known(char **known, const char *ssid) {
  for (int i = 0; known[i]; i++)
    if (g_str_has_prefix(known[i], "802-11-wireless:") && !strcmp(known[i] + 16, ssid)) return TRUE;
  return FALSE;
}
static char **g_known;
static int net_cmp(gconstpointer a, gconstpointer b) {
  const Net *x = *(Net *const *)a, *y = *(Net *const *)b;
  if (x->use != y->use) return y->use - x->use;
  int kx = is_known(g_known, x->ssid), ky = is_known(g_known, y->ssid);
  return kx != ky ? ky - kx : y->signal - x->signal;
}

static void wifi_done(gboolean ok, const char *out, const char *err, gpointer ok_text) {
  char *m = ok ? g_strdup(ok_text) : g_strconcat("Error: ", err, NULL);
  done(g_strstrip(m)); g_free(m); g_free(ok_text);
}
/* si la clave nueva falla, no dejar guardada la conexion */
static void wifi_new_done(gboolean ok, const char *out, const char *err, gpointer ssid) {
  if (!ok) CMD(NULL, NULL, NULL, "nmcli", "connection", "delete", "id", ssid);
  wifi_done(ok, out, err, g_strdup_printf("Connected to %s", (char *)ssid));
  g_free(ssid);
}
static void wifi_forget(Act *x) { busy("Forgetting..."); CMD(NULL, wifi_done, g_strdup("Network forgotten"), "nmcli", "connection", "delete", "id", x->a); }
static void wifi_send(void) {
  const char *pw = gtk_entry_get_text(GTK_ENTRY(entry));
  if (!*pw || !asking) return;
  char *in = g_strconcat(pw, "\n", NULL), *s = asking; asking = NULL;
  busy("Connecting...");
  CMD(in, wifi_new_done, s, "nmcli", "--ask", "device", "wifi", "connect", s);
  g_free(in);
}
static void reveal(GtkWidget *b) { gtk_entry_set_visibility(GTK_ENTRY(entry), !gtk_entry_get_visibility(GTK_ENTRY(entry))); }
static void wifi_render(void);
static void wifi_click(Act *x) { /* flag: 1 en uso, 2 guardada, 4 protegida */
  if (x->flag & 1) { busy("Disconnecting..."); CMD(NULL, wifi_done, g_strdup("Disconnected"), "nmcli", "connection", "down", "id", x->a); }
  else if (x->flag & 2) { busy("Connecting..."); CMD(NULL, wifi_done, g_strdup_printf("Connected to %s", x->a), "nmcli", "connection", "up", "id", x->a); }
  else if (x->flag & 4) { g_free(asking); asking = g_strdup(x->a); wifi_render(); }
  else { busy("Connecting..."); CMD(NULL, wifi_done, g_strdup_printf("Connected to %s", x->a), "nmcli", "device", "wifi", "connect", x->a); }
}
static void wifi_render(void) {
  char *typed = entry && asking ? g_strdup(gtk_entry_get_text(GTK_ENTRY(entry))) : NULL;
  clear(list); entry = NULL;
  char **lines = g_strsplit(W.nets ? W.nets : "", "\n", -1), **known = g_strsplit(W.known ? W.known : "", "\n", -1);
  GPtrArray *nets = g_ptr_array_new_with_free_func(net_free);
  for (int i = 0; lines[i]; i++) {
    char **f = g_strsplit(lines[i], ":", 4);
    if (g_strv_length(f) == 4 && *f[3]) {
      Net *n = NULL;
      for (guint j = 0; j < nets->len; j++) if (!strcmp(((Net *)nets->pdata[j])->ssid, f[3])) n = nets->pdata[j];
      gboolean use = *f[0] == '*';
      if (!n) { n = g_new0(Net, 1); n->ssid = g_strdup(f[3]); g_ptr_array_add(nets, n); }
      if (use || !n->signal) { n->use = use; n->signal = atoi(f[1]); n->secured = *f[2] && strcmp(f[2], "--"); }
    }
    g_strfreev(f);
  }
  g_known = known; g_ptr_array_sort(nets, net_cmp);
  GtkWidget *focus = NULL;
  for (guint i = 0; i < nets->len; i++) {
    Net *n = nets->pdata[i];
    int k = is_known(known, n->ssid);
    const char *lvl = n->signal > 75 ? "excellent" : n->signal > 50 ? "good" : n->signal > 25 ? "ok" : "weak";
    char *ico = g_strdup_printf("network-wireless-signal-%s-symbolic", lvl);
    char *sub = g_strdup_printf("%s · %d%%", n->use ? "Connected · click to disconnect" : k ? "Saved" : n->secured ? "Secured" : "Open", n->signal);
    GtkWidget *b, *line = row(ico, n->ssid, sub, n->use, &b);
    on_click(b, wifi_click, n->ssid, NULL, n->use | k << 1 | n->secured << 2);
    if (k) add_trash(line, wifi_forget, n->ssid, NULL);
    add(list, line);
    if (asking && !strcmp(asking, n->ssid)) {
      GtkWidget *h = hbox(4), *eye = gtk_button_new(), *go = gtk_button_new_with_label("Connect");
      focus = entry = gtk_entry_new();
      gtk_entry_set_visibility(GTK_ENTRY(entry), FALSE);
      gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Password");
      if (typed) gtk_entry_set_text(GTK_ENTRY(entry), typed);
      gtk_container_add(GTK_CONTAINER(eye), icon("view-reveal-symbolic"));
      css_class(go, "accent");
      g_signal_connect(entry, "activate", G_CALLBACK(wifi_send), NULL);
      g_signal_connect(go, "clicked", G_CALLBACK(wifi_send), NULL);
      g_signal_connect(eye, "clicked", G_CALLBACK(reveal), NULL);
      grow(h, entry); add(h, eye); add(h, go); add(list, h);
    }
    g_free(ico); g_free(sub);
  }
  if (!nets->len) add(list, label(W.on ? "No networks" : "Wi-Fi is off", "dim"));
  gtk_widget_show_all(list);
  if (focus) { gtk_widget_grab_focus(focus); gtk_editable_set_position(GTK_EDITABLE(focus), -1); }
  g_ptr_array_free(nets, TRUE); g_strfreev(lines); g_strfreev(known); g_free(typed);
}
static void wifi_part(gboolean ok, const char *out, const char *err, gpointer data) {
  int what = GPOINTER_TO_INT(data) & 3, gen = GPOINTER_TO_INT(data) >> 2;
  if (gen != W.gen) return; /* respuesta vieja */
  if (what == 0) { W.on = g_str_has_prefix(out, "enabled"); set_switch(W.on); }
  else { char **d = what == 1 ? &W.nets : &W.known; g_free(*d); *d = g_strdup(out); }
  if (--W.pending == 0) {
    if (!strcmp(gtk_label_get_text(GTK_LABEL(status)), "Searching for networks...")) say("");
    wifi_render();
  }
}
static void wifi_scan(const char *rescan) {
  int g = ++W.gen << 2; W.pending = 3;
  CMD(NULL, wifi_part, GINT_TO_POINTER(g | 0), "nmcli", "radio", "wifi");
  CMD(NULL, wifi_part, GINT_TO_POINTER(g | 1), "nmcli", "--escape", "no", "-t", "-f", "IN-USE,SIGNAL,SECURITY,SSID", "device", "wifi", "list", "--rescan", rescan);
  CMD(NULL, wifi_part, GINT_TO_POINTER(g | 2), "nmcli", "--escape", "no", "-t", "-f", "TYPE,NAME", "connection", "show");
}
static void wifi_refresh(void) { wifi_scan("auto"); }
static void wifi_search(Act *x) { g_clear_pointer(&asking, g_free); say("Searching for networks..."); wifi_scan("yes"); }
static gboolean wifi_later(gpointer u) { wifi_scan("yes"); return FALSE; }
static void wifi_toggled(GObject *o, GParamSpec *p) {
  gboolean on = gtk_switch_get_active(GTK_SWITCH(o));
  busy(on ? "Turning on..." : "Turning off...");
  CMD(NULL, wifi_done, g_strdup(""), "nmcli", "radio", "wifi", on ? "on" : "off");
  if (on) g_timeout_add_seconds(4, wifi_later, NULL); /* la radio tarda en ver redes */
}
static gboolean wifi_fresh(gpointer u) { if (gtk_widget_get_sensitive(body)) wifi_scan("auto"); return FALSE; }
static void wifi_build(void) {
  radio_base("Search networks", wifi_search, "nmtui", wifi_toggled);
  refresh = wifi_refresh;
  wifi_scan("no"); /* primero lo que ya se conoce: aparece al instante */
  g_timeout_add(700, wifi_fresh, NULL); /* y luego se completa sola */
}

/* ---------- bluetooth (BlueZ por D-Bus, sin procesos) ---------- */
#define BZ "org.bluez"
static char *adapter;
static guint scan_timer;
static int scan_ticks;
static void bt_refresh(void);

static void bz_call(const char *path, const char *iface, const char *m, GVariant *args, const char *ok) {
  dbus(BZ, path, iface, m, args, dbus_done, (gpointer)ok);
}
static void bz_set(const char *path, const char *iface, const char *prop, gboolean v, const char *ok) {
  bz_call(path, "org.freedesktop.DBus.Properties", "Set", g_variant_new("(ssv)", iface, prop, g_variant_new_boolean(v)), ok);
}
static void bt_toggle_dev(Act *x) {
  busy(x->flag ? "Disconnecting..." : "Connecting...");
  bz_call(x->a, "org.bluez.Device1", x->flag ? "Disconnect" : "Connect", NULL, x->flag ? "Disconnected" : "Connected");
}
static void bt_forget(Act *x) { busy("Forgetting..."); bz_call(adapter, "org.bluez.Adapter1", "RemoveDevice", g_variant_new("(o)", x->a), "Forgotten"); }
static void bt_paired(GObject *s, GAsyncResult *res, gpointer path) {
  GError *e = NULL;
  GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(s), res, &e);
  if (v) {
    g_variant_unref(v);
    dbus(BZ, path, "org.freedesktop.DBus.Properties", "Set", g_variant_new("(ssv)", "org.bluez.Device1", "Trusted", g_variant_new_boolean(TRUE)), NULL, NULL);
    bz_call(path, "org.bluez.Device1", "Connect", NULL, "Connected");
  } else {
    g_dbus_error_strip_remote_error(e);
    char *m = g_strconcat("Error: ", e->message, NULL); done(m); g_free(m); g_error_free(e);
  }
  g_free(path);
}
static void bt_pair(Act *x) { busy("Pairing..."); dbus(BZ, x->a, "org.bluez.Device1", "Pair", NULL, bt_paired, g_strdup(x->a)); }

static gboolean prop_bool(GVariant *props, const char *k) { gboolean b = FALSE; g_variant_lookup(props, k, "b", &b); return b; }

static void bt_got(GObject *s, GAsyncResult *res, gpointer u) {
  GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(s), res, NULL);
  clear(list);
  g_clear_pointer(&adapter, g_free);
  gboolean powered = FALSE; int rows = 0;
  GtkWidget *on_box = vbox(2), *paired_box = vbox(2), *new_box = vbox(2);
  add(list, on_box); add(list, paired_box); add(list, new_box);
  if (v) {
    GVariantIter *objs, *ifaces; const char *path, *iface; GVariant *props;
    g_variant_get(v, "(a{oa{sa{sv}}})", &objs);
    while (g_variant_iter_loop(objs, "{&oa{sa{sv}}}", &path, &ifaces)) {
      while (g_variant_iter_loop(ifaces, "{&s@a{sv}}", &iface, &props)) {
        if (!strcmp(iface, "org.bluez.Adapter1") && !adapter) { adapter = g_strdup(path); powered = prop_bool(props, "Powered"); }
        if (strcmp(iface, "org.bluez.Device1")) continue;
        const char *name = NULL, *alias = NULL;
        g_variant_lookup(props, "Name", "&s", &name); g_variant_lookup(props, "Alias", "&s", &alias);
        gboolean paired = prop_bool(props, "Paired"), con = prop_bool(props, "Connected");
        GtkWidget *b, *line;
        if (paired) {
          line = row("bluetooth-active-symbolic", alias ? alias : path, con ? "Connected · click to disconnect" : "Paired", con, &b);
          on_click(b, bt_toggle_dev, path, NULL, con);
          add_trash(line, bt_forget, path, NULL);
          add(con ? on_box : paired_box, line); rows++;
        } else if (scan_timer && name) {
          line = row("list-add-symbolic", name, "New · click to pair", FALSE, &b);
          on_click(b, bt_pair, path, NULL, 0);
          add(new_box, line); rows++;
        }
      }
    }
    g_variant_iter_free(objs); g_variant_unref(v);
  }
  set_switch(powered);
  if (!adapter) add(list, label("No Bluetooth adapter", "dim"));
  else if (!powered) { clear(list); add(list, label("Bluetooth is off", "dim")); }
  else if (!rows) add(list, label("No devices", "dim"));
  gtk_widget_show_all(list);
}
static void bt_refresh(void) { dbus(BZ, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL, bt_got, NULL); }
static gboolean bt_tick(gpointer u) {
  if (--scan_ticks > 0) { if (gtk_widget_get_sensitive(body)) bt_refresh(); return TRUE; }
  scan_timer = 0; say("");
  dbus(BZ, adapter, "org.bluez.Adapter1", "StopDiscovery", NULL, NULL, NULL);
  bt_refresh(); return FALSE;
}
static void bt_search(Act *x) {
  if (scan_timer || !adapter || !gtk_switch_get_active(GTK_SWITCH(sw))) return;
  say("Searching... put your device in pairing mode");
  /* la busqueda termina sola al cerrar el panel */
  dbus(BZ, adapter, "org.bluez.Adapter1", "StartDiscovery", NULL, NULL, NULL);
  scan_ticks = 15; scan_timer = g_timeout_add_seconds(2, bt_tick, NULL);
}
static void bt_power(gboolean on) { if (adapter) bz_set(adapter, "org.bluez.Adapter1", "Powered", on, ""); else done(""); }
static void bt_unblocked(gboolean ok, const char *o, const char *e, gpointer u) { bt_power(TRUE); }
static void bt_toggled(GObject *o, GParamSpec *p) {
  gboolean on = gtk_switch_get_active(GTK_SWITCH(o));
  busy(on ? "Turning on..." : "Turning off...");
  if (on) CMD(NULL, bt_unblocked, NULL, "rfkill", "unblock", "bluetooth"); else bt_power(FALSE);
}
static void bt_build(void) {
  radio_base("Find new devices", bt_search, "bluetui", bt_toggled);
  refresh = bt_refresh;
  bt_refresh();
}

/* ---------- sonido (libpulse directo, sin procesos) ---------- */
typedef struct { char *id, *desc, *active; GPtrArray *ports; pa_cvolume vol; int mute; } Dev; /* ports: pares nombre, descripcion */
static pa_context *pa;
static char *def_sink, *def_source;
static GPtrArray *sinks, *sources;
static GtkWidget *sound_box;
static void sound_query(void);

static void dev_free(gpointer p) { Dev *d = p; g_free(d->id); g_free(d->desc); g_free(d->active); g_ptr_array_free(d->ports, TRUE); g_free(d); }
static Dev *dev_new(GPtrArray *to, const char *id, const char *desc, const pa_cvolume *v, int mute) {
  Dev *d = g_new0(Dev, 1);
  d->id = g_strdup(id); d->desc = g_strdup(desc); d->vol = *v; d->mute = mute;
  d->ports = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(to, d);
  return d;
}
#define ADD_PORTS(d, i) do { \
  if ((i)->active_port) (d)->active = g_strdup((i)->active_port->name); \
  for (uint32_t p = 0; p < (i)->n_ports; p++) \
    if ((i)->ports[p]->available != PA_PORT_AVAILABLE_NO || (i)->ports[p] == (i)->active_port) { \
      g_ptr_array_add((d)->ports, g_strdup((i)->ports[p]->name)); \
      g_ptr_array_add((d)->ports, g_strdup((i)->ports[p]->description)); } } while (0)

static int percent(const pa_cvolume *v) { return (int)(((guint64)pa_cvolume_max(v) * 100 + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM); }

static void op(pa_operation *o) { if (o) pa_operation_unref(o); }
static void volume_moved(GtkRange *r, Dev *d) {
  int v = gtk_range_get_value(r); char t[8];
  g_snprintf(t, sizeof t, "%d%%", v); gtk_label_set_text(g_object_get_data(G_OBJECT(r), "pct"), t);
  pa_cvolume_scale(&d->vol, (pa_volume_t)((guint64)PA_VOLUME_NORM * v / 100)); /* conserva el balance */
  gboolean sink = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(r), "sink"));
  op(sink ? pa_context_set_sink_volume_by_name(pa, d->id, &d->vol, NULL, NULL)
          : pa_context_set_source_volume_by_name(pa, d->id, &d->vol, NULL, NULL));
}
static void mute_clicked(GtkWidget *b, Dev *d) {
  gboolean sink = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sink"));
  d->mute = !d->mute;
  op(sink ? pa_context_set_sink_mute_by_name(pa, d->id, d->mute, NULL, NULL)
          : pa_context_set_source_mute_by_name(pa, d->id, d->mute, NULL, NULL));
  const char *n = sink ? (d->mute ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic")
                       : (d->mute ? "microphone-sensitivity-muted-symbolic" : "microphone-sensitivity-high-symbolic");
  gtk_image_set_from_icon_name(GTK_IMAGE(gtk_bin_get_child(GTK_BIN(b))), n, GTK_ICON_SIZE_MENU);
}
static void changed(pa_context *c, int ok, void *u) { sound_query(); }
static void use_device(Act *x) { /* a: dispositivo, b: puerto o NULL, flag: es salida */
  op(x->flag ? pa_context_set_default_sink(pa, x->a, NULL, NULL) : pa_context_set_default_source(pa, x->a, NULL, NULL));
  if (x->b) op(x->flag ? pa_context_set_sink_port_by_name(pa, x->a, x->b, NULL, NULL)
                       : pa_context_set_source_port_by_name(pa, x->a, x->b, NULL, NULL));
  op(pa_context_get_server_info(pa, NULL, NULL));
  changed(pa, 1, NULL);
}
static void section(const char *title, GPtrArray *devs, const char *def, gboolean sink) {
  add(sound_box, label(title, "section"));
  if (!devs->len) { add(sound_box, label("No devices", "dim")); return; }
  Dev *cur = devs->pdata[0];
  for (guint i = 0; i < devs->len; i++) {
    Dev *d = devs->pdata[i];
    gboolean is_def = !g_strcmp0(d->id, def);
    if (is_def) cur = d;
    for (guint p = 0; p < MAX(d->ports->len, 1); p += 2) {
      const char *port = d->ports->len ? d->ports->pdata[p] : NULL;
      gboolean on = is_def && (!port || !g_strcmp0(port, d->active));
      GtkWidget *b, *line = row(sink ? "audio-card-symbolic" : "audio-input-microphone-symbolic",
                                port ? d->ports->pdata[p + 1] : d->desc, port ? d->desc : NULL, on, &b);
      on_click(b, use_device, d->id, port, sink);
      add(sound_box, line);
    }
  }
  GtkWidget *h = hbox(8), *m = gtk_button_new(), *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
  gtk_container_add(GTK_CONTAINER(m), icon(sink ? (cur->mute ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic")
                                              : (cur->mute ? "microphone-sensitivity-muted-symbolic" : "microphone-sensitivity-high-symbolic")));
  gtk_widget_set_tooltip_text(m, "Mute");
  gtk_scale_set_draw_value(GTK_SCALE(s), FALSE);
  gtk_range_set_value(GTK_RANGE(s), percent(&cur->vol));
  char t[8]; g_snprintf(t, sizeof t, "%d%%", percent(&cur->vol));
  GtkWidget *l = gtk_label_new(t); gtk_label_set_width_chars(GTK_LABEL(l), 4); gtk_label_set_xalign(GTK_LABEL(l), 1);
  g_object_set_data(G_OBJECT(s), "pct", l);
  g_object_set_data(G_OBJECT(s), "sink", GINT_TO_POINTER(sink)); g_object_set_data(G_OBJECT(m), "sink", GINT_TO_POINTER(sink));
  g_signal_connect(s, "value-changed", G_CALLBACK(volume_moved), cur);
  g_signal_connect(m, "clicked", G_CALLBACK(mute_clicked), cur);
  add(h, m); grow(h, s); add(h, l); add(sound_box, h);
}
static void got_server(pa_context *c, const pa_server_info *i, void *u) {
  if (!i) return;
  g_free(def_sink); g_free(def_source);
  def_sink = g_strdup(i->default_sink_name); def_source = g_strdup(i->default_source_name);
}
static void got_sink(pa_context *c, const pa_sink_info *i, int eol, void *u) {
  if (eol || !i) return;
  Dev *d = dev_new(sinks, i->name, i->description, &i->volume, i->mute);
  ADD_PORTS(d, i);
}
static void got_source(pa_context *c, const pa_source_info *i, int eol, void *u) {
  if (!eol && i) {
    if (i->monitor_of_sink != PA_INVALID_INDEX) return;
    Dev *d = dev_new(sources, i->name, i->description, &i->volume, i->mute);
    ADD_PORTS(d, i);
    return;
  }
  /* ultima respuesta: las anteriores ya llegaron, se dibuja todo */
  clear(sound_box);
  section("Output", sinks, def_sink, TRUE);
  section("Input (microphone)", sources, def_source, FALSE);
  gtk_widget_show_all(sound_box);
}
static void sound_query(void) {
  clear(sound_box); /* antes de liberar los datos que usan los controles */
  g_ptr_array_set_size(sinks, 0); g_ptr_array_set_size(sources, 0);
  op(pa_context_get_server_info(pa, got_server, NULL));
  op(pa_context_get_sink_info_list(pa, got_sink, NULL));
  op(pa_context_get_source_info_list(pa, got_source, NULL));
}
static void pa_state(pa_context *c, void *u) {
  pa_context_state_t s = pa_context_get_state(c);
  if (s == PA_CONTEXT_READY) sound_query();
  else if (s == PA_CONTEXT_FAILED) say("Sound server not available");
}
static void sound_build(void) {
  sinks = g_ptr_array_new_with_free_func(dev_free); sources = g_ptr_array_new_with_free_func(dev_free);
  sound_box = scroller(460);
  pa_glib_mainloop *loop = pa_glib_mainloop_new(NULL);
  pa = pa_context_new(pa_glib_mainloop_get_api(loop), "labwc-popup");
  pa_context_set_state_callback(pa, pa_state, NULL);
  if (pa_context_connect(pa, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) < 0) say("Sound server not available");
}

/* ---------- ventana ---------- */
static const char *CSS =
  "window{background:transparent}"
  ".card{background:#1f2228;color:#e6e6e6;border:1px solid #3a3f4b;border-radius:8px;padding:12px;font:10pt 'Noto Sans'}"
  ".title{font-size:12pt;font-weight:bold}.section{font-weight:bold;margin-top:4px}.dim{color:#9aa0aa;font-size:9pt}"
  "button,entry{background:#2f333d;background-image:none;color:#e6e6e6;border:none;box-shadow:none;text-shadow:none;border-radius:5px;padding:5px 8px;min-height:20px}"
  "button:hover{background:#3d424f}button.row{background:transparent}button.row:hover{background:#2f333d}"
  "button.row.active,button.accent{background:#0078d4;color:#fff}button.row.active .dim{color:#dcefff}button.danger{background:#e81123}"
  "switch{background:#4a4f5b;border:none;border-radius:12px}switch:checked{background:#0078d4}"
  "switch slider{background:#fff;border:none;border-radius:10px;min-width:18px;min-height:18px;margin:2px}"
  "scale trough{background:#3d424f;border:none;border-radius:3px;min-height:5px}scale highlight{background:#0078d4;border-radius:3px}"
  "scale slider{background:#fff;border:none;box-shadow:none;border-radius:8px;min-width:15px;min-height:15px}"
  "*{transition:none}";

static gboolean outside(void) { gtk_main_quit(); return TRUE; }
static gboolean inside(void) { return TRUE; }
static gboolean key(GtkWidget *w, GdkEventKey *e) { if (e->keyval == GDK_KEY_Escape) { gtk_main_quit(); return TRUE; } return FALSE; }
/* ---------- notificaciones recientes (historial que escribe labwc-shell) ---------- */
static GtkWidget *notif_list;
static char *notif_mark_path(void) { return g_build_filename(g_get_user_runtime_dir(), "labwc-notif-cleared", NULL); }
static gint64 notif_mark(void) {
  char *p = notif_mark_path(), *s = NULL; gint64 v = 0;
  if (g_file_get_contents(p, &s, NULL, NULL)) v = g_ascii_strtoll(s, NULL, 10);
  g_free(p); g_free(s); return v;
}
static void notif_open(Act *x) { /* abre la imagen o la app que mando el aviso */
  if (x->a && g_file_test(x->a, G_FILE_TEST_IS_REGULAR)) {
    char *uri = g_filename_to_uri(x->a, NULL, NULL);
    g_app_info_launch_default_for_uri(uri, NULL, NULL); g_free(uri);
  } else if (x->b) {
    char *id = g_strconcat(x->b, ".desktop", NULL);
    GDesktopAppInfo *a = g_desktop_app_info_new(id);
    if (a) { g_app_info_launch(G_APP_INFO(a), NULL, NULL, NULL); g_object_unref(a); }
    g_free(id);
  } else return;
  gtk_main_quit();
}
static void notif_got(gboolean ok, const char *out, const char *err, gpointer u);
static void notif_refresh(void) {
  char *p = g_build_filename(g_get_user_runtime_dir(), "labwc-notif.json", NULL), *s = NULL;
  gboolean ok = g_file_get_contents(p, &s, NULL, NULL);
  notif_got(ok, s ? s : "[]", "", NULL);
  g_free(p); g_free(s);
}
static void notif_clear(Act *x) { /* el historial no se borra: se recuerda hasta que aviso se vio */
  char *p = notif_mark_path(), *v = g_strdup_printf("%d", x->flag);
  g_file_set_contents(p, v, -1, NULL); g_free(p); g_free(v);
  notif_refresh();
}
static void notif_got(gboolean ok, const char *out, const char *err, gpointer u) {
  clear(notif_list);
  JsonParser *jp = json_parser_new();
  JsonArray *arr = ok && json_parser_load_from_data(jp, out, -1, NULL) && JSON_NODE_HOLDS_ARRAY(json_parser_get_root(jp))
                   ? json_node_get_array(json_parser_get_root(jp)) : NULL;
  gint64 mark = notif_mark(), top = mark; int shown = 0;
  for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
    JsonObject *o = json_array_get_object_element(arr, i);
    gint64 id = json_object_get_int_member_with_default(o, "id", 0);
    if (id <= mark) continue;
    top = MAX(top, id);
    const char *sum = json_object_get_string_member_with_default(o, "summary", "");
    const char *body = json_object_get_string_member_with_default(o, "body", "");
    const char *app = json_object_get_string_member_with_default(o, "app_name", "");
    const char *ico = json_object_get_string_member_with_default(o, "app_icon", "");
    const char *ent = json_object_get_string_member_with_default(o, "desktop_entry", NULL);
    char *sub = g_strdup_printf("%s%s%s", *app && strcmp(app, "notify-send") ? app : "", *app && strcmp(app, "notify-send") && *body ? " · " : "", body);
    GtkWidget *b, *line = row(*ico && !g_path_is_absolute(ico) ? ico : "preferences-system-notifications-symbolic", sum, *sub ? sub : NULL, FALSE, &b);
    on_click(b, notif_open, g_path_is_absolute(ico) ? ico : NULL, ent, 0);
    add(notif_list, line); shown++;
    g_free(sub);
  }
  if (!shown) add(notif_list, label("No new notifications", "dim"));
  else {
    GtkWidget *c = gtk_button_new_with_label("Clear all");
    on_click(c, notif_clear, NULL, NULL, (int)top);
    add(notif_list, c);
  }
  gtk_widget_show_all(notif_list);
  g_object_unref(jp);
}
static char *dnd_path(void) { return g_build_filename(g_get_user_runtime_dir(), "labwc-dnd", NULL); }
static void dnd_toggled(GObject *o, GParamSpec *p) { /* labwc-shell mira este archivo en cada aviso */
  char *f = dnd_path();
  if (gtk_switch_get_active(GTK_SWITCH(o))) g_file_set_contents(f, "", 0, NULL); else g_unlink(f);
  g_free(f);
}
static void notif_build(void) {
  GtkWidget *h = hbox(8);
  sw = gtk_switch_new(); gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
  sw_id = g_signal_connect(sw, "notify::active", G_CALLBACK(dnd_toggled), NULL);
  grow(h, label("Do not disturb", NULL)); add(h, sw); add(body, h);
  notif_list = scroller(420);
  char *f = dnd_path();
  g_signal_handler_block(sw, sw_id);
  gtk_switch_set_active(GTK_SWITCH(sw), g_file_test(f, G_FILE_TEST_EXISTS));
  g_signal_handler_unblock(sw, sw_id);
  g_free(f);
  notif_refresh();
}

static gboolean quit(gpointer u) { gtk_main_quit(); return FALSE; }

/* selector de fondo: guarda la ruta y el escritorio la aplica solo */
static int wallpaper(void) {
  GtkWidget *d = gtk_file_chooser_dialog_new("Choose wallpaper", NULL, GTK_FILE_CHOOSER_ACTION_OPEN,
                                             "Solid color...", 1, "Cancel", GTK_RESPONSE_CANCEL, "Set as wallpaper", GTK_RESPONSE_ACCEPT, NULL);
  GtkFileFilter *f = gtk_file_filter_new();
  gtk_file_filter_set_name(f, "Pictures"); /* los que sabe leer labwc-shell */
  for (const char *const *e = (const char *const[]){"*.png", "*.jpg", "*.jpeg", "*.bmp", "*.gif", "*.PNG", "*.JPG", "*.JPEG", NULL}; *e; e++) gtk_file_filter_add_pattern(f, *e);
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
  const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
  if (pics) gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), pics);
  gtk_file_chooser_add_shortcut_folder(GTK_FILE_CHOOSER(d), "/usr/share/wallpapers", NULL);
  gtk_window_set_default_size(GTK_WINDOW(d), 800, 520);
  int r = gtk_dialog_run(GTK_DIALOG(d));
  if (r == 1) { /* color liso: casi no gasta memoria */
    gtk_widget_hide(d);
    GtkWidget *c = gtk_color_chooser_dialog_new("Wallpaper color", NULL);
    gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(c), FALSE);
    if (gtk_dialog_run(GTK_DIALOG(c)) == GTK_RESPONSE_OK) {
      GdkRGBA rgba; gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(c), &rgba);
      char *v = g_strdup_printf("#%02x%02x%02x", (int)(rgba.red * 255 + .5), (int)(rgba.green * 255 + .5), (int)(rgba.blue * 255 + .5));
      char *cfg = g_build_filename(g_get_user_config_dir(), "labwc", "wallpaper", NULL);
      g_file_set_contents(cfg, v, -1, NULL); g_free(cfg); g_free(v);
    }
    return 0;
  }
  if (r == GTK_RESPONSE_ACCEPT) {
    char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    char *cfg = g_build_filename(g_get_user_config_dir(), "labwc", "wallpaper", NULL);
    if (path) g_file_set_contents(cfg, path, -1, NULL);
    g_free(cfg); g_free(path);
  }
  return 0;
}

int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "";
  if (!strcmp(mode, "thumb") && argc == 4) { /* thumb entrada salida: miniatura de 96 px para el historial */
    GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(argv[2], 96, 96, TRUE, NULL);
    return p && gdk_pixbuf_save(p, argv[3], "png", NULL, "compression", "1", NULL) ? 0 : 1;
  }
  if (!strcmp(mode, "wallpaper")) {
    gtk_init(&argc, &argv);
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
    return wallpaper();
  }
  const char *title = !strcmp(mode, "bat") ? "Battery & brightness" : !strcmp(mode, "wifi") ? "Wi-Fi" : !strcmp(mode, "bt") ? "Bluetooth" : !strcmp(mode, "vol") ? "Sound" : !strcmp(mode, "notif") ? "Notifications" : NULL;
  if (!title) { g_printerr("usage: labwc-popup bat|wifi|bt|vol\n"); return 2; }
  /* arranque minimo: sin accesibilidad, sin portal, sin buscar otros backends */
  g_setenv("NO_AT_BRIDGE", "1", TRUE); g_setenv("GTK_USE_PORTAL", "0", TRUE);
  g_setenv("GIO_USE_VFS", "local", TRUE); g_setenv("LC_MESSAGES", "C.UTF-8", TRUE);
  gdk_set_allowed_backends("wayland");
  gtk_init(&argc, &argv);
  g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, "gtk-enable-animations", FALSE, NULL);
  GKeyFile *kf = settings_load();
  char *accent = setting_str(kf, "appearance", "accent", "#0078d4"), *icons = setting_str(kf, "appearance", "icon_theme", "Papirus-Dark");
  char *pos = setting_str(kf, "bar", "position", "bottom");
  BAR = setting_int(kf, "bar", "height", 40); BAR_TOP = !strcmp(pos, "top");
  g_object_set(gtk_settings_get_default(), "gtk-icon-theme-name", icons, NULL);
  char **parts = g_strsplit(CSS, "#0078d4", -1), *css_text = g_strjoinv(accent, parts); /* color de acento elegido */
  GtkCssProvider *css = gtk_css_provider_new();
  gtk_css_provider_load_from_data(css, css_text, -1, NULL);
  g_strfreev(parts); g_free(css_text); g_free(accent); g_free(icons); g_free(pos); g_key_file_free(kf);
  gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_USER + 1);

  GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_layer_init_for_window(GTK_WINDOW(win));
  gtk_layer_set_layer(GTK_WINDOW(win), GTK_LAYER_SHELL_LAYER_OVERLAY);
  for (int i = 0; i < GTK_LAYER_SHELL_EDGE_ENTRY_NUMBER; i++) gtk_layer_set_anchor(GTK_WINDOW(win), i, TRUE);
  gtk_layer_set_exclusive_zone(GTK_WINDOW(win), -1); /* tapa tambien la barra: cualquier clic fuera cierra */
  gtk_layer_set_keyboard_mode(GTK_WINDOW(win), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
  GdkVisual *vis = gdk_screen_get_rgba_visual(gdk_screen_get_default());
  if (vis) gtk_widget_set_visual(win, vis);
  gtk_widget_set_app_paintable(win, TRUE);

  GtkWidget *outer = gtk_event_box_new(), *in = gtk_event_box_new(), *card = vbox(8);
  gtk_event_box_set_visible_window(GTK_EVENT_BOX(outer), FALSE);
  gtk_widget_set_halign(in, GTK_ALIGN_END); gtk_widget_set_valign(in, BAR_TOP ? GTK_ALIGN_START : GTK_ALIGN_END);
  gtk_widget_set_margin_end(in, 8);
  if (BAR_TOP) gtk_widget_set_margin_top(in, BAR + 8); else gtk_widget_set_margin_bottom(in, BAR + 8);
  g_signal_connect(outer, "button-press-event", G_CALLBACK(outside), NULL);
  g_signal_connect(in, "button-press-event", G_CALLBACK(inside), NULL);
  g_signal_connect(win, "key-press-event", G_CALLBACK(key), NULL);
  css_class(card, "card"); gtk_widget_set_size_request(card, 340, -1);
  head = hbox(8); grow(head, label(title, "title"));
  body = vbox(4); status = label("", "dim");
  gtk_label_set_line_wrap(GTK_LABEL(status), TRUE); gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_NONE);
  gtk_widget_set_no_show_all(status, TRUE);
  add(card, head); add(card, body); add(card, status);
  gtk_container_add(GTK_CONTAINER(in), card); gtk_container_add(GTK_CONTAINER(outer), in); gtk_container_add(GTK_CONTAINER(win), outer);

  bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
  if (!strcmp(mode, "wifi")) wifi_build();
  else if (!strcmp(mode, "bt")) bt_build();
  else if (!strcmp(mode, "vol")) sound_build();
  else if (!strcmp(mode, "notif")) notif_build();
  else { battery_build(); battery_refresh(); }
  g_unix_signal_add(SIGTERM, quit, NULL);
  gtk_widget_show_all(win);
  gtk_main();
  return 0;
}
