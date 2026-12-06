/* Settings > Keyboard & mouse (idiomas) y Settings > Shortcuts. Lo incluye settings.c.
 * Los atajos propios se guardan en ~/.config/labwc/shortcuts (las actualizaciones no lo tocan) y
 * "labwc-settings keys" (lo llama apply) los escribe en un bloque aparte al final de <keyboard> en rc.xml.
 *   d <TAB> tecla-original <TAB> tecla-nueva (vacia = desactivado)
 *   c <TAB> tecla <TAB> comando */

#define KB_BEGIN "    <!-- mis-atajos: inicio (Settings > Shortcuts) -->\n"
#define KB_END "    <!-- mis-atajos: fin -->\n"

typedef struct { char type, *key, *val; } Short;
typedef struct { char *key, *xml; } Base;
static GPtrArray *shorts, *bases;

/* "S-W-x" y "W-S-X" son el mismo atajo */
static char *kb_norm(const char *k) {
  int m = 0;
  while (k[0] && k[1] == '-' && k[2]) {
    const char *p = strchr("WCAS", g_ascii_toupper(k[0]));
    if (!p) break;
    m |= 1 << (p - "WCAS");
    k += 2;
  }
  char *low = g_ascii_strdown(k, -1), *r = g_strdup_printf("%d %s", m, low);
  g_free(low);
  return r;
}
static gboolean kb_same(const char *a, const char *b) {
  char *x = kb_norm(a), *y = kb_norm(b);
  gboolean r = !strcmp(x, y);
  g_free(x); g_free(y);
  return r;
}
static gboolean kb_valid(const char *k) {
  if (!*k) return FALSE;
  for (; *k; k++) if (!g_ascii_isalnum(*k) && *k != '-' && *k != '_') return FALSE;
  return TRUE;
}
static void short_free(gpointer p) { Short *s = p; g_free(s->key); g_free(s->val); g_free(s); }
static void base_free(gpointer p) { Base *b = p; g_free(b->key); g_free(b->xml); g_free(b); }
static void short_add(char type, const char *key, const char *val) {
  Short *s = g_new(Short, 1);
  s->type = type; s->key = g_strdup(key); s->val = g_strdup(val);
  g_ptr_array_add(shorts, s);
}
static void shorts_load(const char *dir) {
  shorts = g_ptr_array_new_with_free_func(short_free);
  char *p = g_build_filename(dir, "shortcuts", NULL), *t = NULL;
  if (g_file_get_contents(p, &t, NULL, NULL)) {
    char **l = g_strsplit(t, "\n", -1);
    for (int i = 0; l[i]; i++) {
      char **f = g_strsplit(l[i], "\t", 3);
      if (g_strv_length(f) == 3 && (f[0][0] == 'c' || (f[0][0] == 'd' && kb_valid(f[2]))) && kb_valid(f[1]))
        short_add(f[0][0], f[1], f[2]);
      g_strfreev(f);
    }
    g_strfreev(l);
  }
  g_free(p); g_free(t);
}
/* rc.xml sin nuestro bloque */
static char *rc_clean(const char *rc) {
  const char *a = strstr(rc, KB_BEGIN), *z = a ? strstr(a, KB_END) : NULL;
  if (!z) return g_strdup(rc);
  char *head = g_strndup(rc, a - rc), *r = g_strconcat(head, z + strlen(KB_END), NULL);
  g_free(head);
  return r;
}
static void bases_load(const char *rc) {
  bases = g_ptr_array_new_with_free_func(base_free);
  const char *p = rc, *end = strstr(rc, "</keyboard>");
  while (end && (p = strstr(p, "<keybind ")) && p < end) {
    const char *z = strstr(p, "</keybind>"), *k = strstr(p, "key=\""), *q = k ? strchr(k + 5, '"') : NULL;
    if (!z || !q || q > z) break;
    z += strlen("</keybind>");
    Base *b = g_new(Base, 1);
    b->key = g_strndup(k + 5, q - k - 5);
    b->xml = g_strndup(p, z - p);
    g_ptr_array_add(bases, b);
    p = z;
  }
}
static Base *base_find(const char *key) {
  for (guint i = 0; i < bases->len; i++) if (kb_same(((Base *)bases->pdata[i])->key, key)) return bases->pdata[i];
  return NULL;
}
static int keys_apply(const char *dir) {
  char *path = g_build_filename(dir, "rc.xml", NULL), *old = NULL;
  if (!g_file_get_contents(path, &old, NULL, NULL)) return 1;
  char *rc = rc_clean(old);
  shorts_load(dir);
  bases_load(rc);
  GString *none = g_string_new(NULL), *add = g_string_new(NULL);
  for (guint i = 0; i < shorts->len; i++) {
    Short *s = shorts->pdata[i];
    if (s->type == 'd') {
      Base *b = base_find(s->key);
      if (!b) continue; /* el atajo original ya no existe */
      g_string_append_printf(none, "    <keybind key=\"%s\"><action name=\"None\"/></keybind>\n", b->key);
      if (*s->val) {
        const char *k = strstr(b->xml, "key=\""), *q = strchr(k + 5, '"');
        g_string_append(add, "    ");
        g_string_append_len(add, b->xml, k + 5 - b->xml);
        g_string_append(add, s->val);
        g_string_append(add, q);
        g_string_append_c(add, '\n');
      }
    } else {
      char *c = g_markup_escape_text(s->val, -1);
      g_string_append_printf(add, "    <keybind key=\"%s\"><action name=\"Execute\" command=\"%s\"/></keybind>\n", s->key, c);
      g_free(c);
    }
  }
  char *at = strstr(rc, "</keyboard>");
  if (at && (none->len || add->len)) {
    while (at > rc && at[-1] == ' ') at--;
    char *head = g_strndup(rc, at - rc), *n = g_strconcat(head, KB_BEGIN, none->str, add->str, KB_END, at, NULL);
    g_free(head); g_free(rc);
    rc = n;
  }
  int r = strcmp(rc, old) && !g_file_set_contents(path, rc, -1, NULL);
  g_string_free(none, TRUE); g_string_free(add, TRUE);
  g_free(rc); g_free(old); g_free(path);
  return r;
}

