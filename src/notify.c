#include <math.h>
/* Notificaciones (org.freedesktop.Notifications) sin mako.
 * - Avisos abajo a la derecha, como antes; "osd" (volumen/brillo) abajo al centro con barra.
 * - Historial en $XDG_RUNTIME_DIR/labwc-notif.json (lo lee el panel); No molestar = archivo labwc-dnd. */
#include "shell.h"
#include <signal.h>
#include <unistd.h>

/* como el aviso de Windows 10: nombre de la app arriba (con x al pasar), icono grande a la izquierda,
 * titulo en blanco, texto en gris y los botones a lo ancho abajo */
#define W_NOTE 364
#define PAD 16
#define ICON 48
#define GAP 8
#define HEAD 34   /* renglon del nombre de la app */
#define BTN_H 32
#define X_W 40    /* boton x */
#define ACT_X -2  /* hover_act: sobre la x */
#define MAX_SHOWN 5
#define HISTORY 20

typedef struct Note {
  struct Note *next;
  uint32_t id;
  char *app, *summary, *body, *icon, *entry, *sync;
  char **actions; /* pares clave, texto */
  int nactions;
  int value; /* barra de progreso, -1 sin ella */
  bool osd;
  pixman_image_t *img; /* imagen propia del aviso */
  int img_px;
  uint8_t *raw;
  int rw, rh, rstride, rch;
  bool ralpha;
  sd_event_source *timer;
  int y, h; /* posicion dentro de la superficie */
} Note;

static Note *notes; /* visibles, el mas nuevo primero */
static uint32_t next_id = 1;
static Surf stack, osd;
static int hover_note = -1, hover_act = -1;

typedef struct Hist { struct Hist *next; uint32_t id; char *app, *summary, *body, *icon, *entry; } Hist;
static Hist *hist;

int notify_history(NoteView *out, int max) {
  int n = 0;
  for (Hist *h = hist; h && n < max; h = h->next)
    out[n++] = (NoteView){h->id, h->app, h->summary, h->body, h->icon, h->entry};
  return n;
}
static void note_free(Note *n) {
  if (n->timer) sd_event_source_disable_unref(n->timer);
  free(n->app); free(n->summary); free(n->body); free(n->icon); free(n->entry); free(n->sync);
  for (int i = 0; i < n->nactions * 2; i++) free(n->actions[i]);
  free(n->actions);
  if (n->img) pixman_image_unref(n->img);
  free(n->raw);
  free(n);
}

/* ---------- historial para el panel ---------- */
static void json_str(FILE *f, const char *s) {
  fputc('"', f);
  for (; s && *s; s++) {
    unsigned char c = *s;
    if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
    else if (c == '\n') fputs("\\n", f);
    else if (c < 0x20) fprintf(f, "\\u%04x", c);
    else fputc(c, f);
  }
  fputc('"', f);
}
static void history_write(void) {
  char *p = path_join(G.rt, "labwc-notif.json"), *tmp;
  if (asprintf(&tmp, "%s.tmp", p) < 0) { free(p); return; }
  FILE *f = fopen(tmp, "we");
  if (f) {
    fputc('[', f);
    for (Hist *h = hist; h; h = h->next) {
      fprintf(f, "%s{\"id\":%u,\"app_name\":", h == hist ? "" : ",", h->id);
      json_str(f, h->app);
      fputs(",\"summary\":", f); json_str(f, h->summary);
      fputs(",\"body\":", f); json_str(f, h->body);
      fputs(",\"app_icon\":", f); json_str(f, h->icon);
      fputs(",\"desktop_entry\":", f); json_str(f, h->entry);
      fputc('}', f);
    }
    fputs("]\n", f);
    fclose(f);
    rename(tmp, p);
  }
  free(tmp); free(p);
}
/* icono de avisos de la barra: lleno si hay avisos sin ver (como el Centro de actividades de Windows 10) */
static int unread;
int notify_unread(void) { return unread; }
int notify_count(void) { int k = 0; for (Hist *h = hist; h; h = h->next) k++; return k; }
void notify_seen(void) { if (unread) { unread = 0; bar_dirty_all(); } }
static void history_add(Note *n) {
  unread++;
  bar_dirty_all();
  Hist *h = calloc(1, sizeof *h);
  h->id = n->id;
  h->app = strdup(n->app); h->summary = strdup(n->summary); h->body = strdup(n->body);
  h->icon = strdup(n->icon); h->entry = strdup(n->entry ? n->entry : "");
  /* si reemplaza a otro con el mismo id, quitar el viejo */
  for (Hist **p = &hist; *p; p = &(*p)->next)
    if ((*p)->id == h->id) { Hist *o = *p; *p = o->next; free(o->app); free(o->summary); free(o->body); free(o->icon); free(o->entry); free(o); break; }
  h->next = hist;
  hist = h;
  int k = 0;
  for (Hist **p = &hist; *p;) {
    if (++k > HISTORY) { Hist *o = *p; *p = o->next; free(o->app); free(o->summary); free(o->body); free(o->icon); free(o->entry); free(o); }
    else p = &(*p)->next;
  }
  history_write();
}
static bool dnd(void) {
  char *p = path_join(G.rt, "labwc-dnd");
  bool r = !access(p, F_OK);
  free(p);
  return r;
}

