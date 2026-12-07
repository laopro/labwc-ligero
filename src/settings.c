/* labwc-settings: ajustes graficos del escritorio. Solo existe mientras esta abierto.
 * Guarda en ~/.config/labwc/settings.ini; la barra lo relee sola y "apply" ajusta labwc y GTK. */
#include <gtk/gtk.h>
#include <gio/gdesktopappinfo.h>
#include <json-glib/json-glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <stdlib.h>

static GKeyFile *kf;
static char *ini_path, *cfg;
static guint save_id;
static gboolean need_apply;

/* ---------- guardar ---------- */
static gboolean do_save(gpointer u) {
  save_id = 0;
  g_key_file_save_to_file(kf, ini_path, NULL);
  if (need_apply) {
    char *a = g_build_filename(cfg, "apply", NULL);
    char *v[] = {a, NULL};
    g_spawn_async(NULL, v, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL);
    g_free(a);
    need_apply = FALSE;
  }
  return G_SOURCE_REMOVE;
}
static void changed(gboolean apply) {
  need_apply |= apply;
  if (save_id) g_source_remove(save_id);
  save_id = g_timeout_add(350, do_save, NULL);
}
static char *sget(const char *g, const char *k, const char *def) {
  char *v = g_key_file_get_string(kf, g, k, NULL);
  if (v && *v) return v;
  g_free(v);
  return g_strdup(def);
}
static gboolean bget(const char *g, const char *k, gboolean def) {
  char *v = g_key_file_get_string(kf, g, k, NULL);
  gboolean r = v && *v ? !strcmp(v, "true") : def;
  g_free(v);
  return r;
}
static int iget(const char *g, const char *k, int def) {
  char *v = g_key_file_get_string(kf, g, k, NULL);
  int r = v && *v ? atoi(v) : def;
  g_free(v);
  return r;
}

/* cada control sabe su grupo, clave y si hace falta "apply" */
typedef struct { const char *group, *key; gboolean apply; } Key;
static Key *key(const char *g, const char *k, gboolean apply) {
  Key *x = g_new(Key, 1);
  x->group = g; x->key = k; x->apply = apply;
  return x;
}
static void on_switch(GObject *o, GParamSpec *p, Key *k) {
  g_key_file_set_string(kf, k->group, k->key, gtk_switch_get_active(GTK_SWITCH(o)) ? "true" : "false");
  changed(k->apply);
}
static void on_spin(GtkSpinButton *s, Key *k) {
  g_key_file_set_integer(kf, k->group, k->key, gtk_spin_button_get_value_as_int(s));
  changed(k->apply);
}
static void on_combo(GtkComboBox *c, Key *k) {
  const char *id = gtk_combo_box_get_active_id(c);
  if (id) { g_key_file_set_string(kf, k->group, k->key, id); changed(k->apply); }
}
static void on_scale(GtkRange *r, Key *k) {
  char b[16];
  g_ascii_formatd(b, sizeof b, "%.2f", gtk_range_get_value(r));
  g_key_file_set_string(kf, k->group, k->key, b);
  changed(k->apply);
}
static void on_color(GtkColorButton *b, Key *k) {
  GdkRGBA c;
  gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(b), &c);
  char *s = g_strdup_printf("#%02x%02x%02x", (int)(c.red * 255 + .5), (int)(c.green * 255 + .5), (int)(c.blue * 255 + .5));
  g_key_file_set_string(kf, k->group, k->key, s);
  g_free(s);
  changed(k->apply);
}

/* ---------- construccion ---------- */
static GtkWidget *page(GtkStack *stack, const char *name, const char *title) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_start(box, 24); gtk_widget_set_margin_end(box, 24);
  gtk_widget_set_margin_top(box, 18); gtk_widget_set_margin_bottom(box, 18);
  GtkWidget *h = gtk_label_new(title);
  gtk_style_context_add_class(gtk_widget_get_style_context(h), "title");
  gtk_label_set_xalign(GTK_LABEL(h), 0);
  gtk_box_pack_start(GTK_BOX(box), h, FALSE, FALSE, 4);
  GtkWidget *sc = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_container_add(GTK_CONTAINER(sc), box);
  gtk_stack_add_titled(stack, sc, name, name);
  return box;
}
static void section(GtkWidget *box, const char *t) {
  GtkWidget *l = gtk_label_new(t);
  gtk_style_context_add_class(gtk_widget_get_style_context(l), "section");
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
}
static GtkWidget *row(GtkWidget *box, const char *title, const char *sub, GtkWidget *w) {
  GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *t = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_style_context_add_class(gtk_widget_get_style_context(r), "row");
  GtkWidget *l = gtk_label_new(title);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_box_pack_start(GTK_BOX(t), l, FALSE, FALSE, 0);
  if (sub) {
    GtkWidget *s = gtk_label_new(sub);
    gtk_label_set_xalign(GTK_LABEL(s), 0);
    gtk_label_set_line_wrap(GTK_LABEL(s), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(s), "dim");
    gtk_box_pack_start(GTK_BOX(t), s, FALSE, FALSE, 0);
  }
  gtk_box_pack_start(GTK_BOX(r), t, TRUE, TRUE, 0);
  gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
  gtk_box_pack_end(GTK_BOX(r), w, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), r, FALSE, FALSE, 0);
  return r;
}
static void slider(GtkWidget *b, const char *title, const char *sub, const char *g, const char *k, char *def, double lo, double hi, double step) {
  GtkWidget *sc = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, lo, hi, step);
  gtk_scale_set_draw_value(GTK_SCALE(sc), FALSE);
  gtk_widget_set_size_request(sc, 220, -1);
  char *v = sget(g, k, def);
  gtk_range_set_value(GTK_RANGE(sc), g_ascii_strtod(v, NULL));
  g_free(v); g_free(def);
  g_signal_connect(sc, "value-changed", G_CALLBACK(on_scale), key(g, k, TRUE));
  row(b, title, sub, sc);
}
static GtkWidget *sw(GtkWidget *box, const char *title, const char *sub, const char *g, const char *k, gboolean def, gboolean apply) {
  GtkWidget *s = gtk_switch_new();
  gtk_switch_set_active(GTK_SWITCH(s), bget(g, k, def));
  g_signal_connect(s, "notify::active", G_CALLBACK(on_switch), key(g, k, apply));
  row(box, title, sub, s);
  return s;
}
static GtkWidget *spin(GtkWidget *box, const char *title, const char *sub, const char *g, const char *k, int def, int lo, int hi, gboolean apply) {
  GtkWidget *s = gtk_spin_button_new_with_range(lo, hi, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(s), iget(g, k, def));
  g_signal_connect(s, "value-changed", G_CALLBACK(on_spin), key(g, k, apply));
  row(box, title, sub, s);
  return s;
}
/* opciones: "id", "texto", ..., NULL */
static GtkWidget *combo(GtkWidget *box, const char *title, const char *sub, const char *g, const char *k, const char *def, gboolean apply, ...) {
  GtkWidget *c = gtk_combo_box_text_new();
  va_list ap;
  va_start(ap, apply);
  const char *id;
  while ((id = va_arg(ap, const char *))) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), id, va_arg(ap, const char *));
  va_end(ap);
  char *cur = sget(g, k, def);
  if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), cur)) { /* valor propio: mostrarlo igual */
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), cur, cur);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), cur);
  }
  g_free(cur);
  g_signal_connect(c, "changed", G_CALLBACK(on_combo), key(g, k, apply));
  row(box, title, sub, c);
  return c;
}
/* temas de iconos y de cursor instalados */
static GtkWidget *theme_combo(GtkWidget *box, const char *title, const char *g, const char *k, const char *def, gboolean cursors) {
  GtkWidget *c = gtk_combo_box_text_new();
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  char *dirs[] = {g_build_filename(g_get_home_dir(), ".icons", NULL), g_build_filename(g_get_user_data_dir(), "icons", NULL),
                  g_strdup("/usr/local/share/icons"), g_strdup("/usr/share/icons"), NULL};
  GList *names = NULL;
  for (int i = 0; dirs[i]; i++) {
    GDir *d = g_dir_open(dirs[i], 0, NULL);
    const char *n;
    while (d && (n = g_dir_read_name(d))) {
      char *cur = g_build_filename(dirs[i], n, "cursors", NULL), *idx = g_build_filename(dirs[i], n, "index.theme", NULL);
      gboolean has_cur = g_file_test(cur, G_FILE_TEST_IS_DIR), ok = cursors ? has_cur : FALSE;
      if (!cursors && g_file_test(idx, G_FILE_TEST_EXISTS)) { /* tema de iconos: index.theme con carpetas de iconos */
        char *s = NULL;
        g_file_get_contents(idx, &s, NULL, NULL);
        ok = s && strstr(s, "Directories=") && strcmp(n, "default") && strcmp(n, "hicolor") && strcmp(n, "locolor");
        g_free(s);
      }
      if (ok && !g_hash_table_contains(seen, n)) { g_hash_table_add(seen, g_strdup(n)); names = g_list_insert_sorted(names, g_strdup(n), (GCompareFunc)g_ascii_strcasecmp); }
      g_free(cur); g_free(idx);
    }
    if (d) g_dir_close(d);
    g_free(dirs[i]);
  }
  for (GList *l = names; l; l = l->next) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), l->data, l->data);
  g_list_free_full(names, g_free);
  g_hash_table_unref(seen);
  char *v = sget(g, k, def);
  if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), v)) { gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), v, v); gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), v); }
  g_free(v);
  g_signal_connect(c, "changed", G_CALLBACK(on_combo), key(g, k, TRUE));
  row(box, title, NULL, c);
  return c;
}