/* ---------- pagina de atajos ---------- */
static const char *NAMES[][2] = {
    {"Super_L", "Start menu"}, {"A-F4", "Close window / power menu"}, {"W-e", "File manager"}, {"W-t", "Terminal"},
    {"C-A-t", "Terminal (second shortcut)"}, {"C-S-Escape", "Task manager"}, {"W-l", "Lock the screen"}, {"Print", "Screenshot of the whole screen"},
    {"W-S-s", "Screenshot of an area"}, {"W-v", "Clipboard history"}, {"W-d", "Show desktop"}, {"W-Up", "Window up / maximize"},
    {"W-Down", "Window down / minimize"}, {"W-Left", "Window to the left half"}, {"W-Right", "Window to the right half"},
    {"W-S-Left", "Window to the screen on the left"}, {"W-S-Right", "Window to the screen on the right"}, {"W-C-t", "Window always on top"}, {"C-S-Up", "Volume up"},
    {"C-S-Down", "Volume down"}, {"C-S-space", "Play / pause"}, {"C-S-Right", "Next song"}, {"C-S-Left", "Previous song"},
    {"W-p", "Display settings"}, {"W-i", "Settings"}, {"W-Pause", "About this computer"}, {"W-a", "Wi-Fi and network"},
    {"W-k", "Bluetooth devices"}, {"W-n", "Notifications"}, {"W-x", "Power menu"}, {"W-s", "Search apps"}, {"W-r", "Run (Start menu)"},
    {"W-m", "Minimize everything"}, {"W-Tab", "Switch windows"}, {"W-Print", "Screenshot (second shortcut)"},
    {"W-1", "Taskbar app 1"}, {"W-2", "Taskbar app 2"}, {"W-3", "Taskbar app 3"}, {"W-4", "Taskbar app 4"}, {"W-5", "Taskbar app 5"},
    {"W-6", "Taskbar app 6"}, {"W-7", "Taskbar app 7"}, {"W-8", "Taskbar app 8"}, {"W-9", "Taskbar app 9"}};