/* ---------- texto: quitar marcas HTML sencillas ---------- */
static char *plain(const char *s) {
  char *r = malloc(strlen(s) + 1), *d = r;
  while (*s) {
    if (*s == '<') { const char *e = strchr(s, '>'); if (e) { s = e + 1; continue; } }
    if (*s == '&') {
      static const char *const E[][2] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&#39;", "'"}, {"&nbsp;", " "}};
      bool done = false;
      for (size_t i = 0; i < sizeof E / sizeof *E && !done; i++)
        if (!strncmp(s, E[i][0], strlen(E[i][0]))) { *d++ = E[i][1][0]; s += strlen(E[i][0]); done = true; }
      if (done) continue;
    }
    *d++ = *s++;
  }
  *d = 0;
  return r;
}

/* ---------- dibujo ---------- */
static pixman_image_t *note_icon(Note *n, int px) {
  if (n->raw) {
    if (!n->img || n->img_px != px) {
      if (n->img) pixman_image_unref(n->img);
      /* image-data: RGB(A) por filas con "rowstride" */
      uint8_t *rgba = malloc((size_t)n->rw * n->rh * 4);
      for (int y = 0; y < n->rh; y++)
        for (int x = 0; x < n->rw; x++) {
          const uint8_t *s = n->raw + (size_t)y * n->rstride + (size_t)x * n->rch;
          uint8_t *d = rgba + ((size_t)y * n->rw + x) * 4;
          d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = n->ralpha ? s[3] : 255;
        }
      n->img = icon_from_argb(n->rw, n->rh, rgba, false, px);
      free(rgba);
      n->img_px = px;
    }
    return n->img;
  }
  if (!n->icon || !*n->icon) return NULL;
  if (n->icon[0] == '/' || !strncmp(n->icon, "file://", 7)) {
    if (!n->img || n->img_px != px) {
      if (n->img) pixman_image_unref(n->img);
      n->img = icon_load_file(n->icon + (n->icon[0] == '/' ? 0 : 7), px);
      n->img_px = px;
    }
    return n->img;
  }
  return icon_get(n->icon, px, NULL);
}
static int body_lines(Ctx *c, Note *n, int tw, char **lines) {
  return n->body && *n->body ? text_wrap(c, F_NORMAL, n->body, tw, lines, 3) : 0;
}
static const char *app_label(Note *n) {
  if (n->app && *n->app && strcmp(n->app, "notify-send")) return n->app;
  return "Notification";
}
static int note_height(Ctx *c, Note *n) {
  char *lines[4];
  bool ic = note_icon(n, ICON * c->s) != NULL;
  int tw = W_NOTE - 2 * PAD - (ic ? ICON + 12 : 0);
  int nl = body_lines(c, n, tw, lines);
  for (int i = 0; i < nl; i++) free(lines[i]);
  int lh = font_line(c, F_NORMAL);
  int body = lh + nl * lh + (n->value >= 0 ? 12 : 0);
  if (ic) body = MAX(body, ICON);
  int h = HEAD + body + PAD;
  int nact = 0;
  for (int i = 0; i < n->nactions; i++) nact += strcmp(n->actions[2 * i], "default") != 0;
  if (nact) h += BTN_H + 4;
  return h;
}
static void action_rect(Note *n, int k, int nact, int *x, int *w) {
  int aw = (W_NOTE - 2 * PAD - (nact - 1) * 4) / nact;
  *x = PAD + k * (aw + 4);
  *w = aw;
}
static void paint_note(Ctx *c, Note *n, int y, int w, int idx) {
  bool over = idx == hover_note;
  fill(c, 0, y, w, n->h, C_BORDER);
  fill(c, 1, y + 1, w - 2, n->h - 2, over && hover_act == -1 ? 0xff2b2b2b : C_BG);
  int lh = font_line(c, F_NORMAL);
  text_draw(c, F_NORMAL, PAD - 4, y + 6, HEAD - 10, w - PAD - X_W, 0xffc0c0c0, app_label(n));
  if (over) { /* x de cerrar, solo al pasar el raton (como Windows) */
    int bx = w - X_W - 2, by = y + 4, bs = HEAD - 8;
    if (hover_act == ACT_X) fill(c, bx, by, X_W - 4, bs, 0xff3d3d3d);
    int cx = bx + (X_W - 4) / 2, cy = by + bs / 2;
    for (int k = -4; k <= 4; k++) { fill(c, cx + k, cy + k, 1, 1, C_FG); fill(c, cx + k, cy - k, 1, 1, C_FG); }
  }
  pixman_image_t *ic = note_icon(n, ICON * c->s);
  int tx = PAD, top = y + HEAD;
  if (ic) { icon_draw(c, ic, PAD, top, ICON); tx += ICON + 12; }
  int tw = w - tx - PAD, ty = top;
  text_draw(c, F_BOLD, tx, ty, lh, tw, C_WHITE, n->summary);
  ty += lh;
  char *lines[4];
  int nl = body_lines(c, n, tw, lines);
  for (int i = 0; i < nl; i++) {
    text_draw(c, F_NORMAL, tx, ty, lh, tw, 0xffa6a6a6, lines[i]);
    free(lines[i]);
    ty += lh;
  }
  if (n->value >= 0) {
    fill(c, tx, ty + 4, tw, 4, 0xff3a3a3a);
    fill(c, tx, ty + 4, tw * CLAMP(n->value, 0, 100) / 100, 4, C_ACCENT);
  }
  int nact = 0, k = 0;
  for (int i = 0; i < n->nactions; i++) nact += strcmp(n->actions[2 * i], "default") != 0;
  for (int i = 0; i < n->nactions && nact; i++) {
    if (!strcmp(n->actions[2 * i], "default")) continue;
    int ax, aw, ay = y + n->h - PAD - BTN_H;
    action_rect(n, k, nact, &ax, &aw);
    bool hot = over && hover_act == i;
    fill(c, ax, ay, aw, BTN_H, hot ? 0xff575757 : 0xff3c3c3c);
    int tw2 = text_width(c, F_NORMAL, n->actions[2 * i + 1]);
    text_draw(c, F_NORMAL, ax + MAX(6, (aw - tw2) / 2), ay, BTN_H, aw - 12, C_WHITE, n->actions[2 * i + 1]);
    k++;
  }
}
static void stack_paint(Surf *f, Ctx *c) {
  /* como Windows: el mas nuevo junto a la barra (abajo) y los anteriores suben */
  int y = S.notif_top ? 0 : f->h, i = 0;
  for (Note *n = notes; n && i < MAX_SHOWN; n = n->next) {
    if (n->osd) continue;
    if (!S.notif_top) y -= n->h;
    n->y = y;
    paint_note(c, n, y, f->w, i++);
    y += S.notif_top ? n->h + GAP : -GAP;
  }
}
/* como el de Windows 10: caja angosta arriba a la izquierda, barra vertical, numero y el icono (dibujado aqui,
 * con trazo blanco como los de Windows) abajo */
