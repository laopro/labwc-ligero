/* labwc-shell: barra, lista de ventanas, bandeja, notificaciones, fondo, automontaje,
 * bloqueo por inactividad y portapapeles en un solo proceso sin GTK.
 * Dibuja con pixman + fcft (lo mismo que foot y fuzzel) y usa sd-bus/sd-event de systemd. */
#pragma once
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include <pixman.h>
#include <fcft/fcft.h>
#include <wayland-client.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>
#include "wlr-layer-shell.h"
#include "xdg-shell.h"
#include "wlr-foreign-toplevel.h"
#include "viewporter.h"
#include "ext-idle-notify.h"
#include "ext-data-control.h"
#include "cursor-shape.h"

#define BAR_H S.bar_h
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, a, b) MIN(MAX(v, a), b)

/* colores (ARGB) iguales a los del estilo anterior */
/* colores de Windows 10 en modo oscuro */
#define C_BAR 0xff101010
#define C_BG 0xff1f1f1f
#define C_FG 0xfff2f2f2
#define C_DIM 0xff8a8a8a
#define C_ACCENT S.accent
#define C_ACCENT_HI S.accent_hi
#define C_BTN 0xff2b2b2b
#define C_BTN_LINE 0xff5a5a5a
#define C_HOVER 0xff2f2f2f
#define C_ACTIVE 0xff3a3a3a
#define C_MENU 0xff2b2b2b
#define C_MENU_HOT 0xff414141
#define C_BORDER 0xff454545
#define C_RED 0xffe81123
#define C_WHITE 0xffffffff

/* ~/.config/labwc/settings.ini (lo escribe labwc-settings) */
struct Settings {
  uint32_t accent, accent_hi;
  int bar_h, font_px;
  bool bar_top, clock24, show_date, show_bt, show_layout, show_power, show_desk;
  int lock_min, suspend_min;
  bool dim_idle; /* oscurecer la pantalla 30 s antes de bloquear/suspender */
  int bat_low, bat_crit, hib_after; /* % y minutos; 0 = no */
  char bat_action[16];             /* suspend, hibernate, poweroff, none */
  int notif_timeout; /* segundos */
  bool notif_top;
  int clip_max;
  bool clip_keep, clip_paste;
  int clip_rows;
  int menu_rows, menu_width;
  bool menu_frequent;
  char icon_theme[64];
  char start_text[64], start_icon[256]; /* boton de Inicio */
  bool meter[3];          /* barritas de RAM, CPU y red junto al Wi-Fi (apagadas de fabrica) */
  char meter_text[3][32]; /* su texto al lado */
  bool desk_icons, desk_trash;          /* iconos del escritorio y Papelera */
};
extern struct Settings S;
void settings_load(void);

typedef struct Output Output;
typedef struct Surf Surf;

typedef struct Buf {
  struct wl_buffer *b;
  void *data;
  size_t size;
  int w, h;
  bool busy;
  pixman_image_t *img;
} Buf;

/* pintar recibe coordenadas logicas; las funciones de dibujo multiplican por la escala */
typedef struct Ctx {
  pixman_image_t *img;
  int s;
} Ctx;

struct Surf {
  struct wl_list link;
  struct wl_surface *s;
  struct zwlr_layer_surface_v1 *ls;
  struct xdg_surface *xs;
  struct xdg_popup *xp;
  int w, h, scale;
  bool configured, dirty, opaque;
  Buf buf[2];
  Output *out;
  void *data;
  void (*paint)(Surf *, Ctx *);
  void (*press)(Surf *, int x, int y, uint32_t button, uint32_t serial);
  void (*release)(Surf *, int x, int y, uint32_t button);
  void (*motion)(Surf *, int x, int y);
  void (*leave)(Surf *);
  void (*scroll)(Surf *, int x, int y, int dir);
  void (*closed)(Surf *); /* el compositor la cerro (popup_done) */
  void (*on_configure)(Surf *); /* superficies que se dibujan por su cuenta (fondo) */
  void (*on_resize)(Surf *);    /* aviso al saber el tamano; se sigue pintando con paint */
  int cursor;                   /* forma del puntero (0 = normal) */
  uint32_t *tiles;              /* huella de cada cuadro de 64 px del ultimo dibujo: solo se manda lo que cambio */
  int ntx, nty;
  bool force;                   /* el compositor pidio un dibujo (configure): mandarlo entero */
};