static GtkWidget *button(GtkWidget *box, const char *title, const char *sub, const char *label, GCallback cb);
#include "keyboard.h"

static void run(const char *cmd) {
  char **v = NULL;
  if (g_shell_parse_argv(cmd, NULL, &v, NULL)) g_spawn_async(NULL, v, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
  g_strfreev(v);
}
/* ---------- fondo ---------- */
/* file: "wallpaper" o "lockscreen" (este ademas puede volver a usar el fondo del escritorio) */
static void picture_dialog(const char *file) {
  gboolean lockscr = !strcmp(file, "lockscreen");
  GtkWidget *d = gtk_file_chooser_dialog_new(lockscr ? "Choose lock screen background" : "Choose wallpaper", NULL, GTK_FILE_CHOOSER_ACTION_OPEN,
                                             "Solid color...", 1, "Cancel", GTK_RESPONSE_CANCEL, lockscr ? "Use this picture" : "Set as wallpaper",
                                             GTK_RESPONSE_ACCEPT, NULL);
  if (lockscr) gtk_dialog_add_button(GTK_DIALOG(d), "Same as desktop", 2);
  GtkFileFilter *f = gtk_file_filter_new();
  gtk_file_filter_set_name(f, "Pictures"); /* los que sabe leer labwc-shell */
  for (const char *const *e = (const char *const[]){"*.png", "*.jpg", "*.jpeg", "*.bmp", "*.gif", "*.PNG", "*.JPG", "*.JPEG", NULL}; *e; e++) gtk_file_filter_add_pattern(f, *e);
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
  const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
  if (pics) gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), pics);
  gtk_file_chooser_add_shortcut_folder(GTK_FILE_CHOOSER(d), "/usr/share/wallpapers", NULL);
  gtk_window_set_default_size(GTK_WINDOW(d), 800, 520);
  int r = gtk_dialog_run(GTK_DIALOG(d));
  char *cfg = g_build_filename(g_get_user_config_dir(), "labwc", file, NULL);
  if (r == 2) g_file_set_contents(cfg, "desktop", -1, NULL);
  if (r == 1) { /* color liso: casi no gasta memoria */
    gtk_widget_hide(d);
    GtkWidget *c = gtk_color_chooser_dialog_new("Wallpaper color", NULL);
    gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(c), FALSE);
    if (gtk_dialog_run(GTK_DIALOG(c)) == GTK_RESPONSE_OK) {
      GdkRGBA rgba; gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(c), &rgba);
      char *v = g_strdup_printf("#%02x%02x%02x", (int)(rgba.red * 255 + .5), (int)(rgba.green * 255 + .5), (int)(rgba.blue * 255 + .5));
      g_file_set_contents(cfg, v, -1, NULL); g_free(v);
    }
    gtk_widget_destroy(c);
  }
  if (r == GTK_RESPONSE_ACCEPT) {
    char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    if (path) g_file_set_contents(cfg, path, -1, NULL);
    g_free(path);
  }
  g_free(cfg);
  gtk_widget_destroy(d);
  }

/* ---------- boton de Inicio ---------- */
static void on_start_text(GtkEntry *e, gpointer u) {
  g_key_file_set_string(kf, "bar", "start_text", gtk_entry_get_text(e));
  changed(FALSE);
}
static void on_start_icon(GtkEntry *e, gpointer u) {
  g_key_file_set_string(kf, "bar", "start_icon", gtk_entry_get_text(e));
  changed(FALSE);
}
static void start_icon_browse(GtkButton *b, gpointer entry) {
  GtkWidget *d = gtk_file_chooser_dialog_new("Choose Start button icon", NULL, GTK_FILE_CHOOSER_ACTION_OPEN, "Cancel", GTK_RESPONSE_CANCEL,
                                             "Use this icon", GTK_RESPONSE_ACCEPT, NULL);
  GtkFileFilter *f = gtk_file_filter_new();
  gtk_file_filter_set_name(f, "Pictures");
  for (const char *const *e = (const char *const[]){"*.svg", "*.png", "*.jpg", "*.jpeg", "*.SVG", "*.PNG", NULL}; *e; e++) gtk_file_filter_add_pattern(f, *e);
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
  gtk_file_chooser_add_shortcut_folder(GTK_FILE_CHOOSER(d), "/usr/share/icons", NULL);
  gtk_window_set_default_size(GTK_WINDOW(d), 800, 520);
  if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
    char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    if (path) gtk_entry_set_text(GTK_ENTRY(entry), path);
    g_free(path);
  }
  gtk_widget_destroy(d);
}
static void start_button(GtkWidget *b) {
  GtkWidget *t = gtk_entry_new();
  char *v = g_key_file_get_string(kf, "bar", "start_text", NULL); /* vacio = sin texto */
  gtk_entry_set_text(GTK_ENTRY(t), v ? v : "Start");
  g_free(v);
  gtk_entry_set_placeholder_text(GTK_ENTRY(t), "No text");
  gtk_entry_set_width_chars(GTK_ENTRY(t), 14);
  g_signal_connect(t, "changed", G_CALLBACK(on_start_text), NULL);
  row(b, "Start button text", "Leave it empty to show only the icon", t);
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6), *i = gtk_entry_new(), *br = gtk_button_new_with_label("Browse...");
  v = g_key_file_get_string(kf, "bar", "start_icon", NULL);
  gtk_entry_set_text(GTK_ENTRY(i), v ? v : "");
  g_free(v);
  gtk_entry_set_placeholder_text(GTK_ENTRY(i), "No icon");
  gtk_entry_set_width_chars(GTK_ENTRY(i), 18);
  g_signal_connect(i, "changed", G_CALLBACK(on_start_icon), NULL);
  g_signal_connect(br, "clicked", G_CALLBACK(start_icon_browse), i);
  gtk_box_pack_start(GTK_BOX(h), i, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(h), br, FALSE, FALSE, 0);
  row(b, "Start button icon", "A picture (SVG or PNG) or an icon name, like start-here", h);
}
/* barritas de RAM, CPU y red: el texto de al lado y el interruptor en el mismo renglon */
static void on_entry_text(GtkEntry *e, Key *k) {
  g_key_file_set_string(kf, k->group, k->key, gtk_entry_get_text(e));
  changed(k->apply);
}
static void meter_row(GtkWidget *b, const char *title, const char *k, const char *tk, const char *def) {
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *t = gtk_entry_new(), *s = gtk_switch_new();
  char *v = g_key_file_get_string(kf, "bar", tk, NULL); /* vacio = solo la barrita */
  gtk_entry_set_text(GTK_ENTRY(t), v ? v : def);
  g_free(v);
  gtk_entry_set_placeholder_text(GTK_ENTRY(t), "No text");
  gtk_entry_set_width_chars(GTK_ENTRY(t), 10);
  g_signal_connect(t, "changed", G_CALLBACK(on_entry_text), key("bar", tk, FALSE));
  gtk_switch_set_active(GTK_SWITCH(s), bget("bar", k, FALSE));
  gtk_widget_set_valign(s, GTK_ALIGN_CENTER);
  g_signal_connect(s, "notify::active", G_CALLBACK(on_switch), key("bar", k, FALSE));
  gtk_box_pack_start(GTK_BOX(h), t, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(h), s, FALSE, FALSE, 0);
  row(b, title, "Text next to the bar", h);
}
static void wallpaper_dialog(void) { picture_dialog("wallpaper"); }
static void wallpaper(GtkButton *b, gpointer u) { wallpaper_dialog(); }
static void on_dim(GtkRange *r, gpointer u) {
  g_key_file_set_integer(kf, "lock", "dim", (int)gtk_range_get_value(r));
  changed(FALSE);
}
/* labwc-settings dim ORIGEN DESTINO PORCENTAJE: copia oscurecida para la pantalla de bloqueo */
static int dim_image(const char *src, const char *dst, int pct) {
  GdkPixbuf *p = gdk_pixbuf_new_from_file(src, NULL);
  if (!p) return 1;
  int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p);
  if (w > 3840) { /* mas grande no se nota y tarda en bloquear */
    GdkPixbuf *s = gdk_pixbuf_scale_simple(p, 3840, (int)((double)h * 3840 / w), GDK_INTERP_BILINEAR);
    g_object_unref(p); p = s;
    if (!p) return 1;
  }
  if (gdk_pixbuf_get_has_alpha(p)) { GdkPixbuf *s = gdk_pixbuf_add_alpha(p, FALSE, 0, 0, 0); g_object_unref(p); p = s; }
  int n = gdk_pixbuf_get_n_channels(p), rs = gdk_pixbuf_get_rowstride(p), k = 100 - CLAMP(pct, 0, 95);
  w = gdk_pixbuf_get_width(p); h = gdk_pixbuf_get_height(p);
  guchar *px = gdk_pixbuf_get_pixels(p);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      guchar *q = px + y * rs + x * n;
      for (int c = 0; c < 3; c++) q[c] = q[c] * k / 100;
    }
  char *tmp = g_strconcat(dst, ".tmp", NULL);
  gboolean ok = gdk_pixbuf_save(p, tmp, "jpeg", NULL, "quality", "92", NULL) && !g_rename(tmp, dst);
  g_unlink(tmp); g_free(tmp);
  g_object_unref(p);
  return !ok;
}
static void lock_bg(GtkButton *b, gpointer u) { picture_dialog("lockscreen"); }
/* ---------- que compartir (OBS, videollamadas) ----------
 * xdg-desktop-portal-wlr manda una linea por pantalla o ventana; se devuelve la elegida tal cual. */
