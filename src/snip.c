/* Recortador de pantalla (Win+Shift+S): congela la imagen de cada pantalla (grim) y deja arrastrar un
 * area o capturar la pantalla entera. Todo se libera al cerrar. shot.sh copia, guarda y avisa. */
#include "shell.h"
#include <unistd.h>
#include <zlib.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#define MAX_SHOTS 8
#define TB_W 440
#define TB_H 44
#define TB_Y 24
#define B_FULL_X 232
#define B_FULL_W 130
#define B_X_X 370
#define B_X_W 62

typedef struct {
  Surf surf;
  Output *o;
  char conn[32], path[256];
  uint32_t *px; /* imagen congelada, en pixeles reales */
  int w, h;
  pixman_image_t *img;
} Shot;

static struct {
  bool open, grabbing, drag, close_menus; /* close_menus: cerrar menus cuando la imagen congelada ya se ve */
  Shot s[MAX_SHOTS];
  int n, pending, gen;
  Shot *at; /* donde se arrastra */
  int x0, y0, x1, y1;
} P;

bool snip_open(void) { return P.open; }

void snip_close(void) {
  if (!P.open && !P.grabbing) return;
  bool was = P.open;
  P.gen++;
  for (int i = 0; i < P.n; i++) {
    Shot *s = &P.s[i];
    if (was) surf_destroy(&s->surf);
    if (s->img) pixman_image_unref(s->img);
    free(s->px);
    unlink(s->path);
  }
  memset(P.s, 0, sizeof P.s);
  P.n = P.pending = 0;
  P.open = P.grabbing = P.drag = false;
  P.at = NULL;
  if (was) kb_release();
  malloc_trim(0); /* lo que se abrio y se cerro vuelve al sistema */
}

/* ---------- PNG minimo (zlib) ---------- */
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n) {
  uint8_t b[4];
  put32(b, n); fwrite(b, 1, 4, f);
  fwrite(type, 1, 4, f);
  if (n) fwrite(d, 1, n, f);
  uint32_t c = crc32(crc32(0, NULL, 0), (const Bytef *)type, 4);
  if (n) c = crc32(c, d, n);
  put32(b, c); fwrite(b, 1, 4, f);
}
static bool png_write(const char *path, const Shot *s, int x, int y, int w, int h) {
  size_t line = (size_t)w * 3 + 1, raw_n = line * h;
  uint8_t *raw = malloc(raw_n);
  uLongf zn = compressBound(raw_n);
  uint8_t *z = malloc(zn);
  bool ok = raw && z;
  for (int j = 0; ok && j < h; j++) {
    uint8_t *d = raw + j * line, prev[3] = {0};
    *d++ = 1; /* filtro "sub": comprime bien las capturas */
    const uint32_t *p = s->px + (size_t)(y + j) * s->w + x;
    for (int i = 0; i < w; i++) {
      uint8_t c[3] = {p[i] >> 16, p[i] >> 8, p[i]};
      for (int k = 0; k < 3; k++) { *d++ = c[k] - prev[k]; prev[k] = c[k]; }
    }
  }
  ok = ok && compress2(z, &zn, raw, raw_n, 4) == Z_OK;
  FILE *f = ok ? fopen(path, "we") : NULL;
  if (f) {
    uint8_t ih[13] = {0};
    put32(ih, w); put32(ih + 4, h);
    ih[8] = 8; ih[9] = 2; /* 8 bits, RGB */
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    chunk(f, "IHDR", ih, 13);
    chunk(f, "IDAT", z, zn);
    chunk(f, "IEND", NULL, 0);
    ok = !ferror(f);
    ok = !fclose(f) && ok;
  } else ok = false;
  free(raw); free(z);
  return ok;
}
static void save(const Shot *s, int x, int y, int w, int h) {
  char *png = path_join(G.rt, "labwc-snip.png"), *sh = path_join(G.cfg, "shot.sh");
  bool ok = png_write(png, s, x, y, w, h);
  snip_close();
  if (ok) { const char *v[] = {sh, "done", png, NULL}; spawn(v, -1); }
  else notify_local("dialog-error", "Screenshot failed", "Could not write the image");
  free(png); free(sh);
}