static const char *base_name(const char *key) {
  for (guint i = 0; i < G_N_ELEMENTS(NAMES); i++) if (kb_same(NAMES[i][0], key)) return NAMES[i][1];
  return NULL;
}
static char *kb_label(const char *k) {
  if (!*k) return g_strdup("Off");
  if (!strcmp(k, "Super_L")) return g_strdup("Super");
  GString *s = g_string_new(NULL);
  for (; k[0] && k[1] == '-' && k[2]; k += 2) {
    char m = g_ascii_toupper(k[0]);
    g_string_append(s, m == 'W' ? "Super + " : m == 'C' ? "Ctrl + " : m == 'A' ? "Alt + " : "Shift + ");
  }
  if (!k[1]) g_string_append_c(s, g_ascii_toupper(k[0]));
  else g_string_append(s, k);
  return g_string_free(s, FALSE);
}
static Short *short_default(const char *key) {
  for (guint i = 0; i < shorts->len; i++) {
    Short *s = shorts->pdata[i];
    if (s->type == 'd' && kb_same(s->key, key)) return s;
  }
  return NULL;
}
static const char *base_current(Base *b) { Short *s = short_default(b->key); return s ? s->val : b->key; }
static void default_set(const char *defkey, const char *newkey) { /* NULL = volver al original */
  Short *s = short_default(defkey);
  if (s) g_ptr_array_remove(shorts, s);
  if (newkey && !(*newkey && kb_same(defkey, newkey))) short_add('d', defkey, newkey);
}
/* quien usa ya esa tecla (sin contar "skip") */
static const char *key_user(const char *key, const void *skip, Base **bo, Short **so) {
  if (bo) *bo = NULL;
  if (so) *so = NULL;
  for (guint i = 0; i < shorts->len; i++) {
    Short *s = shorts->pdata[i];
    if (s->type == 'c' && s != skip && kb_same(s->key, key)) { if (so) *so = s; return s->val; }
  }
  for (guint i = 0; i < bases->len; i++) {
    Base *b = bases->pdata[i];
    if (b != skip && *base_current(b) && kb_same(base_current(b), key)) {
      if (bo) *bo = b;
      return base_name(b->key) ? base_name(b->key) : b->key;
    }
  }
  return NULL;
}
static void key_free(const char *key, const void *skip) { /* dejar libre una tecla antes de asignarla */
  Base *b;
  Short *s;
  while (key_user(key, skip, &b, &s) && s) g_ptr_array_remove(shorts, s);
}

