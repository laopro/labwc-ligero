/* Bandeja del sistema (StatusNotifierItem): somos el "watcher" y el "host" a la vez.
 * Los menus de las apps (com.canonical.dbusmenu) se muestran con el mismo menu de la barra. */
#include "shell.h"
#include <time.h>

#define SNI "org.kde.StatusNotifierItem"
#define WATCHER "org.kde.StatusNotifierWatcher"

typedef struct Item {
  struct Item *next;
  char *bus, *path, *key;
  char *icon, *att_icon, *theme_path, *menu, *status;
  bool is_menu;
  uint8_t *pix;
  int pw, ph;
  pixman_image_t *img; /* icono desde los pixeles que manda la app */
  int img_px;
  sd_bus_slot *get, *sig, *act;
} Item;
static Item *items;
static int nitems;

static void item_free(Item *it) {
  sd_bus_slot_unref(it->get);
  sd_bus_slot_unref(it->sig);
  sd_bus_slot_unref(it->act);
  free(it->bus); free(it->path); free(it->key); free(it->icon); free(it->att_icon);
  free(it->theme_path); free(it->menu); free(it->status); free(it->pix);
  if (it->img) pixman_image_unref(it->img);
  free(it);
}
static bool has_icon(Item *it) { return (it->icon && *it->icon) || (it->att_icon && *it->att_icon) || it->pix; }
static Item *visible(int idx) {
  int i = 0;
  for (Item *it = items; it; it = it->next)
    if (has_icon(it) && i++ == idx) return it;
  return NULL;
}
int tray_count(void) {
  int n = 0;
  for (Item *it = items; it; it = it->next) n += has_icon(it);
  return n;
}
int tray_width(void) {
  int n = tray_count();
  return n ? 18 * n + 8 * (n - 1) + 18 : 0;
}
void tray_paint(Ctx *c, int x, int h) {
  int i = 0;
  for (Item *it = items; it; it = it->next) {
    if (!has_icon(it)) continue;
    int px = 18 * c->s;
    bool att = it->status && !strcmp(it->status, "NeedsAttention") && it->att_icon && *it->att_icon;
    pixman_image_t *img = icon_get(att ? it->att_icon : it->icon, px, it->theme_path);
    if (!img && it->pix) {
      if (!it->img || it->img_px != px) {
        if (it->img) pixman_image_unref(it->img);
        it->img = icon_from_argb(it->pw, it->ph, it->pix, true, px);
        it->img_px = px;
      }
      img = it->img;
    }
    if (!img) img = icon_get("application-x-executable", px, NULL);
    icon_draw(c, img, x + 9 + i * 26, (h - 18) / 2, 18);
    i++;
  }
}

