/* Dibujo: rectangulos, texto (fcft), iconos del tema (SVG con nanosvg, PNG/JPG con stb_image) */
#include "shell.h"
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "vendor/nanosvg.h"
#include "vendor/nanosvgrast.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "vendor/stb_image.h"

/* ---------- colores y rectangulos ---------- */
static pixman_color_t color(uint32_t argb) {
  uint32_t a = argb >> 24, r = argb >> 16 & 255, g = argb >> 8 & 255, b = argb & 255;
  return (pixman_color_t){r * a / 255 * 257, g * a / 255 * 257, b * a / 255 * 257, a * 257};
}
static void rect_px(pixman_image_t *img, int x, int y, int w, int h, uint32_t argb) {
  /* pixman no recorta al borde de la imagen: dibujar fuera escribe en memoria ajena (se caia el recorte de pantalla) */
  int W = pixman_image_get_width(img), H = pixman_image_get_height(img);
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  w = MIN(w, W - x); h = MIN(h, H - y);
  if (w <= 0 || h <= 0) return;
  pixman_color_t c = color(argb);
  pixman_box32_t b = {x, y, x + w, y + h};
  pixman_image_fill_boxes((argb >> 24) == 255 ? PIXMAN_OP_SRC : PIXMAN_OP_OVER, img, &c, 1, &b);
}
void fill(Ctx *c, int x, int y, int w, int h, uint32_t argb) { rect_px(c->img, x * c->s, y * c->s, w * c->s, h * c->s, argb); }
void fill_round(Ctx *c, int x, int y, int w, int h, int r, uint32_t argb) {
  int s = c->s, X = x * s, Y = y * s, W = w * s, H = h * s, R = r * s;
  for (int i = 0; i < R; i++) {
    double dy = R - i - 0.5;
    int in = (int)lround(R - sqrt((double)R * R - dy * dy));
    rect_px(c->img, X + in, Y + i, W - 2 * in, 1, argb);
    rect_px(c->img, X + in, Y + H - 1 - i, W - 2 * in, 1, argb);
  }
  rect_px(c->img, X, Y + R, W, H - 2 * R, argb);
}