/* ---------- dibujo ---------- */
static void dirty_all(void) { for (int i = 0; i < P.n; i++) surf_dirty(&P.s[i].surf); }
static void sel_rect(int *x, int *y, int *w, int *h) {
  *x = MIN(P.x0, P.x1); *y = MIN(P.y0, P.y1);
  *w = abs(P.x1 - P.x0); *h = abs(P.y1 - P.y0);
}
static void label(Ctx *c, int x, int y, int w, int h, uint32_t bg, const char *t) {
  fill_round(c, x, y, w, h, 6, bg);
  int tw = text_width(c, F_NORMAL, t);
  text_draw(c, F_NORMAL, x + (w - tw) / 2, y, h, w, C_WHITE, t);
}
static int close_menus(sd_event_source *s, uint64_t t, void *u) {
  sd_event_source_unref(s);
  if ((int)(intptr_t)u != P.gen || !P.open) return 0;
  pane_close();
  launcher_close();
  menu_close();
  return 0;
}
static void paint(Surf *f, Ctx *c) {
  if (P.close_menus && f->data == &P.s[0]) { P.close_menus = false; timer_after(60, close_menus, (void *)(intptr_t)P.gen); } /* un cuadro despues */
  Shot *s = f->data;
  int W = f->w * f->scale, H = f->h * f->scale;
  if (s->img) pixman_image_composite32(PIXMAN_OP_SRC, s->img, NULL, c->img, 0, 0, 0, 0, 0, 0, W, H);
  const uint32_t dim = 0x73000000;
  if (P.drag && P.at == s) {
    int x, y, w, h;
    sel_rect(&x, &y, &w, &h);
    fill(c, 0, 0, f->w, y, dim);
    fill(c, 0, y + h, f->w, f->h - y - h, dim);
    fill(c, 0, y, x, h, dim);
    fill(c, x + w, y, f->w - x - w, h, dim);
    fill(c, x - 2, y - 2, w + 4, 2, C_ACCENT); fill(c, x - 2, y + h, w + 4, 2, C_ACCENT);
    fill(c, x - 2, y, 2, h, C_ACCENT); fill(c, x + w, y, 2, h, C_ACCENT);
    char t[32];
    snprintf(t, sizeof t, "%d × %d", w * s->w / f->w, h * s->h / f->h);
    int ly = y + h + 8 + 26 <= f->h ? y + h + 8 : MAX(0, y - 34);
    label(c, CLAMP(x + w - 110, 0, f->w - 110), ly, 110, 26, C_MENU, t);
    return;
  }
  fill(c, 0, 0, f->w, f->h, dim);
  if (P.drag) return;
  int tx = (f->w - TB_W) / 2;
  fill_round(c, tx, TB_Y, TB_W, TB_H, 10, C_MENU);
  text_draw(c, F_NORMAL, tx + 16, TB_Y, TB_H, B_FULL_X - 24, C_FG, "Drag to select an area");
  label(c, tx + B_FULL_X, TB_Y + 6, B_FULL_W, TB_H - 12, C_ACCENT, "Full screen");
  label(c, tx + B_X_X, TB_Y + 6, B_X_W, TB_H - 12, C_BTN, "Esc");
}
static void image_fit(Shot *s) { /* la imagen en pixeles reales -> el buffer de la superficie */
  int W = s->surf.w * s->surf.scale, H = s->surf.h * s->surf.scale;
  if (!s->img || !W || !H) return;
  pixman_transform_t t;
  pixman_transform_init_scale(&t, pixman_double_to_fixed((double)s->w / W), pixman_double_to_fixed((double)s->h / H));
  pixman_image_set_transform(s->img, &t);
  pixman_image_set_filter(s->img, W == s->w ? PIXMAN_FILTER_NEAREST : PIXMAN_FILTER_BILINEAR, NULL, 0);
}

/* ---------- raton y teclado ---------- */
static void press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  Shot *s = f->data;
  if (button != 0x110) { snip_close(); return; }
  int tx = (f->w - TB_W) / 2;
  if (x >= tx && x < tx + TB_W && y >= TB_Y && y < TB_Y + TB_H) {
    if (x >= tx + B_X_X) snip_close();
    else if (x >= tx + B_FULL_X) save(s, 0, 0, s->w, s->h);
    return;
  }
  P.drag = true; P.at = s;
  P.x0 = P.x1 = x; P.y0 = P.y1 = y;
  dirty_all();
}
static void motion(Surf *f, int x, int y) {
  if (!P.drag || P.at != f->data) return;
  P.x1 = CLAMP(x, 0, f->w); P.y1 = CLAMP(y, 0, f->h);
  surf_dirty(f);
}
static void release(Surf *f, int x, int y, uint32_t button) {
  if (!P.drag || P.at != f->data || button != 0x110) return;
  motion(f, x, y);
  Shot *s = P.at;
  int rx, ry, w, h;
  sel_rect(&rx, &ry, &w, &h);
  if (w < 3 || h < 3) { P.drag = false; dirty_all(); return; } /* un clic sin arrastrar no captura */
  int ix = rx * s->w / f->w, iy = ry * s->h / f->h;
  int iw = MIN(s->w - ix, (w * s->w + f->w - 1) / f->w), ih = MIN(s->h - iy, (h * s->h + f->h - 1) / f->h);
  save(s, ix, iy, iw, ih);
}
void snip_key(uint32_t sym) {
  if (sym == XKB_KEY_Escape) snip_close();
  else if (sym == XKB_KEY_Return && P.at) save(P.at, 0, 0, P.at->w, P.at->h);
  else if (sym == XKB_KEY_Return && P.n) save(&P.s[0], 0, 0, P.s[0].w, P.s[0].h);
}