/* ---------- propiedades del elemento ---------- */
static char *var_str(sd_bus_message *m, const char *sig) {
  const char *s = NULL;
  char *r = NULL;
  if (sd_bus_message_enter_container(m, 'v', sig) > 0) {
    if (sd_bus_message_read_basic(m, sig[0], &s) > 0 && s) r = strdup(s);
    sd_bus_message_exit_container(m);
  }
  return r;
}
static int var_int(sd_bus_message *m, const char *sig) {
  int v = 0;
  if (sd_bus_message_enter_container(m, 'v', sig) > 0) {
    sd_bus_message_read_basic(m, sig[0], &v);
    sd_bus_message_exit_container(m);
  }
  return v;
}
static void read_pixmap(Item *it, sd_bus_message *m) {
  if (sd_bus_message_enter_container(m, 'v', "a(iiay)") <= 0) return;
  sd_bus_message_enter_container(m, 'a', "(iiay)");
  int best = 0;
  while (sd_bus_message_enter_container(m, 'r', "iiay") > 0) {
    int32_t w, h;
    const void *p;
    size_t n;
    sd_bus_message_read(m, "ii", &w, &h);
    if (sd_bus_message_read_array(m, 'y', &p, &n) >= 0 && w > 0 && h > 0 && n >= (size_t)w * h * 4) {
      /* el mas cercano a 32 px, preferiendo los grandes */
      bool better = !best || (w >= 32 && (best < 32 || w < best)) || (best < 32 && w > best);
      if (better) {
        free(it->pix);
        it->pix = malloc((size_t)w * h * 4);
        memcpy(it->pix, p, (size_t)w * h * 4);
        it->pw = w; it->ph = h; best = w;
      }
    }
    sd_bus_message_exit_container(m);
  }
  sd_bus_message_exit_container(m);
  sd_bus_message_exit_container(m);
  if (it->img) { pixman_image_unref(it->img); it->img = NULL; }
}
static int got_props(sd_bus_message *m, void *u, sd_bus_error *e) {
  Item *it = u;
  it->get = sd_bus_slot_unref(it->get);
  if (sd_bus_message_is_method_error(m, NULL)) return 0;
  free(it->pix); it->pix = NULL;
  if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return 0;
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char *k, *sig;
    char t;
    sd_bus_message_read(m, "s", &k);
    sd_bus_message_peek_type(m, &t, &sig);
#define STR(name, field) else if (!strcmp(k, name) && sig && (sig[0] == 's' || sig[0] == 'o')) { free(it->field); it->field = var_str(m, sig); }
    if (0) {}
    STR("IconName", icon)
    STR("AttentionIconName", att_icon)
    STR("IconThemePath", theme_path)
    STR("Menu", menu)
    STR("Status", status)
    else if (!strcmp(k, "ItemIsMenu") && sig && !strcmp(sig, "b")) it->is_menu = var_int(m, "b");
    else if (!strcmp(k, "IconPixmap") && sig && !strcmp(sig, "a(iiay)")) read_pixmap(it, m);
    else sd_bus_message_skip(m, "v");
    sd_bus_message_exit_container(m);
  }
  sd_bus_message_exit_container(m);
  if (it->status && !strcmp(it->status, "Passive")) {} /* tambien se muestran, como antes */
  bar_dirty_all();
  return 0;
}
static void fetch(Item *it) {
  it->get = sd_bus_slot_unref(it->get);
  sd_bus_call_method_async(G.user, &it->get, it->bus, it->path, "org.freedesktop.DBus.Properties", "GetAll", got_props, it, "s", SNI);
}
static int item_signal(sd_bus_message *m, void *u, sd_bus_error *e) {
  const char *mem = sd_bus_message_get_member(m);
  if (mem && (!strncmp(mem, "New", 3) || !strcmp(mem, "PropertiesChanged"))) fetch(u);
  return 0;
}

/* ---------- watcher ---------- */
static void add_item(const char *bus, const char *path) {
  char *key;
  if (asprintf(&key, "%s%s", bus, path) < 0) return;
  for (Item *it = items; it; it = it->next)
    if (!strcmp(it->key, key)) { free(key); fetch(it); return; }
  Item *it = calloc(1, sizeof *it);
  it->bus = strdup(bus); it->path = strdup(path); it->key = key;
  Item **tail = &items;
  while (*tail) tail = &(*tail)->next;
  *tail = it;
  nitems++;
  sd_bus_match_signal_async(G.user, &it->sig, bus, path, NULL, NULL, item_signal, NULL, it);
  fetch(it);
  sd_bus_emit_signal(G.user, "/StatusNotifierWatcher", WATCHER, "StatusNotifierItemRegistered", "s", key);
}
static int m_reg_item(sd_bus_message *m, void *u, sd_bus_error *e) {
  const char *svc, *sender = sd_bus_message_get_sender(m);
  if (sd_bus_message_read(m, "s", &svc) < 0) return -EINVAL;
  if (svc[0] == '/') add_item(sender, svc);
  else add_item(svc, "/StatusNotifierItem");
  return sd_bus_reply_method_return(m, "");
}
static int m_reg_host(sd_bus_message *m, void *u, sd_bus_error *e) {
  sd_bus_emit_signal(G.user, "/StatusNotifierWatcher", WATCHER, "StatusNotifierHostRegistered", "");
  return sd_bus_reply_method_return(m, "");
}
static int p_items(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *r, void *u, sd_bus_error *e) {
  sd_bus_message_open_container(r, 'a', "s");
  for (Item *it = items; it; it = it->next) sd_bus_message_append(r, "s", it->key);
  return sd_bus_message_close_container(r);
}
static int p_true(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *r, void *u, sd_bus_error *e) {
  return sd_bus_message_append(r, "b", 1);
}
static int p_ver(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *r, void *u, sd_bus_error *e) {
  return sd_bus_message_append(r, "i", 0);
}
static const sd_bus_vtable WATCH_VT[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", m_reg_item, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", m_reg_host, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", p_items, 0, 0),
    SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", p_true, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ProtocolVersion", "i", p_ver, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
    SD_BUS_VTABLE_END};