#define OSD_W 64
#define OSD_H 150
enum { G_SPK, G_MUTE, G_SUN };
static int g_kind, g_waves;
static bool seg_near(float px, float py, float ax, float ay, float bx, float by, float w) {
  float dx = bx - ax, dy = by - ay, t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy);
  t = t < 0 ? 0 : t > 1 ? 1 : t;
  float ex = ax + t * dx - px, ey = ay + t * dy - py;
  return ex * ex + ey * ey <= w * w;
}
static bool ring(float x, float y, float cx, float cy, float r, float w) {
  float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
  return d >= r - w / 2 && d <= r + w / 2;
}
/* forma del icono en una caja de 20x20 */
static bool glyph_in(float x, float y) {
  if (g_kind == G_SUN) {
    if (ring(x, y, 10, 10, 3.6f, 1.5f)) return true;
    for (int i = 0; i < 8; i++) {
      float a = i * 0.785398f, c = cosf(a), s = sinf(a);
      if (seg_near(x, y, 10 + 6.2f * c, 10 + 6.2f * s, 10 + 8.6f * c, 10 + 8.6f * s, 0.75f)) return true;
    }
    return false;
  }
  /* bocina: caja y cono */
  if (x >= 1.5f && x <= 5 && y >= 7.5f && y <= 12.5f) return true;
  if (x >= 5 && x <= 10) {
    float h = 2.5f + (x - 5) / 5 * 5.5f; /* media altura del cono */
    if (y >= 10 - h && y <= 10 + h) return true;
  }
  if (g_kind == G_MUTE)
    return seg_near(x, y, 12.5f, 7, 18.5f, 13, 0.8f) || seg_near(x, y, 12.5f, 13, 18.5f, 7, 0.8f);
  if (x > 10.5f && fabsf(y - 10) < (x - 10) * 1.1f)
    for (int i = 0; i < g_waves; i++) if (ring(x, y, 9.5f, 10, 3.5f + i * 2.8f, 1.4f)) return true;
  return false;
}
static void glyph_draw(Ctx *c, int ox, int oy, uint32_t argb) {
  int S = c->s, W = pixman_image_get_width(c->img), H = pixman_image_get_height(c->img);
  uint32_t *px = pixman_image_get_data(c->img);
  int stride = pixman_image_get_stride(c->img) / 4;
  for (int y = 0; y < 20 * S; y++)
    for (int x = 0; x < 20 * S; x++) {
      int X = ox * S + x, Y = oy * S + y, hit = 0;
      if (X < 0 || Y < 0 || X >= W || Y >= H) continue;
      for (int sy = 0; sy < 4; sy++)
        for (int sx = 0; sx < 4; sx++) hit += glyph_in((x + (sx + .5f) / 4) / S, (y + (sy + .5f) / 4) / S);
      if (!hit) continue;
      uint32_t a = (argb >> 24) * hit / 16, *d = &px[Y * stride + X];
      uint32_t r = ((argb >> 16) & 255) * a / 255, g = ((argb >> 8) & 255) * a / 255, b = (argb & 255) * a / 255, k = 255 - a;
      *d = ((a + (*d >> 24) * k / 255) << 24) | ((r + ((*d >> 16) & 255) * k / 255) << 16) | ((g + ((*d >> 8) & 255) * k / 255) << 8) |
           (b + (*d & 255) * k / 255);
    }
}
static void osd_paint(Surf *f, Ctx *c) {
  for (Note *n = notes; n; n = n->next) {
    if (!n->osd) continue;
    fill(c, 0, 0, f->w, f->h, 0xff1f1f1f);
    int cx = f->w / 2;
    if (n->value < 0) { /* microfono: solo el icono */
      pixman_image_t *ic = note_icon(n, 20 * c->s);
      if (ic) icon_draw(c, ic, cx - 10, (f->h - 20) / 2, 20);
      break;
    }
    bool off = n->summary && strstr(n->summary, "Muted");
    /* barra gruesa que se llena desde abajo, con el tope blanco (como la imagen de Windows 10) */
    int v = CLAMP(n->value, 0, 100), bw = 10, top = 22, len = 82, y = top + len - len * v / 100;
    fill(c, cx - bw / 2, top, bw, len, 0xff4d4d4d);
    fill(c, cx - bw / 2, y, bw, top + len - y, off ? 0xff8a8a8a : C_ACCENT);
    int ty = CLAMP(y - 5, top - 5, top + len - 5);
    fill(c, cx - bw / 2, ty, bw, 10, 0xffffffff);
    if (off) { g_kind = G_MUTE; glyph_draw(c, cx - 10, 116, 0xffffffff); } /* silenciado: bocina tachada en lugar del numero */
    else {
      char num[8];
      snprintf(num, sizeof num, "%d", v);
      int tw = text_width(c, F_NORMAL, num);
      text_draw(c, F_NORMAL, cx - tw / 2, 114, 24, tw + 2, 0xffffffff, num);
    }
    break;
  }
}