/* ---------- texto ---------- */
static struct fcft_font *fonts[4]; /* una sola fuente por escala */
void draw_init(void) { fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR); }
void fonts_reset(void) {
  for (int i = 0; i < 4; i++) if (fonts[i]) { fcft_destroy(fonts[i]); fonts[i] = NULL; }
}
static struct fcft_font *font(FontKind k, int s) {
  s = CLAMP(s, 1, 4);
  if (!fonts[s - 1]) {
    char name[96];
    snprintf(name, sizeof name, "Noto Sans:pixelsize=%d", (S.font_px ? S.font_px : 13) * s);
    const char *names[] = {name};
    fonts[s - 1] = fcft_from_name(1, names, NULL);
  }
  return fonts[s - 1];
}
static uint32_t utf8_next(const char **p) {
  const unsigned char *s = (const unsigned char *)*p;
  uint32_t c = *s++;
  int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
  if (n) c &= 0x3f >> n;
  for (; n && (*s & 0xc0) == 0x80; n--) c = c << 6 | (*s++ & 0x3f);
  *p = (const char *)s;
  return c;
}
static int width_px(struct fcft_font *f, const char *s, const char *end) {
  int w = 0;
  uint32_t prev = 0;
  while (*s && (!end || s < end)) {
    uint32_t cp = utf8_next(&s);
    if (cp == '\n' || cp == '\t') cp = ' ';
    const struct fcft_glyph *g = fcft_rasterize_char_utf32(f, cp, FCFT_SUBPIXEL_NONE);
    if (!g) continue;
    long kx = 0;
    if (prev && fcft_kerning(f, prev, cp, &kx, NULL)) w += kx;
    w += g->advance.x;
    prev = cp;
  }
  return w;
}
int text_width(Ctx *c, FontKind k, const char *s) {
  struct fcft_font *f = font(k, c->s);
  return f ? (width_px(f, s, NULL) + c->s - 1) / c->s + (k == F_BOLD) : 0;
}
int font_line(Ctx *c, FontKind k) {
  struct fcft_font *f = font(k, c->s);
  return f ? (f->height + c->s - 1) / c->s : 16;
}
static void glyphs(pixman_image_t *img, struct fcft_font *f, int x, int base, const char *s, const char *end, pixman_image_t *src) {
  uint32_t prev = 0;
  while (*s && (!end || s < end)) {
    uint32_t cp = utf8_next(&s);
    if (cp == '\n' || cp == '\t') cp = ' ';
    const struct fcft_glyph *g = fcft_rasterize_char_utf32(f, cp, FCFT_SUBPIXEL_NONE);
    if (!g) continue;
    long kx = 0;
    if (prev && fcft_kerning(f, prev, cp, &kx, NULL)) x += kx;
    if (g->is_color_glyph)
      pixman_image_composite32(PIXMAN_OP_OVER, g->pix, NULL, img, 0, 0, 0, 0, x + g->x, base - g->y, g->width, g->height);
    else
      pixman_image_composite32(PIXMAN_OP_OVER, src, g->pix, img, 0, 0, 0, 0, x + g->x, base - g->y, g->width, g->height);
    x += g->advance.x;
    prev = cp;
  }
}
/* texto centrado verticalmente en [y, y+h); se corta con "…" si pasa de maxw */
int text_draw(Ctx *c, FontKind k, int x, int y, int h, int maxw, uint32_t argb, const char *s) {
  struct fcft_font *f = font(k, c->s);
  if (!f || !s || !*s) return 0;
  int S = c->s, max = maxw * S, w = width_px(f, s, NULL);
  int base = y * S + (h * S - (f->ascent + f->descent)) / 2 + f->ascent;
  pixman_color_t col = color(argb);
  pixman_image_t *src = pixman_image_create_solid_fill(&col);
  const char *end = NULL;
  bool dots = false;
  if (maxw > 0 && w > max) {
    int ell = width_px(f, "…", NULL);
    const char *p = s, *last = s;
    while (*p) {
      const char *q = p;
      utf8_next(&q);
      if (width_px(f, s, q) + ell > max) break;
      last = q;
      p = q;
    }
    end = last;
    dots = true;
    w = width_px(f, s, end) + ell;
  }
  for (int b = 0; b <= (k == F_BOLD ? S : 0); b += S) { /* negrita: el mismo texto corrido 1 px */
    glyphs(c->img, f, x * S + b, base, s, end, src);
    if (dots) glyphs(c->img, f, x * S + b + width_px(f, s, end), base, "…", NULL, src);
  }
  pixman_image_unref(src);
  return (w + S - 1) / S;
}
/* reparte el texto en lineas de ancho maxw; la ultima se queda con el resto */
int text_wrap(Ctx *c, FontKind k, const char *s, int maxw, char **lines, int max) {
  struct fcft_font *f = font(k, c->s);
  int n = 0, M = maxw * c->s;
  while (f && *s && n < max) {
    if (n == max - 1) { lines[n++] = strndup(s, strcspn(s, "")); break; }
    size_t para = strcspn(s, "\n");
    const char *brk = NULL, *p = s;
    while (p < s + para) {
      const char *q = p;
      while (q < s + para && *q != ' ') q++;
      if (width_px(f, s, q) > M) break;
      brk = q;
      p = q < s + para ? q + 1 : q;
    }
    if (!brk) { /* palabra que no cabe: cortarla por caracteres */
      const char *q = s;
      while (q < s + para) {
        const char *r = q;
        utf8_next(&r);
        if (width_px(f, s, r) > M && q > s) break;
        q = r;
      }
      brk = q;
    }
    if (p >= s + para) brk = s + para;
    lines[n++] = strndup(s, brk - s);
    s = brk;
    while (*s == ' ') s++;
    if (*s == '\n') s++;
  }
  return n;
}