static void share_pick(GtkListBox *l, GtkListBoxRow *r, GtkDialog *d) { gtk_dialog_response(d, gtk_list_box_row_get_index(r) + 1); }
static void share_dialog(void) {
  GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
  char b[1024];
  while (fgets(b, sizeof b, stdin)) {
    b[strcspn(b, "\n")] = 0;
    if (*b) g_ptr_array_add(a, g_strdup(b));
  }
  if (a->len == 1) puts(a->pdata[0]); /* solo hay una opcion: sin preguntar */
  if (a->len < 2) return;
  GtkWidget *d = gtk_dialog_new_with_buttons("Share your screen", NULL, 0, "Cancel", GTK_RESPONSE_CANCEL, NULL);
  GtkWidget *l = gtk_list_box_new(), *sw = gtk_scrolled_window_new(NULL, NULL);
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(l), GTK_SELECTION_NONE);
  for (guint i = 0; i < a->len; i++) {
    const char *s = a->pdata[i];
    gboolean win = g_str_has_prefix(s, "Window: "), mon = g_str_has_prefix(s, "Monitor: ");
    char *name = g_strdup(win ? s + 8 : mon ? s + 9 : s);
    char *p = win ? g_strrstr(name, " (") : NULL; /* el identificador interno no se muestra */
    if (p) *p = 0;
    GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *t = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(t), 0);
    gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(t), 50);
    gtk_box_pack_start(GTK_BOX(h), gtk_image_new_from_icon_name(win ? "window-new" : "video-display", GTK_ICON_SIZE_DND), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(h), t, TRUE, TRUE, 0);
    g_object_set(h, "margin", 10, NULL);
    gtk_container_add(GTK_CONTAINER(l), h);
    g_free(name);
  }
  g_signal_connect(l, "row-activated", G_CALLBACK(share_pick), d);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 420);
  gtk_container_add(GTK_CONTAINER(sw), l);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), sw, TRUE, TRUE, 0);
  gtk_window_set_default_size(GTK_WINDOW(d), 460, -1);
  gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
  gtk_widget_show_all(d);
  gtk_widget_grab_focus(GTK_WIDGET(gtk_list_box_get_row_at_index(GTK_LIST_BOX(l), 0)));
  int r = gtk_dialog_run(GTK_DIALOG(d));
  if (r > 0 && r <= (int)a->len) puts(a->pdata[r - 1]);
}

/* ---------- energia: bateria e hibernar ---------- */
static gboolean logind_yes(const char *m) {
  GDBusConnection *c = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
  GVariant *r = c ? g_dbus_connection_call_sync(c, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", m, NULL,
                                                G_VARIANT_TYPE("(s)"), 0, 2000, NULL, NULL) : NULL;
  const char *v = NULL;
  if (r) g_variant_get(r, "(&s)", &v);
  gboolean ok = v && !strcmp(v, "yes");
  if (r) g_variant_unref(r);
  if (c) g_object_unref(c);
  return ok;
}
static gboolean has_battery(void) {
  GDir *d = g_dir_open("/sys/class/power_supply", 0, NULL);
  const char *n;
  gboolean r = FALSE;
  while (d && !r && (n = g_dir_read_name(d))) {
    char *p = g_build_filename("/sys/class/power_supply", n, "type", NULL), *t = NULL, *sp = g_build_filename("/sys/class/power_supply", n, "scope", NULL), *sc = NULL;
    g_file_get_contents(p, &t, NULL, NULL);
    g_file_get_contents(sp, &sc, NULL, NULL);
    r = t && g_str_has_prefix(t, "Battery") && !(sc && g_str_has_prefix(sc, "Device"));
    g_free(p); g_free(t); g_free(sp); g_free(sc);
  }
  if (d) g_dir_close(d);
  return r;
}
/* el tiempo antes de hibernar lo lee el sistema (systemd): se escribe con sudo en una terminal */
static void on_hibernate(GtkComboBox *c, gpointer u) {
  const char *id = gtk_combo_box_get_active_id(c);
  if (!id) return;
  int min = atoi(id);
  g_key_file_set_integer(kf, "power", "hibernate_after", min);
  changed(FALSE);
  char *script = min > 0 ? g_strdup_printf("mkdir -p /etc/systemd/sleep.conf.d /etc/systemd/logind.conf.d && "
                                           "printf '[Sleep]\\nHibernateDelaySec=%dmin\\n' > /etc/systemd/sleep.conf.d/labwc-ligero.conf && "
                                           "printf '[Login]\\nHandleLidSwitch=suspend-then-hibernate\\n' > /etc/systemd/logind.conf.d/labwc-ligero.conf && "
                                           "systemctl kill -s HUP systemd-logind", min)
                         : g_strdup("rm -f /etc/systemd/sleep.conf.d/labwc-ligero.conf /etc/systemd/logind.conf.d/labwc-ligero.conf && "
                                    "systemctl kill -s HUP systemd-logind");
  char *cmd = g_strdup_printf("echo 'Saving the sleep setting for the whole system (asks for your password).'; echo; "
                              "if sudo sh -c \"%s\"; then echo Done.; else echo 'Not saved.'; fi; sleep 2", script);
  const char *v[] = {"foot", "-T", "Sleep settings", "-W", "70x8", "sh", "-c", cmd, NULL};
  g_spawn_async(NULL, (char **)v, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
  g_free(script); g_free(cmd);
}
static void power_page(GtkWidget *b) {
  gboolean hib = logind_yes("CanHibernate");
  if (has_battery()) {
    section(b, "Battery");
    combo(b, "Low battery warning", NULL, "battery", "low", "15", FALSE, "0", "Off", "10", "At 10%", "15", "At 15%", "20", "At 20%", "25", "At 25%",
          "30", "At 30%", NULL);
    combo(b, "Critical battery level", NULL, "battery", "critical", "5", FALSE, "0", "Off", "3", "3%", "5", "5%", "7", "7%", "10", "10%", NULL);
    if (hib)
      combo(b, "At critical level", "One minute after the warning, if it's still unplugged", "battery", "critical_action", "suspend", FALSE, "suspend",
            "Sleep", "hibernate", "Hibernate", "poweroff", "Shut down", "none", "Only warn", NULL);
    else
      combo(b, "At critical level", "One minute after the warning, if it's still unplugged", "battery", "critical_action", "suspend", FALSE, "suspend",
            "Sleep", "poweroff", "Shut down", "none", "Only warn", NULL);
  }
  section(b, "Hibernate");
  if (!hib) {
    GtkWidget *l = gtk_label_new("Not available");
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
    row(b, "Hibernate", "This computer can't hibernate (it needs swap on disk as big as the RAM)", l);
    return;
  }
  GtkWidget *c = gtk_combo_box_text_new();
  const char *opt[][2] = {{"0", "Never"}, {"30", "30 minutes"}, {"60", "1 hour"}, {"120", "2 hours"}, {"180", "3 hours"}, {"360", "6 hours"}};
  for (guint i = 0; i < G_N_ELEMENTS(opt); i++) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), opt[i][0], opt[i][1]);
  char *cur = g_strdup_printf("%d", iget("power", "hibernate_after", 0));
  if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), cur)) { gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), cur, cur); gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), cur); }
  g_free(cur);
  g_signal_connect(c, "changed", G_CALLBACK(on_hibernate), NULL);
  row(b, "Hibernate after sleeping for", "Saves everything to disk and turns off, so a sleeping laptop doesn't run out of battery", c);
}

