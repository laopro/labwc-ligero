#pragma once
/* Ajustes compartidos (~/.config/labwc/settings.ini) que escribe labwc-settings. */
#include <glib.h>
static inline GKeyFile *settings_load(void) {
  GKeyFile *k = g_key_file_new();
  char *p = g_build_filename(g_get_user_config_dir(), "labwc", "settings.ini", NULL);
  g_key_file_load_from_file(k, p, G_KEY_FILE_KEEP_COMMENTS, NULL);
  g_free(p);
  return k;
}
static inline char *setting_str(GKeyFile *k, const char *g, const char *key, const char *def) {
  char *v = g_key_file_get_string(k, g, key, NULL);
  if (v && *v) return v;
  g_free(v); return g_strdup(def);
}
static inline int setting_int(GKeyFile *k, const char *g, const char *key, int def) {
  GError *e = NULL; int v = g_key_file_get_integer(k, g, key, &e);
  if (e) { g_error_free(e); return def; }
  return v;
}