static void stack_press(Surf *f, int x, int y, uint32_t button, uint32_t serial);
static void stack_motion(Surf *f, int x, int y);
static void stack_leave(Surf *f);
static void relayout(void) {
  int h = 0, k = 0;
  bool has_osd = false;
  Ctx t = {NULL, stack.scale ? stack.scale : 1};
  for (Note *n = notes; n; n = n->next) {
    if (n->osd) { has_osd = true; continue; }
    if (k++ >= MAX_SHOWN) continue;
    n->h = note_height(&t, n);
    h += n->h + (h ? GAP : 0);
  }
  bool screen = !wl_list_empty(&G.outputs);
  if (h && !stack.s && screen) {
    surf_init(&stack);
    stack.paint = stack_paint;
    stack.press = stack_press;
    stack.motion = stack_motion;
    stack.leave = stack_leave;
    surf_layer(&stack, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, (S.notif_top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT, W_NOTE, h,
               0, "notifications");
    zwlr_layer_surface_v1_set_margin(stack.ls, 12, 12, 12, 0);
    wl_surface_commit(stack.s);
  } else if (!h && stack.s) surf_destroy(&stack);
  else if (h && stack.s) { surf_resize(&stack, W_NOTE, h); surf_dirty(&stack); }
  if (has_osd && !osd.s && screen) {
    surf_init(&osd);
    osd.paint = osd_paint;
    surf_layer(&osd, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, OSD_W, OSD_H, 0, "osd");
    zwlr_layer_surface_v1_set_margin(osd.ls, 50, 0, 0, 50); /* arriba a la izquierda, como Windows 10 */
    struct wl_region *none = wl_compositor_create_region(G.comp);
    wl_surface_set_input_region(osd.s, none); /* los clics la atraviesan */
    wl_region_destroy(none);
    wl_surface_commit(osd.s);
  } else if (!has_osd && osd.s) surf_destroy(&osd);
  else if (has_osd && osd.s) surf_dirty(&osd);
}

/* ---------- cerrar y acciones ---------- */
static void close_note(Note *n, uint32_t reason) {
  for (Note **p = &notes; *p; p = &(*p)->next)
    if (*p == n) { *p = n->next; break; }
  sd_bus_emit_signal(G.user, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "NotificationClosed", "uu", n->id, reason);
  note_free(n);
  hover_note = hover_act = -1;
  relayout();
}
static int expired(sd_event_source *s, uint64_t t, void *u) {
  Note *n = u;
  sd_event_source_disable_unref(n->timer);
  n->timer = NULL;
  close_note(n, 1);
  return 0;
}
static Note *visible_note(int i) {
  int k = 0;
  for (Note *n = notes; n; n = n->next) if (!n->osd && k++ == i) return n;
  return NULL;
}
static void hit(int x, int y, int *ni, int *ai) {
  *ni = *ai = -1;
  int k = 0;
  for (Note *n = notes; n && k < MAX_SHOWN; n = n->next) {
    if (n->osd) continue;
    if (y >= n->y && y < n->y + n->h) {
      *ni = k;
      if (y < n->y + HEAD && x >= W_NOTE - X_W - 2) { *ai = ACT_X; return; }
      int nact = 0, j = 0;
      for (int i = 0; i < n->nactions; i++) nact += strcmp(n->actions[2 * i], "default") != 0;
      for (int i = 0; i < n->nactions && nact; i++) {
        if (!strcmp(n->actions[2 * i], "default")) continue;
        int ax, aw;
        action_rect(n, j++, nact, &ax, &aw);
        int ay = n->y + n->h - PAD - BTN_H;
        if (x >= ax && x < ax + aw && y >= ay && y < ay + BTN_H) *ai = i;
      }
      return;
    }
    k++;
  }
}
static void stack_motion(Surf *f, int x, int y) {
  int ni, ai;
  hit(x, y, &ni, &ai);
  if (ni != hover_note || ai != hover_act) { hover_note = ni; hover_act = ai; surf_dirty(f); }
}
static void stack_leave(Surf *f) { hover_note = hover_act = -1; surf_dirty(f); }
static void invoke(Note *n, const char *key) {
  sd_bus_emit_signal(G.user, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "ActionInvoked", "us", n->id, key);
}
static void stack_press(Surf *f, int x, int y, uint32_t button, uint32_t serial) {
  int ni, ai;
  hit(x, y, &ni, &ai);
  Note *n = visible_note(ni);
  if (!n) return;
  if (button == 0x110 && ai != ACT_X) {
    if (ai >= 0) invoke(n, n->actions[2 * ai]);
    else
      for (int i = 0; i < n->nactions; i++)
        if (!strcmp(n->actions[2 * i], "default")) invoke(n, "default");
  }
  close_note(n, 2);
}

/* ---------- D-Bus ---------- */
static void read_hints(sd_bus_message *m, Note *n, int *urgency) {
  sd_bus_message_enter_container(m, 'a', "{sv}");
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char *k, *sig, *s;
    char t;
    sd_bus_message_read(m, "s", &k);
    sd_bus_message_peek_type(m, &t, &sig);
    if (!sig) sig = "";
    if ((!strcmp(k, "image-data") || !strcmp(k, "image_data") || !strcmp(k, "icon_data")) && !strcmp(sig, "(iiibiiay)")) {
      sd_bus_message_enter_container(m, 'v', sig);
      sd_bus_message_enter_container(m, 'r', "iiibiiay");
      int32_t w, h, stride, bits, ch;
      int alpha;
      const void *p;
      size_t len;
      sd_bus_message_read(m, "iiibii", &w, &h, &stride, &alpha, &bits, &ch);
      if (sd_bus_message_read_array(m, 'y', &p, &len) >= 0 && w > 0 && h > 0 && ch >= 3 && len >= (size_t)stride * (h - 1) + (size_t)w * ch) {
        free(n->raw);
        n->raw = malloc(len);
        memcpy(n->raw, p, len);
        n->rw = w; n->rh = h; n->rstride = stride; n->rch = ch; n->ralpha = alpha && ch == 4;
      }
      sd_bus_message_exit_container(m);
      sd_bus_message_exit_container(m);
    } else if ((!strcmp(k, "image-path") || !strcmp(k, "image_path")) && !strcmp(sig, "s")) {
      sd_bus_message_enter_container(m, 'v', "s");
      sd_bus_message_read(m, "s", &s);
      if (s && *s) { free(n->icon); n->icon = strdup(s); }
      sd_bus_message_exit_container(m);
    } else if (!strcmp(k, "desktop-entry") && !strcmp(sig, "s")) {
      sd_bus_message_enter_container(m, 'v', "s");
      sd_bus_message_read(m, "s", &s);
      free(n->entry); n->entry = strdup(s);
      sd_bus_message_exit_container(m);
    } else if (!strcmp(k, "x-canonical-private-synchronous") && !strcmp(sig, "s")) {
      sd_bus_message_enter_container(m, 'v', "s");
      sd_bus_message_read(m, "s", &s);
      free(n->sync); n->sync = strdup(s);
      sd_bus_message_exit_container(m);
    } else if (!strcmp(k, "value") && (!strcmp(sig, "i") || !strcmp(sig, "u"))) {
      int32_t v;
      sd_bus_message_enter_container(m, 'v', sig);
      sd_bus_message_read_basic(m, sig[0], &v);
      n->value = v;
      sd_bus_message_exit_container(m);
    } else if (!strcmp(k, "urgency") && !strcmp(sig, "y")) {
      uint8_t u;
      sd_bus_message_enter_container(m, 'v', "y");
      sd_bus_message_read(m, "y", &u);
      *urgency = u;
      sd_bus_message_exit_container(m);
    } else sd_bus_message_skip(m, "v");
    sd_bus_message_exit_container(m);
  }
  sd_bus_message_exit_container(m);
}
static uint32_t show(Note *n, uint32_t replaces, int timeout, int urgency) {
  /* reemplazar: mismo id o misma etiqueta "sincrona" (osd) */
  Note *old = NULL;
  for (Note *o = notes; o && !old; o = o->next)
    if ((replaces && o->id == replaces) || (n->sync && o->sync && !strcmp(o->sync, n->sync))) old = o;
  n->id = old ? old->id : replaces ? replaces : next_id++;
  if (old) {
    for (Note **p = &notes; *p; p = &(*p)->next)
      if (*p == old) { *p = old->next; break; }
    note_free(old);
  }
  n->next = notes;
  notes = n;
  if (timeout < 0) timeout = n->osd ? 1500 : S.notif_timeout * 1000;
  if (timeout > 0) n->timer = timer_after(timeout, expired, n);
  relayout();
  (void)urgency;
  return n->id;
}
static int m_notify(sd_bus_message *m, void *u, sd_bus_error *e) {
  const char *app, *icon, *sum, *body;
  uint32_t replaces;
  int32_t timeout;
  int urgency = 1;
  if (sd_bus_message_read(m, "susss", &app, &replaces, &icon, &sum, &body) < 0) return -EINVAL;
  Note *n = calloc(1, sizeof *n);
  n->value = -1;
  n->app = strdup(app); n->icon = strdup(icon); n->summary = plain(sum); n->body = plain(body);
  n->osd = !strcmp(app, "osd");
  sd_bus_message_enter_container(m, 'a', "s");
  const char *a;
  char **acts = NULL;
  int na = 0;
  while (sd_bus_message_read(m, "s", &a) > 0) { acts = realloc(acts, sizeof(char *) * (na + 1)); acts[na++] = strdup(a); }
  sd_bus_message_exit_container(m);
  n->actions = acts;
  n->nactions = na / 2;
  if (na % 2) free(acts[na - 1]);
  read_hints(m, n, &urgency);
  sd_bus_message_read(m, "i", &timeout);
  if (n->osd) { /* la barra toma el volumen del aviso: no hace falta preguntar al servidor de sonido */
    if (!strncmp(n->summary, "Volume ", 7)) bar_set_volume(atoi(n->summary + 7), 0);
    else if (!strcmp(n->summary, "Muted")) bar_set_volume(0, 1);
  }
  uint32_t id;
  if (!n->osd && dnd()) { /* No molestar: solo al historial */
    id = n->id = replaces ? replaces : next_id++;
    history_add(n);
    note_free(n);
  } else {
    id = show(n, replaces, timeout, urgency);
    if (!n->osd) history_add(n);
  }
  return sd_bus_reply_method_return(m, "u", id);
}
static int m_close(sd_bus_message *m, void *u, sd_bus_error *e) {
  uint32_t id;
  sd_bus_message_read(m, "u", &id);
  for (Note *n = notes; n; n = n->next)
    if (n->id == id) { close_note(n, 3); break; }
  return sd_bus_reply_method_return(m, "");
}
static int m_caps(sd_bus_message *m, void *u, sd_bus_error *e) {
  sd_bus_message *r;
  sd_bus_message_new_method_return(m, &r);
  sd_bus_message_append(r, "as", 5, "body", "actions", "icon-static", "persistence", "x-canonical-private-synchronous");
  int ret = sd_bus_send(NULL, r, NULL);
  sd_bus_message_unref(r);
  return ret;
}
static int m_info(sd_bus_message *m, void *u, sd_bus_error *e) {
  return sd_bus_reply_method_return(m, "ssss", "labwc-shell", "labwc", "1.0", "1.2");
}
static const sd_bus_vtable NOTIF_VT[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", m_notify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseNotification", "u", "", m_close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetCapabilities", "", "as", m_caps, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetServerInformation", "", "ssss", m_info, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
    SD_BUS_SIGNAL("ActionInvoked", "us", 0),
    SD_BUS_VTABLE_END};