/* ---------- imagenes ---------- */
static pixman_image_t *scaled(pixman_image_t *src, int sw, int sh, int dw, int dh, pixman_format_code_t fmt) {
  pixman_image_t *dst = pixman_image_create_bits(fmt, dw, dh, NULL, 0);
  if (!dst) return NULL;
  double kx = (double)sw / dw, ky = (double)sh / dh;
  pixman_transform_t t;
  pixman_transform_init_scale(&t, pixman_double_to_fixed(kx), pixman_double_to_fixed(ky));
  pixman_image_set_transform(src, &t);
  if (kx > 1 || ky > 1) {
    int n;
    pixman_fixed_t *p = pixman_filter_create_separable_convolution(&n, pixman_double_to_fixed(kx), pixman_double_to_fixed(ky), PIXMAN_KERNEL_BOX,
                                                                   PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, 2, 2);
    pixman_image_set_filter(src, PIXMAN_FILTER_SEPARABLE_CONVOLUTION, p, n);
    free(p);
  } else pixman_image_set_filter(src, PIXMAN_FILTER_BILINEAR, NULL, 0);
  pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0, 0, 0, dw, dh);
  return dst;
}
/* RGBA (sin premultiplicar) -> pixman ARGB premultiplicado, escalado a px x px centrado */
static pixman_image_t *from_rgba(uint8_t *rgba, int w, int h, int px) {
  uint32_t *d = (uint32_t *)rgba;
  for (int i = 0; i < w * h; i++) {
    uint8_t *p = rgba + i * 4;
    uint32_t a = p[3];
    d[i] = a << 24 | (p[0] * a / 255) << 16 | (p[1] * a / 255) << 8 | (p[2] * a / 255);
  }
  pixman_image_t *src = pixman_image_create_bits(PIXMAN_a8r8g8b8, w, h, d, w * 4);
  int dw = px, dh = px;
  if (w > h) dh = MAX(1, px * h / w); else dw = MAX(1, px * w / h);
  pixman_image_t *tmp = (w == dw && h == dh) ? (pixman_image_ref(src), src) : scaled(src, w, h, dw, dh, PIXMAN_a8r8g8b8);
  pixman_image_unref(src);
  pixman_image_t *out = pixman_image_create_bits(PIXMAN_a8r8g8b8, px, px, NULL, 0);
  if (tmp) {
    pixman_image_set_transform(tmp, NULL);
    pixman_image_composite32(PIXMAN_OP_SRC, tmp, NULL, out, 0, 0, 0, 0, (px - dw) / 2, (px - dh) / 2, dw, dh);
    pixman_image_unref(tmp);
  }
  return out;
}
static pixman_image_t *load_svg(const char *path, int px) {
  NSVGimage *img = nsvgParseFromFile(path, "px", 96.0f);
  if (!img) return NULL;
  pixman_image_t *out = NULL;
  if (img->width > 0 && img->height > 0) {
    float k = px / MAX(img->width, img->height);
    int w = MAX(1, (int)(img->width * k + .5f)), h = MAX(1, (int)(img->height * k + .5f));
    uint8_t *rgba = calloc((size_t)w * h, 4);
    NSVGrasterizer *r = nsvgCreateRasterizer();
    nsvgRasterize(r, img, 0, 0, k, rgba, w, h, w * 4);
    nsvgDeleteRasterizer(r);
    out = from_rgba(rgba, w, h, px);
    free(rgba);
  }
  nsvgDelete(img);
  return out;
}
pixman_image_t *icon_load_file(const char *path, int px) {
  size_t n = strlen(path);
  if (n > 4 && !strcasecmp(path + n - 4, ".svg")) return load_svg(path, px);
  int w, h, ch;
  uint8_t *rgba = stbi_load(path, &w, &h, &ch, 4);
  if (!rgba) return NULL;
  pixman_image_t *out = from_rgba(rgba, w, h, px);
  stbi_image_free(rgba);
  return out;
}
pixman_image_t *icon_from_argb(int w, int h, const uint8_t *data, bool be, int px) {
  if (w <= 0 || h <= 0) return NULL;
  uint8_t *rgba = malloc((size_t)w * h * 4);
  for (int i = 0; i < w * h; i++) {
    const uint8_t *s = data + i * 4;
    uint8_t *d = rgba + i * 4;
    if (be) { d[0] = s[1]; d[1] = s[2]; d[2] = s[3]; d[3] = s[0]; }
    else { d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3]; }
  }
  pixman_image_t *out = from_rgba(rgba, w, h, px);
  free(rgba);
  return out;
}
bool image_cover(const char *path, pixman_image_t *dst) {
  int w, h, ch, W = pixman_image_get_width(dst), H = pixman_image_get_height(dst);
  uint8_t *rgb = stbi_load(path, &w, &h, &ch, 4);
  if (!rgb) return false;
  uint32_t *d = (uint32_t *)rgb;
  for (int i = 0; i < w * h; i++) {
    uint8_t *p = rgb + i * 4;
    d[i] = 0xff000000u | p[0] << 16 | p[1] << 8 | p[2];
  }
  pixman_image_t *src = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, h, d, w * 4);
  double k = MAX((double)W / w, (double)H / h); /* cubrir la pantalla recortando */
  pixman_transform_t t;
  pixman_transform_init_scale(&t, pixman_double_to_fixed(1 / k), pixman_double_to_fixed(1 / k));
  pixman_image_set_transform(src, &t);
  if (k < 1) {
    int n;
    pixman_fixed_t *p = pixman_filter_create_separable_convolution(&n, pixman_double_to_fixed(1 / k), pixman_double_to_fixed(1 / k), PIXMAN_KERNEL_BOX,
                                                                   PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, 1, 1);
    pixman_image_set_filter(src, PIXMAN_FILTER_SEPARABLE_CONVOLUTION, p, n);
    free(p);
  } else pixman_image_set_filter(src, PIXMAN_FILTER_BILINEAR, NULL, 0);
  int ox = (int)((w * k - W) / 2), oy = (int)((h * k - H) / 2);
  pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, ox, oy, 0, 0, 0, 0, W, H);
  pixman_image_unref(src);
  stbi_image_free(rgb);
  return true;
}
void icon_draw(Ctx *c, pixman_image_t *img, int x, int y, int size) {
  if (!img) return;
  int S = c->s;
  pixman_image_composite32(PIXMAN_OP_OVER, img, NULL, c->img, 0, 0, 0, 0, x * S, y * S, size * S, size * S);
}