struct Output {
  struct wl_list link;
  struct wl_output *wl;
  uint32_t name;
  int scale;
  char conn[32]; /* nombre del conector: eDP-1, HDMI-A-1... */
  bool applied;
  Surf bar, wall;
  bool bar_up;
};

struct G {
  struct wl_display *dpy;
  struct wl_registry *reg;
  struct wl_compositor *comp;
  struct wl_shm *shm;
  bool rgb565; /* el compositor acepta buffers de 16 bits (fondo a la mitad de memoria) */
  struct zwlr_layer_shell_v1 *layer;
  struct xdg_wm_base *wm;
  struct wp_viewporter *vp;
  struct zwlr_foreign_toplevel_manager_v1 *ftm;
  struct wl_seat *seat;
  struct wl_data_device_manager *ddm;
  struct wl_pointer *pointer;
  struct wp_cursor_shape_manager_v1 *cursor;
  struct wp_cursor_shape_device_v1 *cursor_dev;
  struct ext_idle_notifier_v1 *idle;
  struct ext_data_control_manager_v1 *dctl;
  struct wl_list outputs; /* Output */
  struct wl_list surfs;   /* Surf con contenido */
  sd_event *ev;
  sd_bus *user, *sys;
  char *rt, *cfg, *home;
  Surf *focus; /* superficie bajo el puntero */
  int px, py;
  uint32_t serial;
};
extern struct G G;

/* main.c */
void surf_init(Surf *f);
void surf_layer(Surf *f, Output *o, uint32_t layer, uint32_t anchor, int w, int h, int zone, const char *ns);
void surf_popup(Surf *f, Surf *parent, int ax, int ay, int aw, int ah, int w, int h, bool up);
bool surf_popup_resize(Surf *f, int ax, int ay, int aw, int ah, int w, int h, bool up);
void open_settings(const char *page); /* bar.c */
int pane_kind(void);                  /* panel abierto (0 = ninguno) */
void surf_subpopup(Surf *f, Surf *parent, int ax, int ay, int aw, int ah, int w, int h);
void surf_resize(Surf *f, int w, int h);
void surf_destroy(Surf *f);
void surf_dirty(Surf *f);
void surf_cursor(Surf *f, int shape); /* forma del puntero (0 = normal) */
void bar_dirty_all(void);
pid_t spawn(const char *const argv[], int in_fd);
pid_t spawn_sh(const char *cmd);
pid_t spawn_out(const char *const argv[], int out_fd);
void wait_child(pid_t pid, void (*fn)(int status, void *data), void *data);
typedef void (*CaptureFn)(const char *out, int status, void *data);
void capture(const char *const argv[], CaptureFn fn, void *data);
bool proc_running(const char *comm);
char *read_file(const char *path, size_t *len);
char *path_join(const char *a, const char *b);
void panel(const char *what);
sd_event_source *timer_after(uint64_t ms, sd_event_time_handler_t fn, void *data);

/* draw.c */
void draw_init(void);
void fill(Ctx *c, int x, int y, int w, int h, uint32_t argb);
void fill_round(Ctx *c, int x, int y, int w, int h, int r, uint32_t argb);
typedef enum { F_NORMAL, F_BOLD } FontKind; /* la negrita se simula: una fuente menos en memoria */
void fonts_reset(void);
void icons_reset(void);
int text_width(Ctx *c, FontKind k, const char *s);
int text_draw(Ctx *c, FontKind k, int x, int y, int h, int maxw, uint32_t argb, const char *s);
int font_line(Ctx *c, FontKind k);
int text_wrap(Ctx *c, FontKind k, const char *s, int maxw, char **lines, int max);
pixman_image_t *icon_get(const char *name, int px, const char *theme_path);
pixman_image_t *icon_from_argb(int w, int h, const uint8_t *data, bool big_endian_argb, int px);
pixman_image_t *icon_load_file(const char *path, int px);
void icon_draw(Ctx *c, pixman_image_t *img, int x, int y, int size);
bool image_cover(const char *path, pixman_image_t *dst);
char *desktop_lookup(const char *app_id, const char *key);