/* ---------- abrir ---------- */
static bool ppm_load(Shot *s) {
  FILE *f = fopen(s->path, "re");
  if (!f) return false;
  int w = 0, h = 0, max = 0;
  bool ok = fscanf(f, "P6 %d %d %d", &w, &h, &max) == 3 && fgetc(f) != EOF && w > 0 && h > 0 && w <= 16384 && h <= 16384 && max == 255;
  uint8_t *line = ok ? malloc((size_t)w * 3) : NULL;
  s->px = ok ? malloc((size_t)w * h * 4) : NULL;
  ok = ok && line && s->px;
  for (int j = 0; ok && j < h; j++) {
    ok = fread(line, 3, w, f) == (size_t)w;
    for (int i = 0; ok && i < w; i++) s->px[(size_t)j * w + i] = 0xff000000u | line[3 * i] << 16 | line[3 * i + 1] << 8 | line[3 * i + 2];
  }
  free(line);
  fclose(f);
  if (!ok) return false;
  s->w = w; s->h = h;
  s->img = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, h, s->px, w * 4);
  return s->img != NULL;
}
static void configured(Surf *f) { image_fit(f->data); surf_dirty(f); }
static void closed(Surf *f) { snip_close(); }
static void show(void) {
  /* la foto ya se tomo con los menus/paneles abiertos (como Win+Shift+S); se cierran cuando la imagen
   * congelada ya tapa la pantalla, asi no se ve que se cierran y vuelven a aparecer */
  P.close_menus = true;
  int ok = 0;
  for (int i = 0; i < P.n; i++) ok += ppm_load(&P.s[i]);
  for (int i = 0; i < P.n; i++) unlink(P.s[i].path);
  if (!ok) { snip_close(); notify_local("dialog-error", "Screenshot failed", "Could not capture the screen (grim)"); return; }
  P.grabbing = false;
  P.open = true;
  for (int i = 0; i < P.n; i++) {
    Shot *s = &P.s[i];
    surf_init(&s->surf);
    s->surf.data = s;
    s->surf.cursor = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR;
    s->surf.paint = paint;
    s->surf.press = press;
    s->surf.motion = motion;
    s->surf.release = release;
    s->surf.closed = closed;
    s->surf.on_resize = configured;
    surf_layer(&s->surf, s->o, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, 15 /* los cuatro bordes */, 0, 0, -1, "labwc-snip");
    zwlr_layer_surface_v1_set_keyboard_interactivity(s->surf.ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    wl_surface_commit(s->surf.s);
  }
  kb_acquire();
}
static void grabbed(int status, void *data) {
  if ((int)(intptr_t)data != P.gen || !P.grabbing) return;
  if (!--P.pending) show();
}
static int grab(sd_event_source *src, uint64_t t, void *u) {
  sd_event_source_unref(src);
  if ((int)(intptr_t)u != P.gen || !P.grabbing) return 0;
  for (int i = 0; i < P.n; i++) {
    const char *v[] = {"grim", "-t", "ppm", "-o", P.s[i].conn, P.s[i].path, NULL};
    pid_t pid = spawn(v, -1);
    if (pid > 0) { P.pending++; wait_child(pid, grabbed, u); }
  }
  if (!P.pending) show();
  return 0;
}
void snip_start(bool wait) {
  if (P.open || P.grabbing) { snip_close(); return; }
  Output *o;
  wl_list_for_each(o, &G.outputs, link) {
    if (P.n == MAX_SHOTS || !o->conn[0]) continue;
    Shot *s = &P.s[P.n++];
    s->o = o;
    snprintf(s->conn, sizeof s->conn, "%s", o->conn);
    snprintf(s->path, sizeof s->path, "%s/labwc-snip-%s.ppm", G.rt, o->conn);
  }
  if (!P.n) return;
  P.grabbing = true;
  /* si habia un menu abierto, dar un momento a que desaparezca antes de congelar */
  timer_after(wait ? 150 : 1, grab, (void *)(intptr_t)P.gen);
}