/* avisos propios (automontaje) sin pasar por D-Bus */
void notify_urgent(const char *icon, const char *summary, const char *body) { /* bateria: sale aunque este "No molestar" */
  Note *n = calloc(1, sizeof *n);
  n->value = -1;
  n->app = strdup("Power"); n->icon = strdup(icon); n->summary = strdup(summary); n->body = strdup(body ? body : "");
  show(n, 0, -1, 1);
  history_add(n);
}
void notify_local(const char *icon, const char *summary, const char *body) {
  Note *n = calloc(1, sizeof *n);
  n->value = -1;
  n->app = strdup(!strcmp(icon, "bluetooth") ? "Bluetooth" : "Files"); n->icon = strdup(icon); n->summary = strdup(summary); n->body = strdup(body ? body : "");
  if (dnd()) { n->id = next_id++; history_add(n); note_free(n); return; }
  show(n, 0, -1, 1);
  history_add(n);
}

/* si un aviso llego antes que nosotros, D-Bus pudo abrir mako o el de KDE: se cierran y nos quedamos el nombre */
static int take_name(sd_event_source *src, uint64_t t, void *u) {
  static int tries;
  if (src) sd_event_source_unref(src);
  if (sd_bus_request_name(G.user, "org.freedesktop.Notifications", 0) >= 0 || ++tries > 5) return 0;
  uint32_t pid = 0;
  sd_bus_message *r = NULL;
  if (sd_bus_call_method(G.user, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixProcessID", NULL, &r, "s",
                         "org.freedesktop.Notifications") >= 0)
    sd_bus_message_read(r, "u", &pid);
  sd_bus_message_unref(r);
  if (pid > 1 && pid != (uint32_t)getpid()) {
    char p[64], comm[32] = "";
    snprintf(p, sizeof p, "/proc/%u/comm", pid);
    FILE *f = fopen(p, "re");
    if (f) { if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0; fclose(f); }
    if (!strcmp(comm, "mako") || strstr(comm, "plasma") || strstr(comm, "notif") || !strcmp(comm, "dunst") || !strcmp(comm, "swaync")) kill(pid, SIGTERM);
  }
  timer_after(400, take_name, NULL);
  return 0;
}
/* ---------- recuperar el historial si el programa se reinicio ---------- */
static char *jstr(const char **pp) {
  const char *p = *pp + 1;
  size_t cap = 64, n = 0;
  char *r = malloc(cap);
  while (*p && *p != '"') {
    char c = *p++;
    if (c == '\\' && *p) {
      c = *p++;
      if (c == 'n') c = '\n';
      else if (c == 'u') { unsigned v = 0; sscanf(p, "%4x", &v); p += strlen(p) >= 4 ? 4 : strlen(p); c = v < 128 ? (char)v : ' '; }
    }
    if (n + 2 > cap) r = realloc(r, cap *= 2);
    r[n++] = c;
  }
  r[n] = 0;
  *pp = *p ? p + 1 : p;
  return r;
}
static void history_load(void) {
  char *path = path_join(G.rt, "labwc-notif.json"), *txt = read_file(path, NULL);
  free(path);
  if (!txt) return;
  Hist **tail = &hist;
  const char *p = txt;
  while ((p = strchr(p, '{'))) {
    Hist *h = calloc(1, sizeof *h);
    p++;
    while (*p && *p != '}') {
      while (*p && *p != '"' && *p != '}') p++;
      if (*p != '"') break;
      char *key = jstr(&p);
      while (*p == ':' || *p == ' ') p++;
      if (*p == '"') {
        char *v = jstr(&p);
        char **dst = !strcmp(key, "app_name") ? &h->app : !strcmp(key, "summary") ? &h->summary : !strcmp(key, "body") ? &h->body
                     : !strcmp(key, "app_icon") ? &h->icon : !strcmp(key, "desktop_entry") ? &h->entry : NULL;
        if (dst) { free(*dst); *dst = v; } else free(v);
      } else {
        if (!strcmp(key, "id")) h->id = strtoul(p, NULL, 10);
        while (*p && *p != ',' && *p != '}') p++;
      }
      free(key);
      if (*p == ',') p++;
    }
    if (!h->id) { free(h->app); free(h->summary); free(h->body); free(h->icon); free(h->entry); free(h); continue; }
    char **f[] = {&h->app, &h->summary, &h->body, &h->icon, &h->entry};
    for (int i = 0; i < 5; i++) if (!*f[i]) *f[i] = strdup("");
    if (h->id >= next_id) next_id = h->id + 1; /* los numeros siguen: "Clear all" los usa */
    *tail = h;
    tail = &h->next;
  }
  free(txt);
}
/* labwc no avisa cuando desaparece la pantalla de un aviso: rehacerlos en una que exista */
void notify_settings_changed(void);
void notify_screens_changed(void) {
  if (osd.s) surf_destroy(&osd);
  notify_settings_changed();
}
void notify_settings_changed(void) {
  if (stack.s) surf_destroy(&stack); /* se vuelve a crear en el nuevo lugar */
  relayout();
}

void notify_init(void) {
  surf_init(&stack);
  surf_init(&osd);
  history_load();
  history_write();
  sd_bus_add_object_vtable(G.user, NULL, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", NOTIF_VT, NULL);
  take_name(NULL, 0, NULL);
}