static void update_now(void) {
  char *cmd = g_build_filename(g_get_home_dir(), ".local/bin/labwc-ligero", NULL);
  const char *v[] = {"foot", "-T", "Update", "sh", "-c", "\"$0\" update; echo; printf 'Press Enter to close'; read x", cmd, NULL};
  g_spawn_async(NULL, (char **)v, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
  g_free(cmd);
}
static GtkWidget *button(GtkWidget *box, const char *title, const char *sub, const char *label, GCallback cb) {
  GtkWidget *b = gtk_button_new_with_label(label);
  g_signal_connect(b, "clicked", cb, NULL);
  row(box, title, sub, b);
  return b;
}

/* ---------- avisos ---------- */
/* ---------- pantallas (wlr-randr; se guarda en ~/.config/labwc/monitors, propio de cada compu) ---------- */
typedef struct {
  char *name, *mode, *old_mode; /* mode: "1920x1080@60.000000" */
  double scale, old_scale;
  GtkWidget *mc, *sc;
  int x, y; /* posicion en el escritorio, en pixeles logicos */
  gboolean turned; /* girada 90 o 270 grados */
} Mon;
static GPtrArray *mons;
static guint revert_id;
static int revert_left;
static GtkWidget *revert_dlg;

static char *mon_cmd(Mon *m, const char *mode, double scale) {
  char s[G_ASCII_DTOSTR_BUF_SIZE];
  g_ascii_formatd(s, sizeof s, "%g", scale);
  return g_strdup_printf("wlr-randr --output %s --mode %s --scale %s", m->name, mode, s);
}
static gboolean mon_set(Mon *m, const char *mode, double scale) {
  char *c = mon_cmd(m, mode, scale);
  int st = -1;
  g_spawn_command_line_sync(c, NULL, NULL, &st, NULL);
  g_free(c);
  return st == 0;
}
/* reescribe la linea de esta pantalla y deja las demas como estaban */
static void mon_save(Mon *m) {
  char *p = g_build_filename(cfg, "monitors", NULL), *old = NULL;
  GString *s = g_string_new("#!/bin/sh\n# Pantallas de esta compu (Settings > Display). La barra aplica cada linea al conectarse esa pantalla.\n");
  char *tag = g_strdup_printf("--output %s ", m->name);
  if (g_file_get_contents(p, &old, NULL, NULL)) {
    char **l = g_strsplit(old, "\n", -1);
    for (char **x = l; *x; x++)
      if (g_str_has_prefix(*x, "wlr-randr ") && !strstr(*x, tag)) g_string_append_printf(s, "%s\n", *x);
    g_strfreev(l);
  }
  char *c = mon_cmd(m, m->mode, m->scale);
  g_string_append_printf(s, "%s\n", c);
  g_file_set_contents(p, s->str, -1, NULL);
  g_free(c); g_free(tag); g_free(old); g_free(p);
  g_string_free(s, TRUE);
}
/* ---------- acomodo: arrastrar las pantallas como en Windows (se guarda en ~/.config/labwc/layouts,
 * una linea por cada combinacion de pantallas; la barra la aplica al conectarlas) ---------- */
static GtkWidget *arr_area;
static Mon *arr_drag;
static double arr_k = 1, arr_ox, arr_oy, arr_px, arr_py;
static int arr_sx, arr_sy;

static void mon_size(Mon *m, int *w, int *h) {
  int a = 1920, b = 1080;
  if (m->mode) sscanf(m->mode, "%dx%d", &a, &b);
  double s = m->scale > 0 ? m->scale : 1;
  *w = (int)((m->turned ? b : a) / s + .5);
  *h = (int)((m->turned ? a : b) / s + .5);
}
static gboolean mon_over(Mon *a, int x, int y, Mon *b) {
  int aw, ah, bw, bh;
  mon_size(a, &aw, &ah); mon_size(b, &bw, &bh);
  return x < b->x + bw && x + aw > b->x && y < b->y + bh && y + ah > b->y;
}
/* pega m al borde mas cercano de alguna de las pantallas fijas: sin huecos ni encimadas,
 * para que el raton siempre pueda pasar */
static void mon_snap(Mon *m, GPtrArray *fixed) {
  int w, h, bx = m->x, by = m->y;
  double best = -1;
  mon_size(m, &w, &h);
  for (guint i = 0; i < fixed->len; i++) {
    Mon *o = fixed->pdata[i];
    int ow, oh;
    mon_size(o, &ow, &oh);
    for (int side = 0; side < 4; side++) { /* izquierda, derecha, arriba, abajo */
      gboolean horiz = side < 2;
      int len = horiz ? h : w, olen = horiz ? oh : ow, o0 = horiz ? o->y : o->x, v = horiz ? m->y : m->x;
      int min = MIN(len, olen) / 5, grab = MIN(len, olen) / 8;
      v = CLAMP(v, o0 - len + min, o0 + olen - min);
      /* iman: alinear arriba, centro o abajo */
      if (ABS(v - o0) < grab) v = o0;
      else if (ABS(v - (o0 + olen - len)) < grab) v = o0 + olen - len;
      else if (ABS(v - (o0 + (olen - len) / 2)) < grab) v = o0 + (olen - len) / 2;
      int x = horiz ? (side == 0 ? o->x - w : o->x + ow) : v;
      int y = horiz ? v : (side == 2 ? o->y - h : o->y + oh);
      gboolean hit = FALSE;
      for (guint j = 0; j < fixed->len; j++) hit |= mon_over(m, x, y, fixed->pdata[j]);
      double d = (double)(x - m->x) * (x - m->x) + (double)(y - m->y) * (y - m->y);
      if (!hit && (best < 0 || d < best)) { best = d; bx = x; by = y; }
    }
  }
  m->x = bx; m->y = by;
}
static gboolean mon_touch(Mon *a, Mon *b) {
  int aw, ah, bw, bh;
  mon_size(a, &aw, &ah); mon_size(b, &bw, &bh);
  gboolean ox = a->x < b->x + bw && b->x < a->x + aw, oy = a->y < b->y + bh && b->y < a->y + ah;
  return ((a->x + aw == b->x || b->x + bw == a->x) && oy) || ((a->y + ah == b->y || b->y + bh == a->y) && ox);
}
/* a partir de "base": las que ya la tocan sin encimarse se quedan, las demas se pegan */
static void mon_arrange(Mon *base) {
  GPtrArray *done = g_ptr_array_new();
  g_ptr_array_add(done, base);
  gboolean more = TRUE;
  while (more) {
    more = FALSE;
    for (guint i = 0; i < mons->len; i++) {
      Mon *m = mons->pdata[i];
      if (g_ptr_array_find(done, m, NULL)) continue;
      gboolean touch = FALSE, hit = FALSE;
      for (guint j = 0; j < done->len; j++) { touch |= mon_touch(m, done->pdata[j]); hit |= mon_over(m, m->x, m->y, done->pdata[j]); }
      if (touch && !hit) { g_ptr_array_add(done, m); more = TRUE; }
    }
    if (more) continue;
    for (guint i = 0; i < mons->len; i++) {
      Mon *m = mons->pdata[i];
      if (g_ptr_array_find(done, m, NULL)) continue;
      mon_snap(m, done);
      g_ptr_array_add(done, m);
      more = TRUE;
      break;
    }
  }
  g_ptr_array_free(done, TRUE);
  int x0 = G_MAXINT, y0 = G_MAXINT;
  for (guint i = 0; i < mons->len; i++) { Mon *m = mons->pdata[i]; x0 = MIN(x0, m->x); y0 = MIN(y0, m->y); }
  for (guint i = 0; i < mons->len; i++) { Mon *m = mons->pdata[i]; m->x -= x0; m->y -= y0; }
}
static gboolean layout_same(const char *line) { /* la linea es de estas mismas pantallas? */
  guint n = 0;
  for (const char *p = line; (p = strstr(p, "--output ")); p += 9) n++;
  if (n != mons->len) return FALSE;
  for (guint i = 0; i < mons->len; i++) {
    char *tag = g_strdup_printf("--output %s ", ((Mon *)mons->pdata[i])->name);
    gboolean in = strstr(line, tag) != NULL;
    g_free(tag);
    if (!in) return FALSE;
  }
  return TRUE;
}
static void layout_apply(void) {
  GString *c = g_string_new("wlr-randr");
  for (guint i = 0; i < mons->len; i++) {
    Mon *m = mons->pdata[i];
    g_string_append_printf(c, " --output %s --pos %d,%d", m->name, m->x, m->y);
  }
  int st = -1;
  g_spawn_command_line_sync(c->str, NULL, NULL, &st, NULL);
  if (st == 0) {
    char *p = g_build_filename(cfg, "layouts", NULL), *old = NULL;
    GString *s = g_string_new("# Acomodo de las pantallas (Settings > Display). Una linea por combinacion.\n");
    if (g_file_get_contents(p, &old, NULL, NULL)) {
      char **l = g_strsplit(old, "\n", -1);
      for (char **x = l; *x; x++)
        if (g_str_has_prefix(*x, "wlr-randr ") && !layout_same(*x)) g_string_append_printf(s, "%s\n", *x);
      g_strfreev(l);
    }
    g_string_append_printf(s, "%s\n", c->str);
    g_file_set_contents(p, s->str, -1, NULL);
    g_free(p); g_free(old);
    g_string_free(s, TRUE);
  }
  g_string_free(c, TRUE);
}
static gboolean arr_draw(GtkWidget *a, cairo_t *cr, gpointer u) {
  int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
  if (!arr_drag) { /* ajustar la vista; quieta mientras se arrastra */
    int x0 = G_MAXINT, y0 = G_MAXINT, x1 = G_MININT, y1 = G_MININT;
    for (guint i = 0; i < mons->len; i++) {
      Mon *m = mons->pdata[i];
      int w, h;
      mon_size(m, &w, &h);
      x0 = MIN(x0, m->x); y0 = MIN(y0, m->y); x1 = MAX(x1, m->x + w); y1 = MAX(y1, m->y + h);
    }
    arr_k = MIN(W / ((x1 - x0) * 1.6), H / ((y1 - y0) * 1.4));
    arr_ox = (W - (x1 - x0) * arr_k) / 2 - x0 * arr_k;
    arr_oy = (H - (y1 - y0) * arr_k) / 2 - y0 * arr_k;
  }
  cairo_set_source_rgb(cr, .10, .11, .13);
  cairo_paint(cr);
  for (guint i = 0; i < mons->len; i++) {
    Mon *m = mons->pdata[i];
    int w, h;
    mon_size(m, &w, &h);
    double x = arr_ox + m->x * arr_k, y = arr_oy + m->y * arr_k;
    cairo_rectangle(cr, x + 1, y + 1, w * arr_k - 2, h * arr_k - 2);
    if (m == arr_drag) cairo_set_source_rgba(cr, .0, .47, .84, .85);
    else cairo_set_source_rgb(cr, .22, .24, .28);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, .45, .5, .58);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    char *t = g_strdup_printf("%u\n%s\n%d × %d", i + 1, m->name, w, h);
    PangoLayout *l = gtk_widget_create_pango_layout(a, t);
    pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_move_to(cr, x + (w * arr_k - tw) / 2, y + (h * arr_k - th) / 2);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
    g_free(t);
  }
  return TRUE;
}
static gboolean arr_press(GtkWidget *a, GdkEventButton *e, gpointer u) {
  if (e->button != 1) return TRUE;
  for (guint i = 0; i < mons->len; i++) {
    Mon *m = mons->pdata[i];
    int w, h;
    mon_size(m, &w, &h);
    double x = (e->x - arr_ox) / arr_k, y = (e->y - arr_oy) / arr_k;
    if (x >= m->x && x < m->x + w && y >= m->y && y < m->y + h) {
      arr_drag = m; arr_px = e->x; arr_py = e->y; arr_sx = m->x; arr_sy = m->y;
    }
  }
  gtk_widget_queue_draw(a);
  return TRUE;
}
static gboolean arr_motion(GtkWidget *a, GdkEventMotion *e, gpointer u) {
  if (!arr_drag) return TRUE;
  arr_drag->x = arr_sx + (int)((e->x - arr_px) / arr_k);
  arr_drag->y = arr_sy + (int)((e->y - arr_py) / arr_k);
  gtk_widget_queue_draw(a);
  return TRUE;
}
static gboolean arr_release(GtkWidget *a, GdkEventButton *e, gpointer u) {
  if (!arr_drag || e->button != 1) return TRUE;
  Mon *m = arr_drag;
  arr_drag = NULL;
  if (m->x != arr_sx || m->y != arr_sy) {
    GPtrArray *others = g_ptr_array_new();
    for (guint i = 0; i < mons->len; i++) if (mons->pdata[i] != m) g_ptr_array_add(others, mons->pdata[i]);
    mon_snap(m, others);
    /* si al moverla otra quedo suelta (3 o mas), tambien se pega */
    mon_arrange(others->len > 1 ? others->pdata[0] : m);
    g_ptr_array_free(others, TRUE);
    layout_apply();
  }
  gtk_widget_queue_draw(a);
  return TRUE;
}
static void arrange_section(GtkWidget *box) {
  section(box, "Arrangement");
  GtkWidget *l = gtk_label_new("Drag each screen to where it really is: the mouse crosses through the sides that touch.");
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
  gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 4);
  arr_area = gtk_drawing_area_new();
  gtk_widget_set_size_request(arr_area, -1, 230);
  gtk_widget_add_events(arr_area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK);
  g_signal_connect(arr_area, "draw", G_CALLBACK(arr_draw), NULL);
  g_signal_connect(arr_area, "button-press-event", G_CALLBACK(arr_press), NULL);
  g_signal_connect(arr_area, "motion-notify-event", G_CALLBACK(arr_motion), NULL);
  g_signal_connect(arr_area, "button-release-event", G_CALLBACK(arr_release), NULL);
  gtk_box_pack_start(GTK_BOX(box), arr_area, FALSE, FALSE, 0);
}
static void mon_widgets(Mon *m) { /* poner los combos sin disparar otro cambio */
  g_signal_handlers_block_matched(m->mc, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, m);
  g_signal_handlers_block_matched(m->sc, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, m);
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->mc), m->mode);
  char s[G_ASCII_DTOSTR_BUF_SIZE];
  g_ascii_formatd(s, sizeof s, "%g", m->scale);
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->sc), s);
  g_signal_handlers_unblock_matched(m->mc, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, m);
  g_signal_handlers_unblock_matched(m->sc, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, m);
}
static void mon_done(Mon *m, gboolean keep) {
  if (revert_id) { g_source_remove(revert_id); revert_id = 0; }
  if (revert_dlg) { gtk_widget_destroy(revert_dlg); revert_dlg = NULL; }
  if (keep) {
    mon_save(m);
    if (arr_area) { mon_arrange(mons->pdata[0]); layout_apply(); } /* cambio de tamano: volver a pegarlas */
  } else {
    mon_set(m, m->old_mode, m->old_scale);
    g_free(m->mode); m->mode = g_strdup(m->old_mode); m->scale = m->old_scale;
  }
  g_free(m->old_mode); m->old_mode = NULL;
  mon_widgets(m);
  if (arr_area) gtk_widget_queue_draw(arr_area);
}
static gboolean revert_tick(gpointer u) {
  if (--revert_left <= 0) { revert_id = 0; mon_done(u, FALSE); return G_SOURCE_REMOVE; }
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(revert_dlg), "Going back to the previous settings in %d seconds.", revert_left);
  return G_SOURCE_CONTINUE;
}
static void revert_resp(GtkDialog *d, int r, Mon *m) { mon_done(m, r == GTK_RESPONSE_ACCEPT); }
static void mon_changed(GtkComboBox *c, Mon *m) {
  if (m->old_mode) return; /* ya hay una pregunta abierta */
  const char *mode = gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->mc)), *sc = gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->sc));
  if (!mode || !sc) return;
  double scale = g_ascii_strtod(sc, NULL);
  if (!strcmp(mode, m->mode) && scale == m->scale) return;
  m->old_mode = m->mode; m->old_scale = m->scale;
  m->mode = g_strdup(mode); m->scale = scale;
  if (!mon_set(m, mode, scale)) {
    char *wh = g_strndup(mode, strcspn(mode, "@")); /* misma resolucion, la frecuencia que elija */
    if (!mon_set(m, wh, scale)) { g_free(wh); mon_done(m, FALSE); return; }
    g_free(m->mode); m->mode = wh;
  }
  /* como en Windows: si la pantalla se queda en negro, vuelve sola */
  revert_dlg = gtk_message_dialog_new(GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(c))), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
                                      GTK_BUTTONS_NONE, "Keep these display settings?");
  gtk_dialog_add_buttons(GTK_DIALOG(revert_dlg), "Revert", GTK_RESPONSE_REJECT, "Keep changes", GTK_RESPONSE_ACCEPT, NULL);
  gtk_dialog_set_default_response(GTK_DIALOG(revert_dlg), GTK_RESPONSE_REJECT);
  revert_left = 16;
  revert_tick(m);
  g_signal_connect(revert_dlg, "response", G_CALLBACK(revert_resp), m);
  gtk_widget_show(revert_dlg);
  revert_id = g_timeout_add_seconds(1, revert_tick, m);
}
static void display_page(GtkWidget *box) {
  char *out = NULL;
  int st = -1;
  JsonParser *jp = json_parser_new();
  if (!g_spawn_command_line_sync("wlr-randr --json", &out, NULL, &st, NULL) || st != 0 || !json_parser_load_from_data(jp, out, -1, NULL) ||
      !JSON_NODE_HOLDS_ARRAY(json_parser_get_root(jp))) {
    char *wr = g_find_program_in_path("wlr-randr");
    GtkWidget *l = gtk_label_new(wr ? "Could not read the displays." : "Install wlr-randr to change the resolution.");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
    g_free(wr); g_free(out); g_object_unref(jp);
    return;
  }
  mons = g_ptr_array_new();
  GtkWidget *top = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 0);
  JsonArray *a = json_node_get_array(json_parser_get_root(jp));
  for (guint i = 0; i < json_array_get_length(a); i++) {
    JsonObject *o = json_array_get_object_element(a, i);
    if (!o || !json_object_get_boolean_member_with_default(o, "enabled", FALSE)) continue;
    Mon *m = g_new0(Mon, 1);
    m->name = g_strdup(json_object_get_string_member_with_default(o, "name", "?"));
    m->scale = json_object_get_double_member_with_default(o, "scale", 1);
    JsonObject *pos = json_object_has_member(o, "position") ? json_object_get_object_member(o, "position") : NULL;
    if (pos) { m->x = json_object_get_int_member_with_default(pos, "x", 0); m->y = json_object_get_int_member_with_default(pos, "y", 0); }
    const char *tr = json_object_get_string_member_with_default(o, "transform", "normal");
    m->turned = strstr(tr, "90") || strstr(tr, "270");
    const char *mk = json_object_get_string_member_with_default(o, "make", ""), *md = json_object_get_string_member_with_default(o, "model", "");
    char *title = *mk || *md ? g_strdup_printf("%s %s", mk, md) : g_strdup(m->name);
    section(box, g_strstrip(title));
    g_free(title);
    m->mc = gtk_combo_box_text_new();
    JsonArray *ms = json_object_has_member(o, "modes") ? json_object_get_array_member(o, "modes") : NULL;
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint j = 0; ms && j < json_array_get_length(ms); j++) {
      JsonObject *x = json_array_get_object_element(ms, j);
      int w = json_object_get_int_member_with_default(x, "width", 0), h = json_object_get_int_member_with_default(x, "height", 0);
      double r = json_object_get_double_member_with_default(x, "refresh", 0);
      char rs[G_ASCII_DTOSTR_BUF_SIZE];
      char *id = g_strdup_printf("%dx%d@%s", w, h, g_ascii_formatd(rs, sizeof rs, "%.6f", r));
      if (!w || g_hash_table_contains(seen, id)) { g_free(id); continue; }
      gboolean pref = json_object_get_boolean_member_with_default(x, "preferred", FALSE);
      char *lab = g_strdup_printf("%d × %d, %.0f Hz%s", w, h, r, pref ? " (recommended)" : "");
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->mc), id, lab);
      g_free(lab);
      if (json_object_get_boolean_member_with_default(x, "current", FALSE)) { g_free(m->mode); m->mode = g_strdup(id); }
      g_hash_table_add(seen, id);
    }
    g_hash_table_unref(seen);
    if (!m->mode) m->mode = g_strdup("");
    row(box, "Resolution", m->name, m->mc);
    m->sc = gtk_combo_box_text_new();
    static const char *const SC[] = {"1", "100%", "1.25", "125%", "1.5", "150%", "1.75", "175%", "2", "200%", NULL};
    for (int k = 0; SC[k]; k += 2) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->sc), SC[k], SC[k + 1]);
    char s[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(s, sizeof s, "%g", m->scale);
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->sc), s)) {
      char *pc = g_strdup_printf("%.0f%%", m->scale * 100);
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->sc), s, pc);
      g_free(pc);
    }
    row(box, "Scale", "Makes text, apps and the taskbar bigger", m->sc);
    mon_widgets(m);
    g_signal_connect(m->mc, "changed", G_CALLBACK(mon_changed), m);
    g_signal_connect(m->sc, "changed", G_CALLBACK(mon_changed), m);
    g_ptr_array_add(mons, m);
  }
  g_free(out);
  g_object_unref(jp);
  if (mons->len > 1) arrange_section(top);
}