/* ---------- tema de iconos ---------- */
typedef struct { char *path; int size, min, max, scale, thr; char type; } IDir;
typedef struct Theme {
  char *name;
  char **bases;
  int nbases;
  IDir *dirs;
  int ndirs;
  char **inherits;
  int ninherits;
} Theme;
static char **icon_bases;
static int nicon_bases;
static Theme *themes[16];
static int nthemes;

static void add_base(const char *p) {
  struct stat st;
  if (stat(p, &st) || !S_ISDIR(st.st_mode)) return;
  icon_bases = realloc(icon_bases, sizeof(char *) * (nicon_bases + 1));
  icon_bases[nicon_bases++] = strdup(p);
}
static void init_bases(void) {
  if (icon_bases) return;
  char *p = path_join(G.home, ".icons");
  add_base(p); free(p);
  const char *dh = getenv("XDG_DATA_HOME");
  p = dh && *dh ? path_join(dh, "icons") : path_join(G.home, ".local/share/icons");
  add_base(p); free(p);
  const char *dd = getenv("XDG_DATA_DIRS");
  char *dirs = strdup(dd && *dd ? dd : "/usr/local/share:/usr/share"), *save, *t;
  for (t = strtok_r(dirs, ":", &save); t; t = strtok_r(NULL, ":", &save)) { p = path_join(t, "icons"); add_base(p); free(p); }
  free(dirs);
  add_base("/var/lib/flatpak/exports/share/icons");
}
static char *ini_get(const char *text, const char *section, const char *key) {
  const char *p = text;
  bool in = false;
  size_t kl = strlen(key);
  while (*p) {
    const char *e = p + strcspn(p, "\n");
    if (*p == '[') in = (size_t)(e - p) >= strlen(section) + 2 && !strncmp(p + 1, section, strlen(section)) && p[1 + strlen(section)] == ']';
    else if (in && !strncmp(p, key, kl)) {
      const char *q = p + kl;
      while (*q == ' ') q++;
      if (*q == '=') {
        q++;
        while (*q == ' ') q++;
        return strndup(q, e - q);
      }
    }
    p = *e ? e + 1 : e;
  }
  return NULL;
}
static Theme *theme_load(const char *name) {
  for (int i = 0; i < nthemes; i++) if (!strcmp(themes[i]->name, name)) return themes[i];
  if (nthemes >= 16) return NULL;
  init_bases();
  Theme *t = calloc(1, sizeof *t);
  t->name = strdup(name);
  char *index = NULL;
  for (int i = 0; i < nicon_bases; i++) {
    char *d = path_join(icon_bases[i], name);
    struct stat st;
    if (!stat(d, &st) && S_ISDIR(st.st_mode)) {
      t->bases = realloc(t->bases, sizeof(char *) * (t->nbases + 1));
      t->bases[t->nbases++] = d;
      if (!index) { char *ip = path_join(d, "index.theme"); index = read_file(ip, NULL); free(ip); }
    } else free(d);
  }
  if (index) {
    char *dl = ini_get(index, "Icon Theme", "Directories"), *sl = ini_get(index, "Icon Theme", "ScaledDirectories");
    char *all = NULL;
    if (asprintf(&all, "%s,%s", dl ? dl : "", sl ? sl : "") < 0) all = NULL;
    char *save, *tok;
    for (tok = all ? strtok_r(all, ",", &save) : NULL; tok; tok = strtok_r(NULL, ",", &save)) {
      if (!*tok) continue;
      char *v;
      IDir d = {strdup(tok), 0, 0, 0, 1, 2, 'T'};
      if ((v = ini_get(index, tok, "Size"))) { d.size = atoi(v); free(v); }
      if (!d.size) { free(d.path); continue; }
      d.min = d.max = d.size;
      if ((v = ini_get(index, tok, "Scale"))) { d.scale = atoi(v); free(v); }
      if ((v = ini_get(index, tok, "Type"))) { d.type = *v; free(v); }
      if ((v = ini_get(index, tok, "MinSize"))) { d.min = atoi(v); free(v); }
      if ((v = ini_get(index, tok, "MaxSize"))) { d.max = atoi(v); free(v); }
      if ((v = ini_get(index, tok, "Threshold"))) { d.thr = atoi(v); free(v); }
      t->dirs = realloc(t->dirs, sizeof(IDir) * (t->ndirs + 1));
      t->dirs[t->ndirs++] = d;
    }
    free(all); free(dl); free(sl);
    char *inh = ini_get(index, "Icon Theme", "Inherits");
    for (tok = inh ? strtok_r(inh, ",", &save) : NULL; tok; tok = strtok_r(NULL, ",", &save)) {
      t->inherits = realloc(t->inherits, sizeof(char *) * (t->ninherits + 1));
      t->inherits[t->ninherits++] = strdup(tok);
    }
    free(inh);
    free(index);
  }
  themes[nthemes++] = t;
  return t;
}
static int dir_dist(IDir *d, int size) {
  int s = size; /* tamano logico ya multiplicado; las carpetas @2x cuentan doble */
  int lo = d->min * d->scale, hi = d->max * d->scale, sz = d->size * d->scale;
  if (d->type == 'F') return abs(sz - s);
  if (d->type == 'S') return s < lo ? lo - s : s > hi ? s - hi : 0;
  return s < sz - d->thr ? sz - d->thr - s : s > sz + d->thr ? s - sz - d->thr : 0;
}
static char *exists(const char *base, const char *dir, const char *name) {
  static const char *EXT[] = {".svg", ".png"};
  char p[1024];
  for (int e = 0; e < 2; e++) {
    snprintf(p, sizeof p, "%s/%s/%s%s", base, dir, name, EXT[e]);
    if (!access(p, R_OK)) return strdup(p);
  }
  return NULL;
}
static int *dsort_d; /* para ordenar carpetas por cercania al tamano pedido */
static int cmp_dist(const void *a, const void *b) { return dsort_d[*(const int *)a] - dsort_d[*(const int *)b]; }
static char *theme_find(Theme *t, const char *name, int px, int depth) {
  if (!t || depth > 6) return NULL;
  char *best = NULL;
  /* carpetas de la mas cercana al tamano a la mas lejana: la primera que tenga el icono gana
   * (antes se miraban todas; con temas grandes eran cientos de accesos al disco por icono) */
  int *ord = malloc(MAX(1, t->ndirs) * sizeof *ord), *dist = malloc(MAX(1, t->ndirs) * sizeof *dist);
  for (int i = 0; i < t->ndirs; i++) { ord[i] = i; dist[i] = dir_dist(&t->dirs[i], px); }
  dsort_d = dist;
  qsort(ord, t->ndirs, sizeof *ord, cmp_dist);
  for (int k = 0; k < t->ndirs && !best; k++)
    for (int b = 0; b < t->nbases && !best; b++) best = exists(t->bases[b], t->dirs[ord[k]].path, name);
  free(ord); free(dist);
  if (best) return best;
  for (int i = 0; i < t->ninherits; i++)
    if ((best = theme_find(theme_load(t->inherits[i]), name, px, depth + 1))) return best;
  return NULL;
}
static char *name;
static char *user_theme(void) {
  if (name) return name;
  char *p = path_join(G.cfg, "settings.ini"), *s = read_file(p, NULL); /* el de labwc-settings primero */
  free(p);
  name = s ? ini_get(s, "appearance", "icon_theme") : NULL;
  free(s);
  if (!name) {
    p = path_join(G.home, ".config/gtk-3.0/settings.ini");
    s = read_file(p, NULL);
    free(p);
    name = s ? ini_get(s, "Settings", "gtk-icon-theme-name") : NULL;
    free(s);
  }
  if (!name) name = strdup("Papirus-Dark");
  return name;
}
static char *search_dir(const char *dir, const char *name, int depth) {
  char *f = exists(dir, ".", name);
  if (f || depth > 3) return f;
  DIR *d = opendir(dir);
  struct dirent *e;
  while (d && !f && (e = readdir(d))) {
    if (e->d_name[0] == '.' || e->d_type != DT_DIR) continue;
    char *sub = path_join(dir, e->d_name);
    f = search_dir(sub, name, depth + 1);
    free(sub);
  }
  if (d) closedir(d);
  return f;
}
static char *icon_path(const char *name, int px, const char *extra) {
  char *f = NULL;
  if (extra && *extra) f = search_dir(extra, name, 0);
  if (!f) f = theme_find(theme_load(user_theme()), name, px, 0);
  if (!f) f = theme_find(theme_load("hicolor"), name, px, 0);
  if (!f) f = theme_find(theme_load("Adwaita"), name, px, 0);
  if (!f) f = exists("/usr/share/pixmaps", ".", name);
  if (!f && strchr(name, '-') && !strstr(name, "-symbolic")) { /* "audio-volume-high-x" -> "audio-volume-high" */
    char *n = strdup(name);
    *strrchr(n, '-') = 0;
    f = icon_path(n, px, extra);
    free(n);
  }
  return f;
}
typedef struct ICache { struct ICache *next; char *key; pixman_image_t *img; } ICache;
static ICache *icache;
/* donde quedo cada icono (tema|nombre|tamano -> archivo) en ~/.cache: abrir el Inicio otra vez no busca nada.
 * Se lee al primer icono y se suelta con lo demas; no ocupa memoria con todo cerrado. */