/* bar.c */
void bar_create(Output *o);
void bar_destroy(Output *o);
void bar_tick(void);
bool bar_needs_seconds(void);
void bar_layout_changed(void);
void tick_now(void);
void bar_set_volume(int pct, int muted);
void bar_refresh_volume(void);
void bar_refresh_net(void);
void bar_refresh_battery(void);
void bar_flag_changed(void);
void bars_rebuild(void);
void tasks_init(void);
bool any_menu_open(void);
typedef struct MItem {
  char *label;
  int id;
  bool enabled, sep, toggle, checked, header;
  int indent;
  bool submenu; /* abre a un lado los que le siguen con mas sangria (como "New ›" en Windows) */
} MItem;
typedef void (*MenuFn)(int id, void *data);
void menu_show(Surf *bar, int ax, int aw, MItem *items, int n, MenuFn fn, void *data, void (*free_data)(void *));
void menu_close(void);
void menu_show_at(Surf *parent, int x, int y, MItem *items, int n, MenuFn fn, void *data, void (*free_data)(void *));
void bar_set_layer(void);
void bar_dnd_motion(Surf *bar, int x, int y); /* arrastre de archivos sobre la barra */
void bar_dnd_end(void);
void bar_key(const char *what);
void bar_meters_changed(void);
bool taskbar_pinned(const char *desktop_id); /* "firefox.desktop" */
void taskbar_pin(const char *desktop_id, bool on);
bool menu_is_open(void);
void menu_key(uint32_t sym); /* flechas, Enter y Esc en los menus emergentes */ /* "task N" / "pane ..." */

/* pane.c: paneles dentro de la barra (sin GTK) */
enum { PANE_BAT = 1, PANE_NET, PANE_BT, PANE_VOL, PANE_NOTIF, PANE_CAL };
void pane_tick(void); /* el reloj cambio de minuto */
void pane_key(uint32_t sym, const char *utf8);
void kb_acquire(void);
void kb_release(void);
bool kb_ctrl(void);
bool kb_shift(void);
/* launcher.c: menu Inicio, menu de energia y Win+V (reemplaza a fuzzel) */
void shell_command(const char *what);
bool launcher_open(void);
void launcher_close(void);
void launcher_key(uint32_t sym, const char *utf8);
void launcher_focus_lost(struct wl_surface *s);
char *run_out(const char *const argv[]);
char *run_out_len(const char *const argv[], size_t *len);
pixman_image_t *icon_from_memory(const uint8_t *buf, size_t len, int px);
/* notify.c: historial para el panel */
typedef struct { uint32_t id; const char *app, *summary, *body, *icon, *entry; } NoteView;
int notify_history(NoteView *out, int max);
int notify_unread(void);
int notify_count(void);
void notify_seen(void);
void bt_audio_use(const char *addr, CaptureFn done);
void bt_ensure(const char *path); /* dispositivo Bluetooth: confianza + audio funcionando */ /* audifono Bluetooth como salida */
void pane_toggle(int kind, Surf *bar, int ax, int aw);
void pane_close(void);
bool pane_open(void);

/* tray.c */
void tray_init(void);
int tray_count(void);
int tray_width(void);
void tray_paint(Ctx *c, int x, int h);
void tray_press(Surf *bar, int x, int idx, uint32_t button);
void tray_scroll(int idx, int dir);

/* notify.c */
void notify_init(void);
void notify_local(const char *icon, const char *summary, const char *body);
void notify_settings_changed(void);
void notify_screens_changed(void);

/* mount.c */
void mount_init(void);
int mount_count(void);
void mount_menu(Surf *bar, int ax, int aw);

/* screens.c */
void screens_init(void);
void screens_changed(void);

/* snip.c: recortador de pantalla */
void snip_start(bool wait);
void snip_close(void);
bool snip_open(void);
void snip_key(uint32_t sym);

/* misc.c: energia */
void power_do(const char *what); /* suspend, hibernate, poweroff */
bool can_hibernate(void);
void notify_urgent(const char *icon, const char *summary, const char *body);

/* misc.c */
void wall_create(Output *o);
void wall_reload(void);
void idle_init(void);
void clip_init(void);
void idle_reload(void);

/* desk.c: iconos del escritorio */
void desk_init(void);
void desk_screen(void);
void desk_reload(void);
void desk_redraw(void);
void desk_output_gone(Output *o);
void desk_command(const char *what);
void desk_kfocus(struct wl_surface *s, bool in);
bool desk_wants_kb(void);
bool desk_key(uint32_t sym, const char *utf8);
