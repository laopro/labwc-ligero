/* Ajustes de ~/.config/labwc/settings.ini: se leen al iniciar y cada vez que labwc-settings los guarda */
#include "shell.h"

struct Settings S;

static char *ini;
static const char *get(const char *section, const char *key) {
  static char val[256];
  const char *p = ini;
  bool in = false;
  size_t sl = strlen(section), kl = strlen(key);
  while (p && *p) {
    const char *e = p + strcspn(p, "\n");
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '[') in = !strncmp(p + 1, section, sl) && p[1 + sl] == ']';
    else if (in && !strncmp(p, key, kl) && (p[kl] == '=' || p[kl] == ' ')) {
      const char *q = strchr(p, '=');
      if (q && q < e) {
        q++;
        while (*q == ' ') q++;
        size_t n = MIN((size_t)(e - q), sizeof val - 1);
        memcpy(val, q, n);
        while (n && (val[n - 1] == ' ' || val[n - 1] == '\r')) n--;
        val[n] = 0;
        return val;
      }
    }
    p = *e ? e + 1 : e;
  }
  return NULL;
}
static int num(const char *s, const char *k, int def, int lo, int hi) {
  const char *v = get(s, k);
  return v && *v ? CLAMP(atoi(v), lo, hi) : def;
}
static bool flag(const char *s, const char *k, bool def) {
  const char *v = get(s, k);
  return v && *v ? !strcmp(v, "true") || !strcmp(v, "yes") || !strcmp(v, "1") : def;
}
static uint32_t color(const char *s, const char *k, uint32_t def) {
  const char *v = get(s, k);
  unsigned c;
  return v && *v == '#' && strlen(v) >= 7 && sscanf(v + 1, "%6x", &c) == 1 ? 0xff000000u | c : def;
}
static uint32_t lighten(uint32_t c) {
  uint32_t r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
  r += (255 - r) / 9; g += (255 - g) / 9; b += (255 - b) / 9;
  return 0xff000000u | r << 16 | g << 8 | b;
}

void settings_load(void) {
  struct Settings old = S;
  char *p = path_join(G.cfg, "settings.ini");
  free(ini);
  ini = read_file(p, NULL);
  free(p);
  S.accent = color("appearance", "accent", 0xff0078d4);
  S.accent_hi = lighten(S.accent);
  S.font_px = num("appearance", "font_px", 13, 10, 20);
  const char *pos = get("bar", "position");
  S.bar_top = pos && !strcmp(pos, "top");
  S.bar_h = num("bar", "height", 40, 28, 64);
  S.clock24 = flag("bar", "clock_24h", false);
  S.show_date = flag("bar", "show_date", true);
  S.show_bt = flag("bar", "show_bluetooth", true);
  S.show_layout = flag("bar", "show_layout", true);
  S.show_power = flag("bar", "show_power", true);
  S.show_desk = flag("bar", "show_desktop_button", true);
  const char *st = get("bar", "start_text"); /* vacio = sin texto; sin la clave = "Start" */
  snprintf(S.start_text, sizeof S.start_text, "%s", st ? st : "Start");
  static const char *const MK[] = {"ram", "cpu", "net"}, *const MD[] = {"RAM", "CPU", "NET"};
  for (int i = 0; i < 3; i++) {
    char k[32];
    snprintf(k, sizeof k, "meter_%s", MK[i]);
    S.meter[i] = flag("bar", k, false);
    snprintf(k, sizeof k, "meter_%s_text", MK[i]);
    const char *v = get("bar", k); /* vacio = solo la barrita */
    snprintf(S.meter_text[i], sizeof S.meter_text[i], "%s", v ? v : MD[i]);
  }
  S.desk_icons = flag("desktop", "show_icons", true);
  S.desk_trash = flag("desktop", "show_recycle_bin", true);
  st = get("bar", "start_icon");
  snprintf(S.start_icon, sizeof S.start_icon, "%s", st ? st : "");
  S.lock_min = num("power", "lock_minutes", 10, 0, 600);
  S.dim_idle = flag("power", "dim_before_lock", true);
  S.suspend_min = num("power", "suspend_minutes", 30, 0, 600);
  S.bat_low = num("battery", "low", 15, 0, 50);
  S.bat_crit = num("battery", "critical", 5, 0, 30);
  S.hib_after = num("power", "hibernate_after", 0, 0, 1440);
  const char *ba = get("battery", "critical_action");
  snprintf(S.bat_action, sizeof S.bat_action, "%s", ba ? ba : "suspend");
  S.notif_timeout = num("notifications", "timeout", 6, 1, 60);
  const char *np = get("notifications", "position");
  S.notif_top = np && !strcmp(np, "top-right");
  S.clip_max = num("clipboard", "max_items", 25, 5, 500);
  S.clip_keep = flag("clipboard", "keep_after_restart", true);
  S.clip_paste = flag("clipboard", "auto_paste", true);
  S.clip_rows = num("clipboard", "rows", 8, 4, 14);
  S.menu_rows = num("start_menu", "rows", 10, 5, 16);
  S.menu_width = num("start_menu", "width", 320, 280, 900); /* lista; los mosaicos anclados van aparte */
  S.menu_frequent = flag("start_menu", "most_used_first", true);
  const char *it = get("appearance", "icon_theme");
  snprintf(S.icon_theme, sizeof S.icon_theme, "%s", it ? it : "");
  free(ini);
  ini = NULL;
  if (!old.bar_h) return; /* primera lectura: todavia no hay nada creado */
  if (old.font_px != S.font_px) fonts_reset();
  if (strcmp(old.icon_theme, S.icon_theme)) icons_reset();
  if (old.bar_top != S.bar_top || old.bar_h != S.bar_h) { bars_rebuild(); desk_screen(); }
  if (old.desk_icons != S.desk_icons || old.desk_trash != S.desk_trash) desk_reload();
  else if (old.font_px != S.font_px || old.accent != S.accent || strcmp(old.icon_theme, S.icon_theme)) desk_redraw();
  if (old.lock_min != S.lock_min || old.suspend_min != S.suspend_min || old.dim_idle != S.dim_idle) idle_reload();
  if (memcmp(old.meter, S.meter, sizeof S.meter)) bar_meters_changed();
  if (old.notif_top != S.notif_top || old.accent != S.accent || old.font_px != S.font_px) notify_settings_changed();
  bar_dirty_all();
}