typedef struct {
  GtkWidget *dlg, *mod[4], *keyl, *warn, *cmd;
  char *key; /* sin modificadores */
  const void *skip;
} Capture;
static char *cap_combo(Capture *c) {
  if (!c->key) return NULL;
  GString *s = g_string_new(NULL);
  for (int i = 0; i < 4; i++)
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c->mod[i]))) g_string_append_printf(s, "%c-", "WCAS"[i]);
  g_string_append(s, c->key);
  return g_string_free(s, FALSE);
}
static void cap_check(Capture *c) {
  char *k = cap_combo(c), *lbl = k ? kb_label(k) : g_strdup("Press the keys...");
  gtk_button_set_label(GTK_BUTTON(c->keyl), lbl);
  Base *bo = NULL;
  const char *msg = "", *who = k ? key_user(k, c->skip, &bo, NULL) : NULL;
  gboolean ok = k != NULL;
  char *tmp = NULL;
  if (k && strlen(k) == 1) { msg = "Add Super, Ctrl or Alt: a single letter would block typing."; ok = FALSE; }
  else if (bo) { msg = tmp = g_strdup_printf("Already used by \"%s\". Change that one first or pick another combination.", who); ok = FALSE; }
  else if (who) msg = tmp = g_strdup_printf("Now used by: %s. It will be replaced.", who);
  if (c->cmd && !*gtk_entry_get_text(GTK_ENTRY(c->cmd))) ok = FALSE;
  gtk_label_set_text(GTK_LABEL(c->warn), msg);
  gtk_dialog_set_response_sensitive(GTK_DIALOG(c->dlg), GTK_RESPONSE_ACCEPT, ok);
  g_free(tmp); g_free(lbl); g_free(k);
}
static void cap_changed(GtkWidget *w, Capture *c) { cap_check(c); }
static gboolean cap_press(GtkWidget *w, GdkEventKey *e, Capture *c) {
  if (c->cmd && gtk_widget_has_focus(c->cmd)) return FALSE; /* escribiendo el comando */
  guint v = 0;
  gdk_keymap_translate_keyboard_state(gdk_keymap_get_for_display(gdk_display_get_default()), e->hardware_keycode, 0, e->group, &v, NULL, NULL, NULL);
  if (!v) v = e->keyval;
  guint st = e->state & (GDK_SUPER_MASK | GDK_MOD4_MASK | GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SHIFT_MASK);
  GtkWidget *save = gtk_dialog_get_widget_for_response(GTK_DIALOG(c->dlg), GTK_RESPONSE_ACCEPT);
  if (!st && (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) && gtk_widget_has_focus(save)) {
    gtk_dialog_response(GTK_DIALOG(c->dlg), GTK_RESPONSE_ACCEPT);
    return TRUE;
  }
  if (!st && (e->keyval == GDK_KEY_Escape || e->keyval == GDK_KEY_Tab || e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter)) return FALSE;
  if (e->is_modifier || (v >= GDK_KEY_Shift_L && v <= GDK_KEY_Hyper_R) || v == GDK_KEY_ISO_Level3_Shift) return TRUE;
  const char *n = gdk_keyval_name(v);
  if (!n || !kb_valid(n)) return TRUE;
  g_free(c->key);
  c->key = g_strdup(n);
  if (st) { /* sin modificadores pulsados se respetan las casillas marcadas a mano */
    gboolean on[4] = {st & (GDK_SUPER_MASK | GDK_MOD4_MASK), st & GDK_CONTROL_MASK, st & GDK_MOD1_MASK, st & GDK_SHIFT_MASK};
    for (int i = 0; i < 4; i++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c->mod[i]), on[i] != 0);
  }
  cap_check(c);
  if (gtk_widget_get_sensitive(save)) gtk_widget_grab_focus(save); /* Enter guarda */
  return TRUE;
}
static void app_picked(GtkComboBox *b, GtkEntry *e) {
  const char *id = gtk_combo_box_get_active_id(b);
  if (id) gtk_entry_set_text(e, id);
}
static gint app_cmp(gconstpointer a, gconstpointer b) { return g_utf8_collate(g_app_info_get_display_name((GAppInfo *)a), g_app_info_get_display_name((GAppInfo *)b)); }
/* devuelve la combinacion elegida (o NULL si se cancela); con command != NULL pide tambien que abrir */
static char *capture_dialog(GtkWidget *parent, const char *title, const void *skip, char **command) {
  Capture c = {.skip = skip};
  c.dlg = gtk_dialog_new_with_buttons(title, GTK_WINDOW(gtk_widget_get_toplevel(parent)), GTK_DIALOG_MODAL, "Cancel", GTK_RESPONSE_CANCEL, "Save",
                                      GTK_RESPONSE_ACCEPT, NULL);
  GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(c.dlg));
  gtk_box_set_spacing(GTK_BOX(box), 10);
  gtk_container_set_border_width(GTK_CONTAINER(box), 16);
  if (command) {
    GtkWidget *apps = gtk_combo_box_text_new();
    c.cmd = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(c.cmd), "Command, e.g. firefox --private-window");
    GList *l = g_list_sort(g_app_info_get_all(), app_cmp);
    for (GList *i = l; i; i = i->next) {
      const char *x = g_app_info_get_commandline(i->data);
      if (!x || !g_app_info_should_show(i->data)) continue;
      GString *s = g_string_new(NULL); /* quitar %u, %F... */
      for (; *x; x++) { if (*x == '%' && x[1]) x++; else g_string_append_c(s, *x); }
      g_strstrip(s->str);
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(apps), s->str, g_app_info_get_display_name(i->data));
      g_string_free(s, TRUE);
    }
    g_list_free_full(l, g_object_unref);
    g_signal_connect(apps, "changed", G_CALLBACK(app_picked), c.cmd);
    g_signal_connect(c.cmd, "changed", G_CALLBACK(cap_changed), &c);
    gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Choose an app, or type a command"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), apps, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), c.cmd, FALSE, FALSE, 0);
  }
  c.keyl = gtk_button_new_with_label(""); /* con el foco aqui se captura lo que pulses */
  gtk_widget_set_size_request(c.keyl, -1, 48);
  gtk_box_pack_start(GTK_BOX(box), c.keyl, FALSE, FALSE, 6);
  GtkWidget *hint = gtk_label_new("If pressing a combination does its old action instead, tick the boxes and press only the key.");
  gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(hint), 46);
  gtk_style_context_add_class(gtk_widget_get_style_context(hint), "dim");
  gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 0);
  GtkWidget *mods = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  const char *mn[4] = {"Super", "Ctrl", "Alt", "Shift"};
  for (int i = 0; i < 4; i++) {
    c.mod[i] = gtk_check_button_new_with_label(mn[i]);
    gtk_widget_set_can_focus(c.mod[i], FALSE);
    g_signal_connect(c.mod[i], "toggled", G_CALLBACK(cap_changed), &c);
    gtk_box_pack_start(GTK_BOX(mods), c.mod[i], FALSE, FALSE, 0);
  }
  gtk_widget_set_halign(mods, GTK_ALIGN_CENTER);
  gtk_box_pack_start(GTK_BOX(box), mods, FALSE, FALSE, 0);
  c.warn = gtk_label_new(NULL);
  gtk_label_set_line_wrap(GTK_LABEL(c.warn), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(c.warn), 46);
  gtk_box_pack_start(GTK_BOX(box), c.warn, FALSE, FALSE, 0);
  gtk_window_set_default_size(GTK_WINDOW(c.dlg), 420, -1);
  g_signal_connect(c.dlg, "key-press-event", G_CALLBACK(cap_press), &c);
  gtk_widget_show_all(c.dlg);
  if (!command) gtk_widget_grab_focus(c.keyl);
  cap_check(&c);
  char *r = NULL;
  if (gtk_dialog_run(GTK_DIALOG(c.dlg)) == GTK_RESPONSE_ACCEPT) {
    r = cap_combo(&c);
    if (command) { *command = g_strdup(gtk_entry_get_text(GTK_ENTRY(c.cmd))); g_strdelimit(*command, "\t\r\n", ' '); }
  }
  gtk_widget_destroy(c.dlg);
  g_free(c.key);
  return r;
}