static char *dnd_path(void) { return g_build_filename(g_get_user_runtime_dir(), "labwc-dnd", NULL); }
static void on_dnd(GObject *o, GParamSpec *p) {
  char *f = dnd_path();
  if (gtk_switch_get_active(GTK_SWITCH(o))) g_file_set_contents(f, "", 0, NULL); else g_unlink(f);
  g_free(f);
}
static void clear_clip(GtkButton *b, gpointer u) {
  GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(b))), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL,
                                        "Clear the clipboard history?");
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "Pinned items are kept.");
  if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
    run("cliphist wipe");
    char *t = g_build_filename(g_get_user_cache_dir(), "labwc-clip", NULL);
    GDir *dir = g_dir_open(t, 0, NULL);
    const char *n;
    while (dir && (n = g_dir_read_name(dir))) { char *f = g_build_filename(t, n, NULL); g_unlink(f); g_free(f); }
    if (dir) g_dir_close(dir);
    g_free(t);
  }
  gtk_widget_destroy(d);
}

/* ---------- apps predeterminadas (labwc-mimeapps.list, solo para esta sesion) ---------- */
typedef struct { const char *title, *type; const char *const *all; } AppKind;
static const char *const WEB[] = {"x-scheme-handler/http", "x-scheme-handler/https", "text/html", NULL};
static const char *const DIRS[] = {"inode/directory", NULL};
static const char *const TXT[] = {"text/plain", NULL};
static const char *const IMG[] = {"image/png", "image/jpeg", "image/gif", "image/webp", "image/bmp", "image/svg+xml", NULL};
static const char *const VID[] = {"video/mp4", "video/x-matroska", "video/webm", "video/quicktime", "video/x-msvideo", NULL};
static const char *const AUD[] = {"audio/mpeg", "audio/flac", "audio/ogg", "audio/x-wav", "audio/mp4", NULL};
static const char *const PDF[] = {"application/pdf", NULL};
static const AppKind KINDS[] = {{"Web browser", "x-scheme-handler/https", WEB}, {"Files", "inode/directory", DIRS}, {"Text editor", "text/plain", TXT},
                                {"Pictures", "image/png", IMG}, {"Videos", "video/mp4", VID}, {"Music", "audio/mpeg", AUD},
                                {"PDF documents", "application/pdf", PDF}};