static char *paths, *paths_file;
static bool paths_read;
static char *path_cached(const char *key) {
  if (!paths_read) {
    paths_read = true;
    const char *x = getenv("XDG_CACHE_HOME");
    char *base = x && *x ? strdup(x) : path_join(G.home, ".cache"), *dir = path_join(base, "labwc-shell");
    mkdir(base, 0700);
    mkdir(dir, 0700);
    paths_file = path_join(dir, "icon-paths");
    paths = read_file(paths_file, NULL);
    free(base); free(dir);
  }
  size_t kl = strlen(key);
  for (const char *p = paths; p && *p;) {
    const char *e = p + strcspn(p, "\n");
    if ((size_t)(e - p) > kl && p[kl] == '\t' && !strncmp(p, key, kl)) {
      char *f = strndup(p + kl + 1, e - p - kl - 1);
      if (!strcmp(f, "-") || !access(f, R_OK)) return f; /* "-": no existe en ningun tema */
      free(f);
      return NULL; /* el archivo ya no esta: buscar de nuevo */
    }
    p = *e ? e + 1 : e;
  }
  return NULL;
}
static void path_remember(const char *key, const char *f) {
  FILE *o = paths_file ? fopen(paths_file, "ae") : NULL;
  if (o) { fprintf(o, "%s\t%s\n", key, f ? f : "-"); fclose(o); }
}
void icons_reset(void) { /* otro tema de iconos: olvidar lo cargado */
  while (icache) { ICache *c = icache; icache = c->next; if (c->img) pixman_image_unref(c->img); free(c->key); free(c); }
  free(name);
  name = NULL;
  free(paths); paths = NULL;
  free(paths_file); paths_file = NULL;
  paths_read = false;
}
pixman_image_t *icon_get(const char *name, int px, const char *extra) {
  if (!name || !*name) return NULL;
  char key[600];
  snprintf(key, sizeof key, "%s|%d|%s", name, px, extra ? extra : "");
  for (ICache *c = icache; c; c = c->next) if (!strcmp(c->key, key)) return c->img;
  pixman_image_t *img = NULL;
  if (*name == '/') img = icon_load_file(name, px);
  else {
    char *f = NULL, pk[700];
    if (!extra || !*extra) {
      snprintf(pk, sizeof pk, "%s|%s|%d", user_theme(), name, px);
      if ((f = path_cached(pk)) && !strcmp(f, "-")) { free(f); f = NULL; goto done; }
    }
    if (!f) {
      f = icon_path(name, px, extra);
      if (!extra || !*extra) path_remember(pk, f);
    }
    if (f) img = icon_load_file(f, px);
  done:
    if (img && strstr(name, "-symbolic")) { /* los simbolicos se pintan del color del texto */
      uint32_t *d = pixman_image_get_data(img);
      for (int i = 0; i < px * px; i++) {
        uint32_t a = d[i] >> 24;
        d[i] = a << 24 | (0xe6 * a / 255) << 16 | (0xe6 * a / 255) << 8 | (0xe6 * a / 255);
      }
    }
    free(f);
  }
  ICache *c = calloc(1, sizeof *c);
  c->key = strdup(key); c->img = img; c->next = icache; icache = c;
  return img;
}