static GtkWidget *keys_box;
static void keys_fill(void);
static gboolean keys_refill(gpointer u) { keys_fill(); return G_SOURCE_REMOVE; }
static void keys_save(void) {
  GString *t = g_string_new(NULL);
  for (guint i = 0; i < shorts->len; i++) {
    Short *s = shorts->pdata[i];
    g_string_append_printf(t, "%c\t%s\t%s\n", s->type, s->key, s->val);
  }
  char *p = g_build_filename(cfg, "shortcuts", NULL);
  g_file_set_contents(p, t->str, -1, NULL);
  g_free(p);
  g_string_free(t, TRUE);
  changed(TRUE);
  g_idle_add(keys_refill, NULL); /* la lista se rehace fuera de la senal del boton pulsado */
}
static void base_edit(GtkWidget *w, Base *b) {
  char *k = capture_dialog(w, base_name(b->key) ? base_name(b->key) : b->key, b, NULL);
  if (!k) return;
  key_free(k, b);
  default_set(b->key, k);
  g_free(k);
  keys_save();
}
static void base_reset(GtkWidget *w, Base *b) {
  Base *other = NULL;
  key_free(b->key, b);
  key_user(b->key, b, &other, NULL);
  if (other) default_set(other->key, NULL); /* si otro del sistema tenia esa tecla, tambien vuelve a la suya */
  default_set(b->key, NULL);
  keys_save();
}
static void custom_edit(GtkWidget *w, Short *s) {
  char *k = capture_dialog(w, s->val, s, NULL);
  if (!k) return;
  key_free(k, s);
  g_free(s->key);
  s->key = k;
  keys_save();
}
static void custom_del(GtkWidget *w, Short *s) { g_ptr_array_remove(shorts, s); keys_save(); }
static void custom_add(GtkWidget *w, gpointer u) {
  char *cmd = NULL, *k = capture_dialog(w, "New shortcut", NULL, &cmd);
  if (k && cmd && *cmd) { key_free(k, NULL); short_add('c', k, cmd); keys_save(); }
  g_free(k); g_free(cmd);
}
static GtkWidget *small(const char *label, const char *tip, GCallback cb, gpointer data) {
  GtkWidget *b = gtk_button_new_with_label(label);
  gtk_widget_set_tooltip_text(b, tip);
  g_signal_connect(b, "clicked", cb, data);
  return b;
}
static void key_row(const char *title, const char *key, GCallback edit, GCallback second, const char *s_label, const char *s_tip, gpointer data) {
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  char *l = kb_label(key);
  GtkWidget *b = small(l, "Change", edit, data);
  gtk_widget_set_size_request(b, 190, -1);
  gtk_box_pack_start(GTK_BOX(h), b, FALSE, FALSE, 0);
  if (second) {
    GtkWidget *x = small(s_label, s_tip, second, data);
    gtk_widget_set_size_request(x, 40, -1);
    gtk_box_pack_start(GTK_BOX(h), x, FALSE, FALSE, 0);
  } else {
    GtkWidget *x = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(x, 40, -1);
    gtk_box_pack_start(GTK_BOX(h), x, FALSE, FALSE, 0);
  }
  row(keys_box, title, NULL, h);
  g_free(l);
}
static void keys_fill(void) {
  GList *old = gtk_container_get_children(GTK_CONTAINER(keys_box));
  for (GList *l = old; l; l = l->next) if (g_object_get_data(l->data, "title") == NULL) gtk_widget_destroy(l->data);
  g_list_free(old);
  section(keys_box, "My shortcuts");
  for (guint i = 0; i < shorts->len; i++) {
    Short *s = shorts->pdata[i];
    if (s->type == 'c') key_row(s->val, s->key, G_CALLBACK(custom_edit), G_CALLBACK(custom_del), "✕", "Remove", s);
  }
  GtkWidget *add = small("Add shortcut...", NULL, G_CALLBACK(custom_add), NULL);
  gtk_widget_set_halign(add, GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(keys_box), add, FALSE, FALSE, 2);
  section(keys_box, "System shortcuts (can be changed, not removed)");
  for (guint i = 0; i < bases->len; i++) {
    Base *b = bases->pdata[i];
    const char *n = base_name(b->key);
    if (!n) continue; /* teclas fisicas de volumen, brillo... */
    gboolean mod = short_default(b->key) != NULL;
    /* atajos del sistema: se pueden cambiar, no quitar */
    key_row(n, base_current(b), G_CALLBACK(base_edit), mod ? G_CALLBACK(base_reset) : NULL, "↺", "Back to the original", b);
  }
  gtk_widget_show_all(keys_box);
}
static void shortcuts_page(GtkWidget *box) {
  char *p = g_build_filename(cfg, "rc.xml", NULL), *t = NULL;
  g_file_get_contents(p, &t, NULL, NULL);
  char *rc = rc_clean(t ? t : "");
  shorts_load(cfg);
  bases_load(rc);
  g_free(rc); g_free(t); g_free(p);
  keys_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_pack_start(GTK_BOX(box), keys_box, FALSE, FALSE, 0);
  keys_fill();
}