static char *mime_path(void) { return g_build_filename(g_get_user_config_dir(), "labwc-mimeapps.list", NULL); }
static void on_app(GtkAppChooserButton *b, const AppKind *k) {
  GAppInfo *a = gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(b));
  if (!a) return;
  char *p = mime_path();
  GKeyFile *m = g_key_file_new();
  g_key_file_load_from_file(m, p, G_KEY_FILE_KEEP_COMMENTS, NULL);
  for (int i = 0; k->all[i]; i++) {
    /* el elegido primero; los anteriores quedan de respaldo */
    char *old = g_key_file_get_string(m, "Default Applications", k->all[i], NULL), *v;
    v = old && *old ? g_strdup_printf("%s;%s", g_app_info_get_id(a), old) : g_strdup(g_app_info_get_id(a));
    char **parts = g_strsplit(v, ";", -1);
    GString *s = g_string_new(NULL);
    GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
    for (int j = 0; parts[j]; j++)
      if (*parts[j] && !g_hash_table_contains(seen, parts[j])) { g_hash_table_add(seen, parts[j]); g_string_append_printf(s, "%s;", parts[j]); }
    g_key_file_set_string(m, "Default Applications", k->all[i], s->str);
    g_hash_table_unref(seen); g_string_free(s, TRUE); g_strfreev(parts); g_free(old); g_free(v);
  }
  g_key_file_save_to_file(m, p, NULL);
  g_key_file_free(m); g_free(p); g_object_unref(a);
}
static void apps_page(GtkWidget *box) {
  char *p = mime_path();
  GKeyFile *m = g_key_file_new();
  g_key_file_load_from_file(m, p, 0, NULL);
  for (size_t i = 0; i < G_N_ELEMENTS(KINDS); i++) {
    GtkWidget *b = gtk_app_chooser_button_new(KINDS[i].type);
    char *cur = g_key_file_get_string(m, "Default Applications", KINDS[i].type, NULL);
    if (cur) { /* mostrar el que se usa en labwc */
      char **ids = g_strsplit(cur, ";", -1);
      for (int j = 0; ids[j]; j++) {
        GDesktopAppInfo *a = *ids[j] ? g_desktop_app_info_new(ids[j]) : NULL;
        if (a) {
          GtkTreeModel *tm = gtk_combo_box_get_model(GTK_COMBO_BOX(b));
          GtkTreeIter it;
          gboolean ok = gtk_tree_model_get_iter_first(tm, &it);
          for (int n = 0; ok; n++, ok = gtk_tree_model_iter_next(tm, &it)) {
            GAppInfo *x = NULL;
            gtk_tree_model_get(tm, &it, 0, &x, -1); /* columna 0: GAppInfo */
            if (x && G_IS_APP_INFO(x) && !g_strcmp0(g_app_info_get_id(x), ids[j])) { gtk_combo_box_set_active(GTK_COMBO_BOX(b), n); ok = FALSE; }
            if (x && G_IS_OBJECT(x)) g_object_unref(x);
          }
          g_object_unref(a);
          break;
        }
      }
      g_strfreev(ids);
      g_free(cur);
    }
    gtk_widget_set_size_request(b, 240, -1);
    g_signal_connect(b, "changed", G_CALLBACK(on_app), (gpointer)&KINDS[i]);
    row(box, KINDS[i].title, NULL, b);
  }
  g_key_file_free(m);
  g_free(p);
}