/* ---------- archivos .desktop ---------- */
static char *desktop_file(const char *id) {
  static const char *const SYS[] = {"/usr/local/share/applications", "/usr/share/applications", "/var/lib/flatpak/exports/share/applications", NULL};
  char *user = path_join(G.home, ".local/share/applications"), *f = NULL, p[1024];
  const char *dirs[8] = {user};
  int n = 1;
  for (int i = 0; SYS[i]; i++) dirs[n++] = SYS[i];
  for (int i = 0; i < n && !f; i++) {
    snprintf(p, sizeof p, "%s/%s.desktop", dirs[i], id);
    if (!access(p, R_OK)) f = strdup(p);
  }
  for (int i = 0; i < n && !f; i++) { /* StartupWMClass=id */
    DIR *d = opendir(dirs[i]);
    struct dirent *e;
    while (d && !f && (e = readdir(d))) {
      if (!strstr(e->d_name, ".desktop")) continue;
      snprintf(p, sizeof p, "%s/%s", dirs[i], e->d_name);
      char *s = read_file(p, NULL), *w = s ? ini_get(s, "Desktop Entry", "StartupWMClass") : NULL;
      if (w && !strcasecmp(w, id)) f = strdup(p);
      free(w); free(s);
    }
    if (d) closedir(d);
  }
  free(user);
  return f;
}
typedef struct DCache { struct DCache *next; char *id, *file; } DCache;
static DCache *dcache;
char *desktop_lookup(const char *app_id, const char *key) {
  if (!app_id || !*app_id) return NULL;
  DCache *c;
  for (c = dcache; c && strcmp(c->id, app_id); c = c->next);
  if (!c) {
    c = calloc(1, sizeof *c);
    c->id = strdup(app_id);
    c->file = desktop_file(app_id);
    if (!c->file) {
      char *low = strdup(app_id);
      for (char *q = low; *q; q++) *q = tolower((unsigned char)*q);
      c->file = desktop_file(low);
      free(low);
    }
    c->next = dcache; dcache = c;
  }
  if (!c->file) return NULL;
  if (!strcmp(key, "path")) return strdup(c->file);
  char *s = read_file(c->file, NULL), *v = s ? ini_get(s, "Desktop Entry", key) : NULL;
  free(s);
  return v;
}

pixman_image_t *icon_from_memory(const uint8_t *buf, size_t len, int px) {
  int w, h, ch;
  if (!buf || !len) return NULL;
  uint8_t *rgba = stbi_load_from_memory(buf, (int)len, &w, &h, &ch, 4);
  if (!rgba) return NULL;
  pixman_image_t *img = from_rgba(rgba, w, h, px);
  stbi_image_free(rgba);
  return img;
}