/* ---------- idiomas del teclado ---------- */
typedef struct { char *id, *name, *layout; } Xkb;
static GPtrArray *xkb_l, *xkb_v;
static GtkWidget *lang_box;
static GPtrArray *langs; /* "layout\tvariante" */
static gint xkb_cmp(gconstpointer a, gconstpointer b) { return g_utf8_collate((*(Xkb **)a)->name, (*(Xkb **)b)->name); }
static void xkb_load(void) {
  xkb_l = g_ptr_array_new(); xkb_v = g_ptr_array_new();
  char *t = NULL;
  if (!g_file_get_contents("/usr/share/X11/xkb/rules/evdev.lst", &t, NULL, NULL)) return;
  char **l = g_strsplit(t, "\n", -1);
  int sec = 0;
  for (int i = 0; l[i]; i++) {
    if (l[i][0] == '!') { sec = !strncmp(l[i], "! layout", 8) ? 1 : !strncmp(l[i], "! variant", 9) ? 2 : 0; continue; }
    if (!sec) continue;
    char *s = g_strstrip(l[i]), *sp = strchr(s, ' ');
    if (!sp) continue;
    *sp++ = 0;
    char *d = g_strstrip(sp);
    Xkb *x = g_new0(Xkb, 1);
    x->id = g_strdup(s);
    if (sec == 2) {
      char *c = strstr(d, ": ");
      if (!c) { g_free(x->id); g_free(x); continue; }
      x->layout = g_strndup(d, c - d);
      d = c + 2;
    }
    x->name = g_strdup(d);
    g_ptr_array_add(sec == 1 ? xkb_l : xkb_v, x);
  }
  g_strfreev(l); g_free(t);
  g_ptr_array_sort(xkb_l, xkb_cmp);
}
static void lang_fill(void);
static gboolean lang_refill(gpointer u) { lang_fill(); return G_SOURCE_REMOVE; }
static void lang_save(void) {
  GString *l = g_string_new(NULL), *v = g_string_new(NULL);
  for (guint i = 0; i < langs->len; i++) {
    char **f = g_strsplit(langs->pdata[i], "\t", 2);
    g_string_append_printf(l, "%s%s", i ? "," : "", f[0]);
    g_string_append_printf(v, "%s%s", i ? "," : "", f[1] ? f[1] : "");
    g_strfreev(f);
  }
  /* una sola variante vacia se guardaria como "sin ajuste": la coma la mantiene vacia */
  if (!v->len) g_string_assign(v, ",");
  g_key_file_set_string(kf, "keyboard", "layouts", l->str);
  g_key_file_set_string(kf, "keyboard", "variants", v->str);
  g_string_free(l, TRUE); g_string_free(v, TRUE);
  changed(TRUE);
  g_idle_add(lang_refill, NULL);
}
static void lang_set(guint i, const char *layout, const char *variant) {
  g_free(langs->pdata[i]);
  langs->pdata[i] = g_strdup_printf("%s\t%s", layout, variant);
}
static void lang_layout(GtkComboBox *c, gpointer i) {
  lang_set(GPOINTER_TO_UINT(i), gtk_combo_box_get_active_id(c), "");
  lang_save();
}
static void lang_variant(GtkComboBox *c, gpointer i) {
  char **f = g_strsplit(langs->pdata[GPOINTER_TO_UINT(i)], "\t", 2);
  const char *id = gtk_combo_box_get_active_id(c);
  lang_set(GPOINTER_TO_UINT(i), f[0], id ? id : "");
  g_strfreev(f);
  lang_save();
}
static void lang_del(GtkWidget *w, gpointer i) { g_ptr_array_remove_index(langs, GPOINTER_TO_UINT(i)); lang_save(); }
static void lang_add(GtkWidget *w, gpointer u) { g_ptr_array_add(langs, g_strdup("latam\t")); lang_save(); }
static GtkWidget *narrow_combo(void) {
  GtkWidget *c = gtk_combo_box_text_new();
  GList *cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(c));
  if (cells) g_object_set(cells->data, "ellipsize", PANGO_ELLIPSIZE_END, "width-chars", 18, "max-width-chars", 18, NULL);
  g_list_free(cells);
  return c;
}
static void lang_fill(void) {
  GList *old = gtk_container_get_children(GTK_CONTAINER(lang_box));
  for (GList *l = old; l; l = l->next) gtk_widget_destroy(l->data);
  g_list_free(old);
  for (guint i = 0; i < langs->len; i++) {
    char **f = g_strsplit(langs->pdata[i], "\t", 2);
    const char *lay = f[0] ? f[0] : "us", *var = f[0] && f[1] ? f[1] : "";
    GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6), *lc = narrow_combo(), *vc = narrow_combo();
    for (guint j = 0; j < xkb_l->len; j++) { Xkb *x = xkb_l->pdata[j]; gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(lc), x->id, x->name); }
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(lc), lay)) { gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(lc), lay, lay); gtk_combo_box_set_active_id(GTK_COMBO_BOX(lc), lay); }
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(vc), "", "Standard");
    for (guint j = 0; j < xkb_v->len; j++) { Xkb *x = xkb_v->pdata[j]; if (!strcmp(x->layout, lay)) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(vc), x->id, x->name); }
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(vc), var)) { gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(vc), var, var); gtk_combo_box_set_active_id(GTK_COMBO_BOX(vc), var); }
    g_signal_connect(lc, "changed", G_CALLBACK(lang_layout), GUINT_TO_POINTER(i));
    g_signal_connect(vc, "changed", G_CALLBACK(lang_variant), GUINT_TO_POINTER(i));
    gtk_box_pack_start(GTK_BOX(h), lc, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(h), vc, FALSE, FALSE, 0);
    GtkWidget *x = small("✕", "Remove", G_CALLBACK(lang_del), GUINT_TO_POINTER(i));
    gtk_widget_set_sensitive(x, langs->len > 1);
    gtk_box_pack_start(GTK_BOX(h), x, FALSE, FALSE, 0);
    row(lang_box, i ? "Also" : "Main", NULL, h);
    g_strfreev(f);
  }
  if (langs->len < 4) { /* xkb admite hasta 4 */
    GtkWidget *a = small("Add language", NULL, G_CALLBACK(lang_add), NULL);
    gtk_widget_set_halign(a, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(lang_box), a, FALSE, FALSE, 2);
  }
  gtk_widget_show_all(lang_box);
}
static void languages(GtkWidget *box, const char *layouts, const char *variants) {
  xkb_load();
  char *l = sget("keyboard", "layouts", layouts), *v = sget("keyboard", "variants", variants);
  char **ls = g_strsplit(l, ",", -1), **vs = g_strsplit(v, ",", -1);
  guint nv = g_strv_length(vs);
  langs = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; ls[i] && i < 4; i++)
    if (*g_strstrip(ls[i])) g_ptr_array_add(langs, g_strdup_printf("%s\t%s", ls[i], i < nv ? g_strstrip(vs[i]) : ""));
  if (!langs->len) g_ptr_array_add(langs, g_strdup("us\t"));
  g_strfreev(ls); g_strfreev(vs); g_free(l); g_free(v);
  lang_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_box_pack_start(GTK_BOX(box), lang_box, FALSE, FALSE, 0);
  lang_fill();
}