/* ---------- memoria ---------- */
static long kb(const char *path, const char *field) {
  char *s = NULL;
  long v = 0;
  if (g_file_get_contents(path, &s, NULL, NULL)) { char *p = strstr(s, field); if (p) v = atol(p + strlen(field)); }
  g_free(s);
  return v;
}
static long pid_of(const char *comm) {
  GDir *d = g_dir_open("/proc", 0, NULL);
  const char *n;
  long r = 0;
  while (d && !r && (n = g_dir_read_name(d))) {
    if (n[0] < '1' || n[0] > '9') continue;
    char *p = g_strdup_printf("/proc/%s/comm", n), *s = NULL;
    if (g_file_get_contents(p, &s, NULL, NULL) && !strcmp(g_strstrip(s), comm)) r = atol(n);
    g_free(p); g_free(s);
  }
  if (d) g_dir_close(d);
  return r;
}
static char *memory_text(void) {
  long total = kb("/proc/meminfo", "MemTotal:"), avail = kb("/proc/meminfo", "MemAvailable:");
  char *p = g_strdup_printf("/proc/%ld/status", pid_of("labwc"));
  long lab = kb(p, "RssAnon:") + kb(p, "RssShmem:");
  g_free(p);
  long sh = 0;
  GDir *d = g_dir_open("/proc", 0, NULL);
  const char *n;
  while (d && (n = g_dir_read_name(d))) {
    if (n[0] < '1' || n[0] > '9') continue;
    char *c = g_strdup_printf("/proc/%s/comm", n), *s = NULL;
    if (g_file_get_contents(c, &s, NULL, NULL) && !strcmp(g_strstrip(s), "labwc-shell")) {
      char *r = g_strdup_printf("/proc/%s/smaps_rollup", n);
      sh += kb(r, "\nPss:");
      g_free(r);
    }
    g_free(c); g_free(s);
  }
  if (d) g_dir_close(d);
  return g_strdup_printf("Desktop: %ld MB (labwc %ld MB, bar %ld MB)\nWhole system: %ld MB used of %ld MB", (lab + sh) / 1024, lab / 1024, sh / 1024,
                         (total - avail) / 1024, total / 1024);
}

/* ---------- restaurar ---------- */
static void reset(GtkButton *b, gpointer win) {
  GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL, "Restore all settings to default?");
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "Wallpaper, default apps and clipboard history are not changed.");
  int r = gtk_dialog_run(GTK_DIALOG(d));
  gtk_widget_destroy(d);
  if (r != GTK_RESPONSE_OK) return;
  if (save_id) { g_source_remove(save_id); save_id = 0; }
  g_key_file_free(kf);
  kf = g_key_file_new();
  g_key_file_set_string(kf, "appearance", "accent", "#0078d4"); /* escribe algo para que la barra note el cambio */
  need_apply = TRUE;
  do_save(NULL);
  /* reabrir con los valores nuevos */
  char *self = g_file_read_link("/proc/self/exe", NULL);
  char *v[] = {self, NULL};
  g_spawn_async(NULL, v, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL);
  g_free(self);
  gtk_main_quit();
}

static const char *CSS = /* Configuracion de Windows 10 en modo oscuro: plano, sin tarjetas ni esquinas redondas */
    "window, .sidebar, stack{background:#1f1f1f;color:#fff}"
    "stacksidebar list{background:#171717;border-right:none}"
    "stacksidebar row{padding:11px 20px;color:#fff;border-radius:0}stacksidebar row:hover{background:#2b2b2b}"
    "stacksidebar row:selected{background:transparent;color:#fff;box-shadow:inset 4px 0 0 @accent}stacksidebar row:selected:hover{background:#2b2b2b}"
    ".title{font-size:28px;font-weight:300;margin-bottom:4px}"
    ".section{color:#fff;font-size:17px;font-weight:600;margin-top:18px}"
    ".row{background:transparent;border-radius:0;padding:6px 2px;margin:0}"
    ".dim{color:#9a9a9a;font-size:12px}"
    "button,combobox button,entry,spinbutton{border-radius:0;background:#333;color:#fff;border:2px solid transparent;box-shadow:none;background-image:none}"
    "button:hover,combobox button:hover{border-color:#858585}button:active{background:#666}"
    "entry{background:#1f1f1f;border-color:#999}entry:focus{border-color:@accent}"
    "switch{min-width:40px;min-height:16px;background:transparent;border:2px solid #ccc;border-radius:10px;box-shadow:none}"
    "switch slider{min-width:10px;min-height:10px;margin:1px 3px;background:#ccc;border:none;border-radius:5px;box-shadow:none}"
    "switch:checked{background:@accent;border-color:@accent}switch:checked slider{background:#fff}"
    "switch image{color:transparent}"
    "scale trough{min-height:2px;background:#999;border:none;border-radius:0}scale highlight{background:@accent;border:none;border-radius:0}"
    "scale slider{min-width:8px;min-height:22px;margin:-10px 0;background:@accent;border:none;border-radius:4px;box-shadow:none}"
    "scale slider:hover{background:#fff}"
    "button.suggested-action{background:@accent;color:#fff}"
    "check,radio{border-radius:0;border:2px solid #ccc;background:transparent}radio{border-radius:10px}"
    "check:checked,radio:checked{background:@accent;border-color:@accent;color:#fff}"
    "progressbar progress,levelbar block.filled{background:@accent;border-radius:0}"
    "menu,.menu,popover,popover.background{background:#2b2b2b;border:1px solid #7a7a7a;border-radius:0}"
    "menuitem{padding:4px 12px}menuitem:hover{background:#414141}"
    "treeview:selected,row:selected,iconview:selected,.view:selected,selection{background:@accent;color:#fff}";

/* colores de acento tambien para las ventanas de GTK (selector de archivos, colores, lista de compartir pantalla) */
static void theme_load(void) {
  char *accent = sget("appearance", "accent", "#0078d4");
  char *css = g_strdup_printf("@define-color accent %s;@define-color theme_selected_bg_color %s;@define-color accent_bg_color %s;"
                              "@define-color selected_bg_color %s;%s", accent, accent, accent, accent, CSS);
  GtkCssProvider *pv = gtk_css_provider_new();
  gtk_css_provider_load_from_data(pv, css, -1, NULL);
  gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(pv), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_free(css); g_free(accent);
}