static int name_changed(sd_bus_message *m, void *u, sd_bus_error *e) {
  const char *name, *old, *now;
  if (sd_bus_message_read(m, "sss", &name, &old, &now) < 0 || *now) return 0;
  for (Item **p = &items; *p;) {
    Item *it = *p;
    if (!strcmp(it->bus, name)) {
      *p = it->next;
      nitems--;
      sd_bus_emit_signal(G.user, "/StatusNotifierWatcher", WATCHER, "StatusNotifierItemUnregistered", "s", it->key);
      item_free(it);
      bar_dirty_all();
    } else p = &it->next;
  }
  return 0;
}

/* ---------- clics y menus ---------- */
typedef struct { char *bus, *menu; } MenuRef;
static struct { Surf *bar; int x; sd_bus_slot *call; } pend;
static void ref_free(void *p) {
  MenuRef *r = p;
  free(r->bus); free(r->menu); free(r);
}
static void menu_clicked(int id, void *data) {
  MenuRef *r = data;
  sd_bus_call_method_async(G.user, NULL, r->bus, r->menu, "com.canonical.dbusmenu", "Event", NULL, NULL, "isvu", id, "clicked", "i", 0,
                           (uint32_t)time(NULL));
}
typedef struct { MItem *v; int n, cap; } Vec;
static char *clean_label(const char *s) { /* "_Abrir" -> "Abrir", "__" -> "_" */
  char *r = malloc(strlen(s) + 1), *d = r;
  for (; *s; s++) {
    if (*s == '_') { if (s[1] == '_') *d++ = *++s; continue; }
    *d++ = *s;
  }
  *d = 0;
  return r;
}
static void parse_node(sd_bus_message *m, int depth, Vec *v) {
  if (sd_bus_message_enter_container(m, 'r', "ia{sv}av") <= 0) return;
  int32_t id;
  sd_bus_message_read(m, "i", &id);
  char *label = NULL, *type = NULL, *toggle = NULL, *kids = NULL;
  int enabled = 1, vis = 1, state = -1;
  sd_bus_message_enter_container(m, 'a', "{sv}");
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char *k, *sig;
    char t;
    sd_bus_message_read(m, "s", &k);
    sd_bus_message_peek_type(m, &t, &sig);
    bool s = sig && !strcmp(sig, "s"), b = sig && !strcmp(sig, "b");
    if (s && !strcmp(k, "label")) label = var_str(m, "s");
    else if (s && !strcmp(k, "type")) type = var_str(m, "s");
    else if (s && !strcmp(k, "toggle-type")) toggle = var_str(m, "s");
    else if (s && !strcmp(k, "children-display")) kids = var_str(m, "s");
    else if (b && !strcmp(k, "enabled")) enabled = var_int(m, "b");
    else if (b && !strcmp(k, "visible")) vis = var_int(m, "b");
    else if (sig && !strcmp(sig, "i") && !strcmp(k, "toggle-state")) state = var_int(m, "i");
    else sd_bus_message_skip(m, "v");
    sd_bus_message_exit_container(m);
  }
  sd_bus_message_exit_container(m);
  if (depth > 0 && vis && v->n < 60) {
    if (v->n == v->cap) v->v = realloc(v->v, sizeof(MItem) * (v->cap = v->cap ? v->cap * 2 : 16));
    bool sep = type && !strcmp(type, "separator");
    v->v[v->n++] = (MItem){sep ? strdup("") : clean_label(label ? label : ""), id, enabled && !sep, sep, toggle && *toggle, state == 1,
                           kids && !strcmp(kids, "submenu"), depth - 1};
  }
  free(label); free(type); free(toggle); free(kids);
  sd_bus_message_enter_container(m, 'a', "v");
  while (sd_bus_message_enter_container(m, 'v', "(ia{sv}av)") > 0) {
    if (vis) parse_node(m, depth + 1, v);
    else sd_bus_message_skip(m, "(ia{sv}av)");
    sd_bus_message_exit_container(m);
  }
  sd_bus_message_exit_container(m);
  sd_bus_message_exit_container(m);
}
static int got_layout(sd_bus_message *m, void *u, sd_bus_error *e) {
  MenuRef *r = u;
  pend.call = sd_bus_slot_unref(pend.call);
  if (sd_bus_message_is_method_error(m, NULL) || !pend.bar) { ref_free(r); return 0; }
  uint32_t rev;
  Vec v = {0};
  sd_bus_message_read(m, "u", &rev);
  parse_node(m, 0, &v);
  /* sin separadores al principio, al final ni repetidos */
  int n = 0;
  for (int i = 0; i < v.n; i++) {
    if (v.v[i].sep && (n == 0 || v.v[n - 1].sep)) { free(v.v[i].label); continue; }
    v.v[n++] = v.v[i];
  }
  while (n && v.v[n - 1].sep) free(v.v[--n].label);
  menu_show(pend.bar, pend.x, 26, v.v, n, menu_clicked, r, ref_free);
  return 0;
}
static void open_menu(Item *it) {
  if (!it->menu || !*it->menu) {
    sd_bus_call_method_async(G.user, NULL, it->bus, it->path, SNI, "ContextMenu", NULL, NULL, "ii", 0, 0);
    return;
  }
  MenuRef *r = calloc(1, sizeof *r);
  r->bus = strdup(it->bus); r->menu = strdup(it->menu);
  sd_bus_call_method_async(G.user, NULL, it->bus, it->menu, "com.canonical.dbusmenu", "AboutToShow", NULL, NULL, "i", 0);
  pend.call = sd_bus_slot_unref(pend.call);
  sd_bus_message *call = NULL;
  if (sd_bus_message_new_method_call(G.user, &call, it->bus, it->menu, "com.canonical.dbusmenu", "GetLayout") >= 0) {
    sd_bus_message_append(call, "ii", 0, -1);
    sd_bus_message_append(call, "as", 0);
    if (sd_bus_call_async(G.user, &pend.call, call, got_layout, r, 0) < 0) ref_free(r);
    sd_bus_message_unref(call);
  } else ref_free(r);
}
static int activated(sd_bus_message *m, void *u, sd_bus_error *e) {
  Item *it = u;
  it->act = sd_bus_slot_unref(it->act);
  if (sd_bus_message_is_method_error(m, NULL)) open_menu(it); /* la app no sabe "activarse": mostrar su menu */
  return 0;
}
void tray_press(Surf *bar, int x, int idx, uint32_t button) {
  Item *it = visible(idx);
  if (!it) return;
  pend.bar = bar; pend.x = x;
  if (button == 0x111 || (button == 0x110 && it->is_menu)) open_menu(it);
  else if (button == 0x110) {
    it->act = sd_bus_slot_unref(it->act);
    sd_bus_call_method_async(G.user, &it->act, it->bus, it->path, SNI, "Activate", activated, it, "ii", 0, 0);
  } else if (button == 0x112) sd_bus_call_method_async(G.user, NULL, it->bus, it->path, SNI, "SecondaryActivate", NULL, NULL, "ii", 0, 0);
}
void tray_scroll(int idx, int dir) {
  Item *it = visible(idx);
  if (it) sd_bus_call_method_async(G.user, NULL, it->bus, it->path, SNI, "Scroll", NULL, NULL, "is", -dir * 120, "vertical");
}

void tray_init(void) {
  sd_bus_add_object_vtable(G.user, NULL, "/StatusNotifierWatcher", WATCHER, WATCH_VT, NULL);
  sd_bus_match_signal(G.user, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged", name_changed, NULL);
  sd_bus_request_name(G.user, WATCHER, 0);
}