int main(int argc, char **argv) {
  if (argc > 2 && !strcmp(argv[1], "keys")) return keys_apply(argv[2]); /* lo llama apply, sin ventana */
  if (argc > 4 && !strcmp(argv[1], "dim")) return dim_image(argv[2], argv[3], atoi(argv[4]));
  g_set_prgname("labwc-settings");
  gtk_init(&argc, &argv);
  if (argc > 1 && !strcmp(argv[1], "share")) { /* lo llama el portal de captura de pantalla */
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
    kf = g_key_file_new();
    char *ini = g_build_filename(g_get_user_config_dir(), "labwc", "settings.ini", NULL);
    g_key_file_load_from_file(kf, ini, G_KEY_FILE_NONE, NULL);
    g_free(ini);
    theme_load();
    share_dialog();
    return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "wallpaper")) { /* solo el selector de fondo (menu del escritorio) */
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
    cfg = g_build_filename(g_get_user_config_dir(), "labwc", NULL);
    kf = g_key_file_new();
    char *ini = g_build_filename(cfg, "settings.ini", NULL);
    g_key_file_load_from_file(kf, ini, G_KEY_FILE_NONE, NULL);
    g_free(ini);
    theme_load();
    wallpaper_dialog();
    return 0;
  }
  cfg = g_build_filename(g_get_user_config_dir(), "labwc", NULL);
  ini_path = g_build_filename(cfg, "settings.ini", NULL);
  kf = g_key_file_new();
  g_key_file_load_from_file(kf, ini_path, G_KEY_FILE_KEEP_COMMENTS, NULL);
  g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);

  char *accent = sget("appearance", "accent", "#0078d4");
  theme_load();

  GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(win), "Settings");
  gtk_window_set_icon_name(GTK_WINDOW(win), "preferences-system");
  gtk_window_set_default_size(GTK_WINDOW(win), 860, 600);
  g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *stack = gtk_stack_new(), *side = gtk_stack_sidebar_new();
  gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
  gtk_stack_sidebar_set_stack(GTK_STACK_SIDEBAR(side), GTK_STACK(stack));
  gtk_widget_set_size_request(side, 200, -1);
  gtk_box_pack_start(GTK_BOX(h), side, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(h), stack, TRUE, TRUE, 0);
  gtk_container_add(GTK_CONTAINER(win), h);
  GtkStack *st = GTK_STACK(stack);

  /* Apariencia */
  GtkWidget *b = page(st, "Personalization", "Personalization");
  section(b, "Colors");
  GtkWidget *cb = gtk_color_button_new();
  GdkRGBA rgba;
  gdk_rgba_parse(&rgba, accent);
  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(cb), &rgba);
  g_signal_connect(cb, "color-set", G_CALLBACK(on_color), key("appearance", "accent", TRUE));
  row(b, "Accent color", "Start button, selected items and highlights", cb);
  section(b, "Background");
  button(b, "Wallpaper", "A picture or a solid color", "Change...", G_CALLBACK(wallpaper));
  button(b, "Lock screen", "Same picture as the desktop unless you pick another", "Change...", G_CALLBACK(lock_bg));
  GtkWidget *dm = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 80, 5);
  gtk_scale_set_value_pos(GTK_SCALE(dm), GTK_POS_LEFT);
  gtk_scale_set_digits(GTK_SCALE(dm), 0);
  gtk_widget_set_size_request(dm, 220, -1);
  gtk_range_set_value(GTK_RANGE(dm), iget("lock", "dim", 40));
  g_signal_connect(dm, "value-changed", G_CALLBACK(on_dim), NULL);
  row(b, "Lock screen dimming", "How much darker the picture looks when locked (%)", dm);
  section(b, "Desktop");
  sw(b, "Desktop icons", "The files in your Desktop folder", "desktop", "show_icons", TRUE, FALSE);
  sw(b, "Recycle Bin", "Shown on the desktop", "desktop", "show_recycle_bin", TRUE, FALSE);
  section(b, "Text and icons");
  spin(b, "Taskbar text size", "In pixels (default 13)", "appearance", "font_px", 13, 10, 20, FALSE);
  theme_combo(b, "Icons", "appearance", "icon_theme", "Papirus-Dark", FALSE);
  const char *ec = g_getenv("XCURSOR_THEME");
  theme_combo(b, "Mouse pointer", "appearance", "cursor_theme", ec ? ec : "default", TRUE);
  const char *es = g_getenv("XCURSOR_SIZE");
  combo(b, "Pointer size", NULL, "appearance", "cursor_size", es ? es : "24", TRUE, "24", "Normal (24)", "32", "Large (32)", "48", "Extra large (48)", NULL);
  g_free(accent);

  /* Barra */
  b = page(st, "Taskbar", "Taskbar");
  section(b, "Position");
  combo(b, "Taskbar location", NULL, "bar", "position", "bottom", TRUE, "bottom", "Bottom", "top", "Top", NULL);
  spin(b, "Height", "In pixels (default 40)", "bar", "height", 40, 28, 64, FALSE);
  section(b, "Start button");
  start_button(b);
  section(b, "Clock");
  sw(b, "24-hour clock", NULL, "bar", "clock_24h", FALSE, FALSE);
  sw(b, "Show the date", NULL, "bar", "show_date", TRUE, FALSE);
  section(b, "Buttons");
  sw(b, "Bluetooth", NULL, "bar", "show_bluetooth", TRUE, FALSE);
  sw(b, "Keyboard language", "Only when you use more than one", "bar", "show_layout", TRUE, FALSE);
  sw(b, "Power", NULL, "bar", "show_power", TRUE, FALSE);
  sw(b, "Show desktop", "The small button at the far end", "bar", "show_desktop_button", TRUE, FALSE);
  section(b, "System monitor");
  meter_row(b, "Memory (RAM)", "meter_ram", "meter_ram_text", "RAM");
  meter_row(b, "Processor (CPU)", "meter_cpu", "meter_cpu_text", "CPU");
  meter_row(b, "Network use", "meter_net", "meter_net_text", "NET");

  /* Teclado y raton */
  b = page(st, "Keyboard & mouse", "Keyboard & mouse");
  section(b, "Keyboard");
  const char *el = g_getenv("XKB_DEFAULT_LAYOUT"), *ev = g_getenv("XKB_DEFAULT_VARIANT");
  languages(b, el && *el ? el : "us", ev ? ev : "");
  combo(b, "Switch language with", NULL, "keyboard", "switch", "grp:win_space_toggle", TRUE, "grp:win_space_toggle", "Win + Space", "grp:alt_shift_toggle",
        "Alt + Shift", "grp:ctrl_shift_toggle", "Ctrl + Shift", "grp:caps_toggle", "Caps Lock", NULL);
  section(b, "Mouse");
  slider(b, "Pointer speed", NULL, "mouse", "speed", sget("touchpad", "speed", "0"), -1, 1, 0.1);
  sw(b, "Mouse acceleration", "Off is better for games: the pointer moves the same at any speed", "mouse", "acceleration", FALSE, TRUE);
  section(b, "Touchpad");
  sw(b, "Tap to click", NULL, "touchpad", "tap", TRUE, TRUE);
  sw(b, "Natural scrolling", "Content moves with your fingers", "touchpad", "natural_scroll", TRUE, TRUE);
  sw(b, "Turn off touchpad while typing", "Leave off to move and type at the same time (games)", "touchpad", "disable_while_typing", FALSE, TRUE);
  slider(b, "Pointer speed", NULL, "touchpad", "speed", g_strdup("0"), -1, 1, 0.1);
  slider(b, "Scrolling speed", "How far two fingers move the page", "touchpad", "scroll", g_strdup("1.0"), 0.2, 2, 0.1);

  /* Atajos */
  b = page(st, "Shortcuts", "Shortcuts");
  shortcuts_page(b);

  /* Menu Inicio y Alt+Tab */
  b = page(st, "Start menu", "Start menu");
  section(b, "Start menu");
  sw(b, "Most used apps first", "Apps you open more appear at the top", "start_menu", "most_used_first", TRUE, FALSE);
  spin(b, "Apps shown", "Rows visible before scrolling", "start_menu", "rows", 10, 5, 16, FALSE);
  spin(b, "Width", "App list, in pixels (default 320). Pinned tiles: drag the edge of the menu", "start_menu", "width", 320, 280, 900, FALSE);
  section(b, "Alt + Tab");
  combo(b, "Window switcher", NULL, "alttab", "style", "thumbnail", TRUE, "thumbnail", "Boxes with icon and name", "classic", "List", NULL);
  combo(b, "Show on", NULL, "alttab", "output", "focused", TRUE, "focused", "Current screen", "all", "All screens", NULL);

  b = page(st, "Power", "Power");
  section(b, "When I'm away");
  sw(b, "Dim the screen before", "Lowers the brightness 30 seconds before locking or sleeping", "power", "dim_before_lock", TRUE, FALSE);
  combo(b, "Lock the screen after", "Videos playing keep it awake", "power", "lock_minutes", "10", FALSE, "0", "Never", "5", "5 minutes", "10", "10 minutes",
        "15", "15 minutes", "30", "30 minutes", "60", "1 hour", NULL);
  combo(b, "Sleep after", NULL, "power", "suspend_minutes", "30", FALSE, "0", "Never", "15", "15 minutes", "30", "30 minutes", "60", "1 hour", "120",
        "2 hours", NULL);
  power_page(b);

  /* Pantallas */
  b = page(st, "Display", "Display");
  display_page(b);

  /* Notificaciones */
  b = page(st, "Notifications", "Notifications");
  GtkWidget *dnd = gtk_switch_new();
  char *df = dnd_path();
  gtk_switch_set_active(GTK_SWITCH(dnd), g_file_test(df, G_FILE_TEST_EXISTS));
  g_free(df);
  g_signal_connect(dnd, "notify::active", G_CALLBACK(on_dnd), NULL);
  row(b, "Do not disturb", "Notifications go straight to the list", dnd);
  spin(b, "Show notifications for", "Seconds", "notifications", "timeout", 6, 2, 30, FALSE);
  combo(b, "Position", NULL, "notifications", "position", "bottom-right", FALSE, "bottom-right", "Bottom right", "top-right", "Top right", NULL);

  /* Portapapeles */
  b = page(st, "Clipboard", "Clipboard");
  sw(b, "Keep history after restarting", "Text and pictures stay in Win + V", "clipboard", "keep_after_restart", TRUE, FALSE);
  spin(b, "Items to remember", NULL, "clipboard", "max_items", 25, 5, 200, FALSE);
  sw(b, "Paste automatically", "Choosing an item in Win + V pastes it right away", "clipboard", "auto_paste", TRUE, FALSE);
  spin(b, "Items shown in Win + V", "Rows visible before scrolling", "clipboard", "rows", 8, 4, 14, FALSE);
  button(b, "Clear history", "Pinned items are kept", "Clear", G_CALLBACK(clear_clip));

  /* Apps */
  b = page(st, "Default apps", "Default apps");
  apps_page(b);

  /* Acerca de */
  b = page(st, "About", "About");
  char *mt = memory_text();
  GtkWidget *ml = gtk_label_new(mt);
  g_free(mt);
  gtk_label_set_xalign(GTK_LABEL(ml), 0);
  row(b, "Memory", NULL, ml);
  /* version y actualizar (labwc-ligero update en una terminal) */
  char *vf = g_build_filename(g_get_user_config_dir(), "labwc", "VERSION", NULL), *vt = NULL;
  if (g_file_get_contents(vf, &vt, NULL, NULL)) g_strstrip(vt);
  g_free(vf);
  button(b, "Version", vt && *vt ? vt : "Unknown", "Check for updates", G_CALLBACK(update_now));
  g_free(vt);
  GtkWidget *rb = gtk_button_new_with_label("Restore defaults");
  g_signal_connect(rb, "clicked", G_CALLBACK(reset), win);
  row(b, "Restore defaults", "Puts every setting back as it came", rb);

  gtk_widget_show_all(win);
  if (argc > 1) gtk_stack_set_visible_child_name(st, argv[1]); /* labwc-settings Display */
  gtk_main();
  if (save_id) { g_source_remove(save_id); do_save(NULL); } /* guardar lo pendiente al cerrar */
  return 0;
}
