/* XPLORER + - (c) 2026 cedsaill */
/*
 * XPLORER + - interface.
 *
 * Explorateur de fichiers de la PS5, dessine par la carte graphique, facon Explorateur de
 * Windows : stockages, dossiers, copier / couper / coller, analyse des fichiers et fouille
 * du disque. Le travail sur les fichiers est fait par le bootstrap (droits root).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
/* application native : l'appel systeme _exit est interdit, on sort comme une application */
__attribute__((noreturn)) void dx_app_exit(int status);
#define _exit dx_app_exit
#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL_ttf.h>

#include "platform.h"
#include "i18n.h"
#include "version.h"
#include "sha256.h"

#include <SDL2/SDL_mixer.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <jansson.h>
#include <SDL2/SDL_atomic.h>

/* Horloge monotone : une remise a l'heure de la console ne fait pas sauter les messages,
   animations et delais. */
static Uint32 dx_ticks(void) {
  static long long base = -1;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  long long ms = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
  if (base < 0) base = ms;
  return (Uint32)(ms - base + 1);
}
#define SDL_GetTicks() dx_ticks()

/* ------------------------------------------------------------------ */
/* Acces aux fichiers avec secours : ce que l'application n'a pas le   */
/* droit d'ouvrir ou de regarder, le bootstrap (root) le lit pour elle */
/* ------------------------------------------------------------------ */
long dx_net_pread(const char *path, long long off, void *buf, long n);   /* gpu/runtime_shims.c */
int dx_net_lstat(const char *path, struct stat *st);
static int xlstat(const char *p, struct stat *st) {
  if (!lstat(p, st)) return 0;
  return dx_net_lstat(p, st);
}
static int xstat(const char *p, struct stat *st) {   /* comme stat : un lien est suivi si possible */
  if (!stat(p, st)) return 0;
  return dx_net_lstat(p, st);
}
#define XV_FD0 1000000                           /* descripteurs « virtuels » : lus par le bootstrap */
static struct { char path[1200]; long long off, size; int used; } XVF[32];
static SDL_SpinLock xvf_lock;
static int xopen(const char *p) {
  int fd = open(p, O_RDONLY);
  if (fd >= 0 || ((errno == ENOENT || errno == ENOTDIR) && strncmp(p, "/mtp/", 5) && strncmp(p, "/pc/", 4))) return fd;
  struct stat st;
  if (dx_net_lstat(p, &st) || !S_ISREG(st.st_mode)) return -1;
  SDL_AtomicLock(&xvf_lock);
  int k = -1;
  for (int i = 0; i < 32; i++) if (!XVF[i].used) { k = i; break; }
  if (k >= 0) {
    XVF[k].used = 1; XVF[k].off = 0; XVF[k].size = st.st_size;
    snprintf(XVF[k].path, sizeof XVF[k].path, "%s", p);
  }
  SDL_AtomicUnlock(&xvf_lock);
  if (k >= 0) plat_log("lecture par le bootstrap : %s", p);
  return k < 0 ? -1 : XV_FD0 + k;
}
static long xread(int fd, void *b, long n) {
  if (fd < XV_FD0) return read(fd, b, (size_t)n);
  int k = fd - XV_FD0;
  long r = dx_net_pread(XVF[k].path, XVF[k].off, b, n);
  if (r > 0) XVF[k].off += r;
  return r;
}
static long long xlseek(int fd, long long off, int whence) {
  if (fd < XV_FD0) return lseek(fd, off, whence);
  int k = fd - XV_FD0;
  XVF[k].off = whence == SEEK_END ? XVF[k].size + off : whence == SEEK_CUR ? XVF[k].off + off : off;
  return XVF[k].off;
}
static void xclose(int fd) {
  if (fd < XV_FD0) { close(fd); return; }
  SDL_AtomicLock(&xvf_lock);
  XVF[fd - XV_FD0].used = 0;
  SDL_AtomicUnlock(&xvf_lock);
}

extern const unsigned char font_regular[], font_bold[];
extern const unsigned int font_regular_len, font_bold_len;

#define W 1920
#define H 1080

/* ------------------------------------------------------------------ */
/* Etat                                                                */
/* ------------------------------------------------------------------ */
enum { MODE_BROWSE, MODE_CONTEXT, MODE_KEYBOARD };   /* liste, menu OPTIONS, clavier a l'ecran */

typedef struct { char label[96]; int action; } Choice;
typedef struct { uint32_t accent, accent2; char wallpaper[128]; int sfx; } Look;   /* apparence */
/* deux themes : Windows (vert neon de l'icone) et Mac (facon Finder, mode sombre) */
static int g_mac;
#define C_WIN    (g_mac ? 0x1e1e20 : 0x111814)   /* fenetre */
#define C_BAR    (g_mac ? 0x2c2c2e : 0x1c2a21)   /* barres, onglet */
#define C_FIELD  (g_mac ? 0x3a3a3c : 0x142019)   /* champs (adresse, recherche) */
#define C_PANE   (g_mac ? 0x1c1c1e : 0x0e1611)   /* contenu, bandeaux */
#define C_MENU   (g_mac ? 0x2c2c2e : 0x18241c)   /* menus et fenetres de choix */
#define C_TRACK  (g_mac ? 0x3a3a3c : 0x24352a)   /* fond des barres de remplissage */
#define C_DESK   (g_mac ? 0x10131c : 0x05120a)   /* bureau sans image */
#define C_KEY    (g_mac ? 0x3a3a3c : 0x15241a)   /* touches du clavier */
#define C_DEEP   (g_mac ? 0x161618 : 0x0a140d)   /* fonds sombres (editeur) */
#define C_USED   (g_mac ? 0x0a84ff : 0x3ddc6a)   /* espace utilise */
#define C_SCREEN (g_mac ? 0x0a84ff : 0x1f9e4a)   /* ecran de l'icone « tout le disque » */
#define C_SUB    (g_mac ? 0xd6e8ff : 0xc8ffd8)   /* sous-titres */
#define C_BLACK  (g_mac ? 0x0b0b0c : 0x060a07)   /* fond des lecteurs */
#define C_OKKEY  (g_mac ? 0x0a84ff : 0x2f9e5a)   /* touche Valider */
static void draw_xplorer(void);
static const char *xpl_hint(void);
static void xw_desktop(void);
static void xw_look(Look *t);
static void xa_draw(void);
static void xa_input(int in);
static void xa_analyse(long long fsize);
static void xw_open_actions(int has_item);
static void xw_open_disc_actions(void);
static void xw_open_fav_actions(void);
static void xw_action(void);
static const char *xw_act_label(int i);
static void xq_open(const char *root);
static void xq_input(int in);
static void xq_draw(void);
static void xq_kb_done(int ok, const char *s);
static void xb_start(int extract);
static void xjq_start(const char *op, const char *dst, int n);
static int xm_to_batch(void);
static void xb_merge(void);
static void xb_draw_map(int x, int y, int w, int h);
static void xpl_open_path(const char *p);
static int xi_is_image(const char *name);
static int xau_is_audio(const char *name);
static void xau_open(const char *path, int back);
static void xau_input(int in);
static void xau_draw(void);
static void xi_open(const char *path, int back);
static void xi_input(int in);
static void xi_draw(void);
#define ACT_XFOUILLE 9001                         /* clavier : texte de la fouille */
static int xa_file_close(void);                  /* fermeture de l'analyse : vue a afficher ensuite */
static int xa_full_ok(void);                     /* analyse complete possible (vrai fichier) */
static int xq_has_results(void);
static int xb_busy(void);
static void xq_resume(void);
static char xw_clip[1024], xw_newname[1024];      /* presse-papiers ; nouveau nom a la copie */
#define ACT_XHEX 9002                             /* clavier : octets a ecrire (editeur hexadecimal) */
#define ACT_RENAME   9003                         /* clavier : nouveau nom (renommer) */
#define ACT_NEWFOLDER 9004                        /* clavier : nom du nouveau dossier */
#define ACT_CHMOD    9005                         /* clavier : droits en octal */
#define ACT_EDITLINE 9006                         /* clavier : ligne de l'editeur de texte */
static int xe_open(const char *path);
static const char *xe_error(void);
static void xe_input(int in);
static void xe_draw(void);
static void xe_kb_done(int ok, const char *s);
static void xw_kb_done(int ok, const char *s);
static void xw_back_to(int back, int ok, const char *op);   /* retour apres une operation ou une confirmation */
static struct { int on; long cur; unsigned char *mod; long nmod; } XH;   /* editeur hexadecimal */
static struct { int on; Uint32 t; long long size; } XFOL;                 /* suivi en direct d'un fichier */
static void xh_kb_done(int ok, const char *s);
static void xh_input(int in);
static void xh_begin(void);
static void xfol_toggle(void);
static void xc_merge(void);
static void xc_cancel(void);
static void xc_start(void);
static void xs_open_sys(void);
static void xs_open_usb(void);
int dx_net_query(const char *q, char **out, size_t *len);   /* gpu/runtime_shims.c */
static int xw_clip_cut, xw_nacts, xw_move;
static void xpl_input(int in);

static struct {
  SDL_Window *win;
  SDL_Renderer *r;
  TTF_Font *f22, *f26, *f30, *f36, *f48, *f84, *fbig;
  SDL_Texture *glow, *shade_left, *shade_bottom;
  int running;
  Look *th;                           /* couleurs et fond d'ecran */
  Look cur;
  SDL_Texture *wall; char wall_key[128];   /* fond d'ecran charge */
  int lite;                           /* dessin sans carte graphique (secours) */

  int mode;
  Choice choices[16]; int nchoices, csel;   /* menu OPTIONS */
  char ctx_title[NAME_LEN], ctx_warn[200];       /* menu OPTIONS : titre, avertissement */

  char kb_buf[1024]; int kb_row, kb_col, kb_shift, kb_action, kb_max;
  char kb_title[96];

  char toast[200]; Uint32 toast_until;
  Uint32 frame;
  float dt;                           /* duree de la derniere image, en secondes */

  Uint32 last_input;
  Uint32 boot_t0; int boot_done;      /* intro a l'ouverture */
  SDL_GameController *pads[4];
} S;

/* ------------------------------------------------------------------ */
/* Texte                                                               */
/* ------------------------------------------------------------------ */
typedef struct { char key[200]; TTF_Font *font; uint32_t color; SDL_Texture *tex; int w, h; Uint32 used; } TextCache;
static TextCache tcache[400];

/* Ecran 4K (sortie plus grande que les 1920x1080 du dessin) : chaque texte est rendu avec
   une police deux fois plus grande puis affiche a sa taille normale, donc net a l'ecran.
   Les mesures (largeurs, hauteurs) restent celles des polices normales. */
static struct { TTF_Font *lo, *hi; } HIFONT[8];
static int hidpi;
static TTF_Font *font_hi(TTF_Font *f) {
  if (!hidpi) return NULL;
  for (int i = 0; i < 8; i++) if (HIFONT[i].lo == f) return HIFONT[i].hi;
  return NULL;
}

static SDL_Texture *text_tex(TTF_Font *f, const char *s, uint32_t color, int *w, int *h) {
  if (!s || !*s) return NULL;
  TextCache *slot = NULL, *victim = NULL;
  for (size_t i = 0; i < sizeof tcache / sizeof tcache[0]; i++) {
    TextCache *c = &tcache[i];
    if (c->tex && c->font == f && c->color == color && !strcmp(c->key, s)) { slot = c; break; }
    if (!c->tex) { if (!victim || victim->tex) victim = c; continue; }
    if (!victim || (victim->tex && c->used < victim->used)) victim = c;
  }
  if (!slot) {
    slot = victim;
    if (slot->tex) SDL_DestroyTexture(slot->tex);
    slot->tex = NULL;
    SDL_Color col = { (color >> 16) & 255, (color >> 8) & 255, color & 255, 255 };
    TTF_Font *hf = font_hi(f);
    SDL_Surface *surf = TTF_RenderUTF8_Blended(hf ? hf : f, s, col);
    if (!surf) return NULL;
    slot->tex = SDL_CreateTextureFromSurface(S.r, surf);
    if (hf) { slot->w = (surf->w + 1) / 2; slot->h = (surf->h + 1) / 2; }
    else { slot->w = surf->w; slot->h = surf->h; }
    SDL_FreeSurface(surf);
    snprintf(slot->key, sizeof slot->key, "%s", s);
    slot->font = f; slot->color = color;
  }
  slot->used = S.frame;
  if (w) *w = slot->w;
  if (h) *h = slot->h;
  return slot->tex;
}

/* align : 0 gauche, 1 centre, 2 droite ; maxw > 0 : coupe avec « … » */
static int draw_text_a(TTF_Font *f, const char *s, int x, int y, uint32_t color, int align, int maxw, int alpha) {
  /* marge : remplacer un caractere par « … » peut allonger le texte de 2 octets */
  char buf[208];
  snprintf(buf, 200, "%s", s ? tr(s) : "");
  size_t bl = strlen(buf);                   /* pas de caractere coupe en deux a la fin */
  if (bl == 199) {
    size_t k = bl;
    while (k && ((unsigned char)buf[k - 1] & 0xC0) == 0x80) k--;
    if (k && (unsigned char)buf[k - 1] >= 0xC0) buf[k - 1] = 0;
  }
  int w, h;
  if (maxw > 0) {
    TTF_SizeUTF8(f, buf, &w, &h);
    while (w > maxw && strlen(buf) > 1) {
      size_t l = strlen(buf);
      char *end = buf + l - 1;
      if (l > 3 && !strcmp(end - 2, "…")) end -= 3;
      while (end > buf && ((unsigned char)*end & 0xC0) == 0x80) end--;
      strcpy(end, "…");
      TTF_SizeUTF8(f, buf, &w, &h);
    }
  }
  SDL_Texture *t = text_tex(f, buf, color, &w, &h);
  if (!t) return 0;
  if (align == 1) x -= w / 2;
  else if (align == 2) x -= w;
  SDL_SetTextureAlphaMod(t, alpha);
  SDL_Rect d = { x, y, w, h };
  SDL_RenderCopy(S.r, t, NULL, &d);
  SDL_SetTextureAlphaMod(t, 255);
  return w;
}
static int draw_text(TTF_Font *f, const char *s, int x, int y, uint32_t c, int align, int maxw) {
  return draw_text_a(f, s, x, y, c, align, maxw, 255);
}
/* Detecteur de blocage : chaque etape de la boucle principale note ou elle en est ; un
   fil a part verifie que la boucle avance et, sinon, ecrit l'etape dans le journal. */
volatile const char *dx_where = "demarrage";
static volatile Uint32 loop_ticks;
#define WHERE(s) (dx_where = (s))
static int watchdog(void *u) {
  (void)u;
  Uint32 last = loop_ticks, since = SDL_GetTicks();
  int told = 0;
  for (;;) {
    SDL_Delay(500);
    Uint32 now = SDL_GetTicks();
    if (loop_ticks != last) {
      if (told) plat_log("blocage termine apres %u s (%s)", (now - since) / 1000, (const char *)dx_where);
      last = loop_ticks; since = now; told = 0;
    } else if (!told && now - since > 5000) {
      plat_log("blocage : la boucle ne tourne plus depuis 5 s, etape : %s", (const char *)dx_where);
      told = 1;
    } else if (told == 1 && now - since > 30000) {
      plat_log("blocage : toujours bloque apres 30 s, etape : %s", (const char *)dx_where);
      told = 2;
    }
  }
  return 0;
}
static void xstream_grab(void);                  /* diffusion de l'ecran (xstream.c) */
static void xshot_check(void);
static void present(void) { WHERE("affichage de l'image (GPU)"); xstream_grab(); xshot_check(); SDL_RenderPresent(S.r); WHERE("apres affichage"); }

static int text_w(TTF_Font *f, const char *s) { int w = 0, h; TTF_SizeUTF8(f, tr(s), &w, &h); return w; }

/* ------------------------------------------------------------------ */
/* Formes et effets                                                    */
/* ------------------------------------------------------------------ */
static void set_color(uint32_t c, int a) {
  SDL_SetRenderDrawColor(S.r, (c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

/* Formes arrondies : tout est envoye en un seul appel (bien plus rapide sans
   carte graphique que des centaines de lignes et de points separes). */
static void fill_round(int x, int y, int w, int h, int rad, uint32_t c, int a) {
  if (w <= 0 || h <= 0) return;
  set_color(c, a);
  if (rad * 2 > h) rad = h / 2;
  if (rad * 2 > w) rad = w / 2;
  if (rad > 255) rad = 255;
  if (rad < 0) rad = 0;
  SDL_Rect r[1 + 2 * 255];
  int n = 0;
  r[n++] = (SDL_Rect){ x, y + rad, w, h - 2 * rad };
  for (int i = 0; i < rad; i++) {
    float dy = rad - i - 0.5f;
    int dx = (int)(rad - sqrtf((float)rad * rad - dy * dy) + 0.5f);
    r[n++] = (SDL_Rect){ x + dx, y + i, w - 2 * dx, 1 };
    r[n++] = (SDL_Rect){ x + dx, y + h - 1 - i, w - 2 * dx, 1 };
  }
  SDL_RenderFillRects(S.r, r, n);
}

static void outline_round(int x, int y, int w, int h, int rad, int thick, uint32_t c, int a) {
  enum { MAXP = 4096 };
  static SDL_Point p[MAXP];
  SDL_Rect sides[4 * 8];
  int np = 0, ns = 0;
  set_color(c, a);
  if (thick > 8) thick = 8;
  for (int t = 0; t < thick; t++) {
    int X = x - t, Y = y - t, Wd = w + 2 * t, Hd = h + 2 * t, R = rad + t;
    if (R * 2 > Hd) R = Hd / 2;
    if (R * 2 > Wd) R = Wd / 2;
    sides[ns++] = (SDL_Rect){ X + R, Y, Wd - 2 * R, 1 };
    sides[ns++] = (SDL_Rect){ X + R, Y + Hd - 1, Wd - 2 * R, 1 };
    sides[ns++] = (SDL_Rect){ X, Y + R, 1, Hd - 2 * R };
    sides[ns++] = (SDL_Rect){ X + Wd - 1, Y + R, 1, Hd - 2 * R };
    int steps = R * 2 + 2;                       /* assez de points pour un arc sans trou */
    for (int k = 0; k <= steps && R > 0; k++) {
      if (np + 4 > MAXP) { SDL_RenderDrawPoints(S.r, p, np); np = 0; }
      float ang = k * (3.14159f / 2) / steps;
      int ox = (int)(R - R * cosf(ang) + 0.5f), oy = (int)(R - R * sinf(ang) + 0.5f);
      p[np++] = (SDL_Point){ X + ox, Y + oy };
      p[np++] = (SDL_Point){ X + Wd - 1 - ox, Y + oy };
      p[np++] = (SDL_Point){ X + ox, Y + Hd - 1 - oy };
      p[np++] = (SDL_Point){ X + Wd - 1 - ox, Y + Hd - 1 - oy };
    }
  }
  SDL_RenderFillRects(S.r, sides, ns);
  if (np) SDL_RenderDrawPoints(S.r, p, np);
}

/* Halo lumineux : texture ronde degradee, dessinee en mode additif */
static SDL_Texture *make_glow_n(int n) {
  SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, n, n, 32, SDL_PIXELFORMAT_ARGB8888);
  Uint32 *px = s->pixels;
  for (int y = 0; y < n; y++)
    for (int x = 0; x < n; x++) {
      float dx = (x - n / 2 + 0.5f) / (n / 2), dy = (y - n / 2 + 0.5f) / (n / 2);
      float d = sqrtf(dx * dx + dy * dy), a = d >= 1 ? 0 : (1 - d) * (1 - d);
      px[y * (s->pitch / 4) + x] = (Uint32)(a * 255) << 24 | 0xffffff;
    }
  SDL_Texture *t = SDL_CreateTextureFromSurface(S.r, s);
  SDL_FreeSurface(s);
  SDL_SetTextureBlendMode(t, SDL_BLENDMODE_ADD);
  return t;
}
static SDL_Texture *make_glow(void) { return make_glow_n(256); }

/* Degrade d'assombrissement (gauche->droite ou bas->haut) */
static SDL_Texture *make_shade(int horizontal) {
  int n = 256;
  SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, horizontal ? n : 1, horizontal ? 1 : n, 32, SDL_PIXELFORMAT_ARGB8888);
  Uint32 *px = s->pixels;
  for (int i = 0; i < n; i++) {
    float t = (float)i / (n - 1);
    float a = horizontal ? powf(1 - t, 1.4f) * 0.92f : powf(t, 1.6f) * 0.95f;
    px[i] = (Uint32)(a * 255) << 24;
  }
  SDL_Texture *t = SDL_CreateTextureFromSurface(S.r, s);
  SDL_FreeSurface(s);
  SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
  return t;
}

static void glow(int cx, int cy, int radius, uint32_t color, int alpha) {
  SDL_SetTextureColorMod(S.glow, (color >> 16) & 255, (color >> 8) & 255, color & 255);
  SDL_SetTextureAlphaMod(S.glow, alpha);
  SDL_Rect d = { cx - radius, cy - radius, radius * 2, radius * 2 };
  SDL_RenderCopy(S.r, S.glow, NULL, &d);
}

static void toast(const char *msg) {
  snprintf(S.toast, sizeof S.toast, "%s", msg);
  S.toast_until = SDL_GetTicks() + 3000;
}

/* ------------------------------------------------------------------ */
/* Images                                                              */
/* ------------------------------------------------------------------ */
static SDL_Texture *load_tex(const char *path) {  /* charge une image */
  if (!path || !path[0]) return NULL;
  SDL_Surface *s = IMG_Load(path);
  if (!s) return NULL;
  SDL_Texture *t = SDL_CreateTextureFromSurface(S.r, s);
  SDL_FreeSurface(s);
  return t;
}

/* Fond d'ecran (dossier fonds/), charge une fois */
static SDL_Texture *wallpaper(void) {
  if (!S.th->wallpaper[0]) return NULL;
  /* image absente ou illisible (envoi depuis le PC en cours) : nouvel essai toutes les 3 s */
  static Uint32 tried;
  int same = !strcmp(S.wall_key, S.th->wallpaper);
  if (!same || (!S.wall && SDL_GetTicks() - tried > 3000)) {
    if (S.wall) SDL_DestroyTexture(S.wall);
    char path[PATH_LEN];
    snprintf(path, sizeof path, "%s/fonds/%s", plat_data_dir(), S.th->wallpaper);
    S.wall = load_tex(path);
    tried = SDL_GetTicks();
    if (!S.wall && !same) plat_log("image de fond absente ou illisible (nouvel essai toutes les 3 s) : %s", path);
    snprintf(S.wall_key, sizeof S.wall_key, "%s", S.th->wallpaper);
  }
  return S.wall;
}

/* Matiere de la fenetre (facon mica) : le fond d'ecran, reduit deux fois par le GPU
   (flou doux), est montre a travers la fenetre. Preparee une fois par image de fond :
   relire l'ecran affiche fige le pilote de la console, on ne le fait donc jamais. */
static SDL_Texture *BK_MID, *BK_SMALL;
static SDL_Texture *bk_src;
static SDL_Texture *wallpaper(void);
static int backdrop_grab(void) {
  if (S.lite || SDL_GetRenderTarget(S.r)) return 0;
  SDL_Texture *wall = wallpaper();
  if (!wall) return 0;
  if (!BK_MID) BK_MID = SDL_CreateTexture(S.r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 480, 270);
  if (!BK_SMALL) BK_SMALL = SDL_CreateTexture(S.r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 120, 68);
  if (!BK_MID || !BK_SMALL) return 0;
  if (bk_src != wall) {                          /* nouvelle image de fond : flou prepare une fois */
    int iw, ih;
    SDL_QueryTexture(wall, NULL, NULL, &iw, &ih);
    SDL_Rect src = { 0, 0, iw, ih };             /* meme cadrage que le fond affiche */
    if ((long)iw * H > (long)ih * W) { src.w = (int)((long)ih * W / H); src.x = (iw - src.w) / 2; }
    else { src.h = (int)((long)iw * H / W); src.y = (ih - src.h) / 2; }
    SDL_SetTextureBlendMode(BK_MID, SDL_BLENDMODE_NONE);
    SDL_SetTextureAlphaMod(wall, 255);
    SDL_SetRenderTarget(S.r, BK_MID);
    SDL_RenderCopy(S.r, wall, &src, NULL);
    SDL_SetRenderTarget(S.r, BK_SMALL);
    SDL_RenderCopy(S.r, BK_MID, NULL, NULL);
    SDL_SetRenderTarget(S.r, NULL);
    SDL_SetTextureBlendMode(BK_SMALL, SDL_BLENDMODE_BLEND);
    bk_src = wall;
    plat_log("verre depoli : fond prepare");
  }
  return 1;
}

/* rectangle arrondi rempli d'une texture plein ecran (coordonnees de l'ecran) */
static void tex_round(SDL_Texture *t, int x, int y, int w, int h, int rad, int alpha, uint32_t tint) {
  enum { SEG = 8 };
  SDL_Vertex v[1 + 4 * (SEG + 1)];
  int idx[3 * 4 * (SEG + 1)], n = 0, k = 0;
  if (rad * 2 > h) rad = h / 2;
  if (rad * 2 > w) rad = w / 2;
  float cxs[4] = { x + w - rad, x + rad, x + rad, x + w - rad }, cys[4] = { y + rad, y + rad, y + h - rad, y + h - rad };
  float a0[4] = { -1.5708f, 3.1416f, 1.5708f, 0 };   /* haut droit, haut gauche, bas gauche, bas droit */
  v[n].position.x = x + w / 2.0f; v[n].position.y = y + h / 2.0f; n++;
  for (int c = 0; c < 4; c++)
    for (int i = 0; i <= SEG; i++) {
      float ang = a0[c] - i * 1.5708f / SEG;
      v[n].position.x = cxs[c] + cosf(ang) * rad;
      v[n].position.y = cys[c] + sinf(ang) * rad;
      n++;
    }
  for (int i = 0; i < n; i++) {
    v[i].tex_coord.x = v[i].position.x / W;
    v[i].tex_coord.y = v[i].position.y / H;
    v[i].color.r = (tint >> 16) & 255; v[i].color.g = (tint >> 8) & 255; v[i].color.b = tint & 255;
    v[i].color.a = (Uint8)alpha;
  }
  for (int i = 1; i < n; i++) { idx[k++] = 0; idx[k++] = i; idx[k++] = i + 1 < n ? i + 1 : 1; }
  SDL_RenderGeometry(S.r, t, v, n, idx, k);
}

/* boite de dialogue facon Windows 11 (sombre) */
static void glass_panel(int x, int y, int w, int h) {
  set_color(0x000000, 110);
  SDL_Rect dim = { 0, 0, W, H };
  SDL_RenderFillRect(S.r, &dim);
  fill_round(x - 6, y + 4, w + 12, h + 14, 14, 0x000000, 70);
  fill_round(x, y, w, h, 8, C_MENU, 252);
  outline_round(x, y, w, h, 8, 1, 0xffffff, 34);
}

enum { SFX_MOVE, SFX_OK, SFX_BACK, SFX_ERROR, SFX_COUNT };
static void sfx(int id);
static void open_keyboard(const char *title, const char *initial, int action);

static const char *g_warn;                       /* avertissement sous le titre (confirmation) */
static uint32_t g_warn_col;
static void draw_list_panel(const char *title, int n, const char *(*label)(int), int sel) {
  int extra = g_warn && g_warn[0] ? 60 : 0;
  int pw = 760, ph = 120 + n * 66 + extra;
  if (text_w(S.f36, title) + 88 > pw) pw = text_w(S.f36, title) + 88;   /* le titre aussi */
  if (extra && text_w(S.f22, g_warn) + 100 > pw) pw = text_w(S.f22, g_warn) + 100;
  for (int i = 0; i < n; i++) {                  /* plus large si un choix ne tient pas */
    int need = text_w(S.f30, label(i)) + 130;
    if (need > pw) pw = need;
  }
  if (pw > W - 160) pw = W - 160;
  int px = (W - pw) / 2, py = (H - ph) / 2;
  if (ph > H - 140) { ph = H - 140; py = 70; }
  glass_panel(px, py, pw, ph);
  draw_text(S.f30, title, px + 44, py + 34, 0xffffff, 0, pw - 88);
  if (extra) {
    fill_round(px + 30, py + 84, pw - 60, 46, 8, g_warn_col, 40);
    fill_round(px + 30, py + 92, 5, 30, 2, g_warn_col, 255);
    draw_text(S.f22, g_warn, px + 50, py + 94, g_warn_col, 0, pw - 90);
  }
  int first = 0, visible = (ph - 120 - extra) / 66;
  if (sel >= visible) first = sel - visible + 1;
  for (int i = first; i < n && i - first < visible; i++) {
    int y = py + 104 + extra + (i - first) * 66;
    if (i == sel) {                              /* menu facon Windows : fond clair discret et trait vert */
      fill_round(px + 22, y - 8, pw - 44, 58, 6, 0xffffff, 24);
      fill_round(px + 24, y + 8, 5, 26, 2, S.th->accent, 255);
    }
    draw_text(S.f26, label(i), px + 52, y + 6, 0xffffff, 0, pw - 130);
  }
}

static const char *choice_label(int i) { return S.choices[i].label; }

/* Clavier a l'ecran */
static const char *const KB_LAYOUTS[L_COUNT][2][5] = {
  [L_FR] = { { "azertyuiop", "qsdfghjklm", "wxcvbn'-_.", "1234567890", "éèàçêù!?&+" },
             { "AZERTYUIOP", "QSDFGHJKLM", "WXCVBN'-_.", "1234567890", "ÉÈÀÇÊÙ!?&+" } },
  [L_EN] = { { "qwertyuiop", "asdfghjkl-", "zxcvbnm'_.", "1234567890", "!?&+()#@:/" },
             { "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM'_.", "1234567890", "!?&+()#@:/" } },
  [L_ES] = { { "qwertyuiop", "asdfghjklñ", "zxcvbnm-_.", "1234567890", "áéíóúü¿¡!?" },
             { "QWERTYUIOP", "ASDFGHJKLÑ", "ZXCVBNM-_.", "1234567890", "ÁÉÍÓÚÜ¿¡!?" } },
  [L_DE] = { { "qwertzuiop", "asdfghjkl-", "yxcvbnm'_.", "1234567890", "äöüß!?&+()" },
             { "QWERTZUIOP", "ASDFGHJKL-", "YXCVBNM'_.", "1234567890", "ÄÖÜß!?&+()" } },
  [L_IT] = { { "qwertyuiop", "asdfghjkl-", "zxcvbnm'_.", "1234567890", "àèéìòù!?&+" },
             { "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM'_.", "1234567890", "ÀÈÉÌÒÙ!?&+" } },
  [L_PT] = { { "qwertyuiop", "asdfghjklç", "zxcvbnm-_.", "1234567890", "áàâãéêíóõú" },
             { "QWERTYUIOP", "ASDFGHJKLÇ", "ZXCVBNM-_.", "1234567890", "ÁÀÂÃÉÊÍÓÕÚ" } },
};
#define KB_ROWS KB_LAYOUTS[i18n_lang()]
#define KB_SPECIAL_ROW 5
static const char *KB_SPECIAL[] = { "Maj", "Espace", "Effacer", "Valider" };

static void utf8_at(const char *s, int idx, char *out) {
  int i = 0;
  while (*s) {
    int len = 1;
    unsigned char c = (unsigned char)*s;
    if (c >= 0xF0) len = 4; else if (c >= 0xE0) len = 3; else if (c >= 0xC0) len = 2;
    if (i == idx) { memcpy(out, s, len); out[len] = 0; return; }
    s += len; i++;
  }
  out[0] = 0;
}

static void draw_keyboard(void) {
  int pw = 1200, ph = 650, px = (W - pw) / 2, py = (H - ph) / 2 - 20;
  glass_panel(px, py, pw, ph);
  draw_text(S.f36, S.kb_title, px + 44, py + 30, 0xffffff, 0, pw - 88);
  fill_round(px + 44, py + 88, pw - 88, 72, 16, 0x05070d, 255);
  outline_round(px + 44, py + 88, pw - 88, 72, 16, 2, S.th->accent, 120);
  char shown[1100];
  const char *vb = S.kb_buf;
  if (strlen(vb) > 58) vb = vb + strlen(vb) - 58;   /* ligne longue : on montre la fin (le curseur) */
  snprintf(shown, sizeof shown, "%s%s%s", vb == S.kb_buf ? "" : "…", vb, (S.frame / 30) % 2 ? "|" : "");
  draw_text(S.f36, shown, px + 66, py + 102, 0xffffff, 0, pw - 130);
  int key = 92, gap = 12, kx0 = px + (pw - (10 * key + 9 * gap)) / 2, ky0 = py + 186;
  for (int r = 0; r < 5; r++)
    for (int c = 0; c < 10; c++) {
      char ch[8];
      utf8_at(KB_ROWS[S.kb_shift][r], c, ch);
      int x = kx0 + c * (key + gap), y = ky0 + r * (64 + gap);
      int on = S.kb_row == r && S.kb_col == c;
      if (on) glow(x + key / 2, y + 32, 90, S.th->accent, 120);
      fill_round(x, y, key, 64, 14, on ? S.th->accent : C_KEY, 255);
      draw_text(S.f36, ch, x + key / 2, y + 10, on ? 0x0a0a12 : 0xffffff, 1, 0);
    }
  int y = ky0 + 5 * (64 + gap), x = kx0, total = 10 * key + 9 * gap;
  int widths[4] = { 180, total - 180 * 3 - 3 * gap, 180, 180 };
  for (int i = 0; i < 4; i++) {
    int on = S.kb_row == KB_SPECIAL_ROW && S.kb_col == i;
    uint32_t c = i == 3 ? C_OKKEY : (i == 0 && S.kb_shift ? S.th->accent2 : C_KEY);
    fill_round(x, y, widths[i], 64, 14, on ? S.th->accent : c, 255);
    draw_text(S.f26, KB_SPECIAL[i], x + widths[i] / 2, y + 18, on ? 0x0a0a12 : 0xffffff, 1, 0);
    x += widths[i] + gap;
  }
}

static void draw_toast(void) {
  if (!S.toast[0] || SDL_GetTicks() > S.toast_until) return;
  int w = text_w(S.f26, S.toast);
  int cx = W / 2;
  int x = cx - w / 2 - 34;
  fill_round(x, 120, w + 68, 64, 32, C_DEEP, 235);
  outline_round(x, 120, w + 68, 64, 32, 2, S.th->accent, 200);
  draw_text(S.f26, S.toast, cx, 137, 0xffffff, 1, 0);
}

/* Intro au demarrage : le logo s'allume lettre par lettre */
static void draw_boot(void) {
  if (S.boot_done) return;
  Uint32 el = SDL_GetTicks() - S.boot_t0;
  if (el > 1700) { S.boot_done = 1; return; }
  int a = el < 1150 ? 255 : (int)(255 * (1 - (el - 1150) / 550.0f));
  set_color(0x030408, a);
  SDL_Rect full = { 0, 0, W, H };
  SDL_RenderFillRect(S.r, &full);
  const char *word = "XPLORER", *suf = "+";  /* intro de XPLORER + */
  int ww = text_w(S.fbig, word), w5 = text_w(S.fbig, suf), x = (W - ww - w5 - 16) / 2, y = H / 2 - 90;
  if (!S.lite) glow(W / 2, H / 2 - 20, 520, S.th->accent, (int)(a * 0.45f));
  char one[2] = { 0, 0 };
  for (int i = 0; word[i]; i++) {
    one[0] = word[i];
    int t = (int)el - i * 55, la = t <= 0 ? 0 : t > 200 ? a : a * t / 200;
    if (la > 0) draw_text_a(S.fbig, one, x, y + (t < 200 ? (200 - t) / 8 : 0), 0xffffff, 0, 0, la);
    x += text_w(S.fbig, one);
  }
  int t5 = (int)el - 560;
  if (t5 > 0) {
    int a5 = t5 > 160 ? a : a * t5 / 160;
    if (!S.lite) glow(x + 16 + w5 / 2, y + 70, 160, S.th->accent, a5 / 2);
    draw_text_a(S.fbig, suf, x + 16, y, S.th->accent, 0, 0, a5);
  }
  int lw = el < 700 ? 0 : el > 1000 ? 420 : (int)(420 * (el - 700) / 300.0f);
  fill_round(W / 2 - lw / 2, y + 160, lw, 6, 3, S.th->accent2, a);
}

static void draw(void) {
  WHERE("dessin");
  xw_desktop();                                  /* fond vert, la fenetre de l'explorateur par-dessus */
  draw_xplorer();
  if (S.mode == MODE_CONTEXT) {
    g_warn = S.ctx_warn; g_warn_col = 0xffb340;
    draw_list_panel(S.ctx_title, S.nchoices, choice_label, S.csel);
    g_warn = NULL;
  }
  if (S.mode == MODE_KEYBOARD) draw_keyboard();
  draw_toast();
  draw_boot();
  present();
}

/* menu OPTIONS */
static void add_choice(const char *label, int action) {
  if (S.nchoices >= 16) return;
  snprintf(S.choices[S.nchoices].label, sizeof S.choices[0].label, "%s", label);
  S.choices[S.nchoices++].action = action;
}

/* Clavier a l'ecran : saisie du texte d'une fouille */
static void open_keyboard(const char *title, const char *initial, int action) {
  snprintf(S.kb_title, sizeof S.kb_title, "%s", title);
  snprintf(S.kb_buf, sizeof S.kb_buf, "%s", initial);
  S.kb_row = 0; S.kb_col = 0; S.kb_shift = 0; S.kb_action = action;
  S.kb_max = NAME_LEN - 1;
  S.mode = MODE_KEYBOARD;
  SDL_StartTextInput();
}

static void keyboard_done(int ok) {
  SDL_StopTextInput();
  S.mode = MODE_BROWSE;
  char *q = S.kb_buf;                            /* texte de la fouille, sans espaces autour */
  while (*q == ' ') q++;
  size_t ql = strlen(q);
  while (ql && q[ql - 1] == ' ') q[--ql] = 0;
  if (S.kb_action == ACT_XHEX) xh_kb_done(ok, q);
  else if (S.kb_action == ACT_XFOUILLE) xq_kb_done(ok, q);
  else if (S.kb_action == ACT_EDITLINE) xe_kb_done(ok, q);
  else xw_kb_done(ok, q);
}

static void kb_type(const char *t) { size_t m = S.kb_max ? (size_t)S.kb_max : NAME_LEN - 1; if (strlen(S.kb_buf) + strlen(t) < m) strcat(S.kb_buf, t); }
static void kb_backspace(void) {
  size_t l = strlen(S.kb_buf);
  if (!l) return;
  l--;
  while (l && ((unsigned char)S.kb_buf[l] & 0xC0) == 0x80) l--;
  S.kb_buf[l] = 0;
}

/* ------------------------------------------------------------------ */
/* Entrees                                                             */
/* ------------------------------------------------------------------ */
enum { IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT, IN_OK, IN_BACK, IN_MENU, IN_MOVE, IN_L1, IN_R1, IN_START, IN_VIEW, IN_L2, IN_R2,
       IN_SEARCH, IN_COUNT };

static void data_path(char *out, size_t n, const char *sub) { snprintf(out, n, "%s/%s", plat_data_dir(), sub); }

/* --- audio ------------------------------------------------------------ */
static int audio_state;                          /* 0 pas encore, 1 pret, -1 impossible */
static int audio_ready(void) {
  if (audio_state) return audio_state > 0;
  if (SDL_InitSubSystem(SDL_INIT_AUDIO) || Mix_OpenAudio(48000, AUDIO_S16SYS, 2, 2048)) {
    plat_log("audio indisponible : %s", Mix_GetError());
    audio_state = -1;
    return 0;
  }
  Mix_AllocateChannels(8);
  audio_state = 1;
  return 1;
}

/* --- sons d'interface : fabriques au premier usage ----------------------- */
static Mix_Chunk *SFXC[SFX_COUNT];
static Sint16 *SFXB[SFX_COUNT];                  /* echantillons (liberes avec le son) */
static int sfx_state;                            /* 0 pas encore, 1 prets, -1 impossibles */
static int sfx_rate, sfx_chans;

#define TAU 6.2831853f
static float osc(float *ph, float f) {           /* oscillateur : phase qui avance a la frequence f */
  *ph += TAU * f / sfx_rate;
  if (*ph >= TAU) *ph -= TAU * floorf(*ph / TAU);
  return *ph;
}
static float sq(float ph) { return ph < TAU / 2 ? 1.0f : -1.0f; }

/* duree de chaque son : deplacement, section, valider, retour, lancement, erreur, ouverture */
static const float SFX_DUR[SFX_COUNT] = { 0.035f, 0.11f, 0.11f, 0.16f };

static float sfx_sample(int id, float t, float k, float *p, float nz) {
  switch (id) {                                  /* bips nets */
  case SFX_MOVE: return sinf(osc(&p[0], 1500 - 400 * k)) * expf(-t * 90) * 0.20f;
  case SFX_OK: return sinf(osc(&p[0], k < 0.45f ? 880 : 1320)) * 0.20f * (1 - k * 0.7f);
  case SFX_BACK: return sinf(osc(&p[0], k < 0.45f ? 990 : 660)) * 0.18f * (1 - k * 0.7f);
  case SFX_ERROR: return sq(osc(&p[0], 180)) * 0.10f * (1 - k);
  }
  return 0;
}

/* fabrique un son (une fois) */
static void sfx_build(int id) {
  float dur = SFX_DUR[id];
  int n = (int)(dur * sfx_rate);
  if (n <= 0) return;
  Sint16 *buf = malloc((size_t)n * sfx_chans * sizeof(Sint16));
  if (!buf) return;
  float p[8] = { 0 };
  unsigned seed = 0x1234567u;
  for (int i = 0; i < n; i++) {
    float t = (float)i / sfx_rate, k = t / dur;
    seed = seed * 1103515245u + 12345u;
    float nz = ((seed >> 16) & 0x7fff) / 16384.0f - 1;
    float v = sfx_sample(id, t, k, p, nz);
    float atk = t < 0.003f ? t / 0.003f : 1, end = k > 0.92f ? (1 - k) / 0.08f : 1;
    int sv = (int)(v * atk * end * 32767);
    if (sv > 32767) sv = 32767;
    if (sv < -32768) sv = -32768;
    for (int c = 0; c < sfx_chans; c++) buf[i * sfx_chans + c] = (Sint16)sv;
  }
  SFXC[id] = Mix_QuickLoad_RAW((Uint8 *)buf, (Uint32)(n * sfx_chans * sizeof(Sint16)));
  if (SFXC[id]) SFXB[id] = buf; else free(buf);
}

static void sfx(int id) {
  int vol = S.th ? S.th->sfx : 0;
  if (vol <= 0 || id < 0 || id >= SFX_COUNT) return;
  if (!sfx_state) {
    sfx_state = -1;
    Uint16 fmt;
    if (!audio_ready() || !Mix_QuerySpec(&sfx_rate, &fmt, &sfx_chans) || fmt != AUDIO_S16SYS) { plat_log("sons d'interface indisponibles"); return; }
    for (int i = 0; i < SFX_COUNT; i++) sfx_build(i);
    sfx_state = 1;
  }
  if (sfx_state < 0 || !SFXC[id]) return;
  Mix_VolumeChunk(SFXC[id], vol * MIX_MAX_VOLUME / 100);
  Mix_PlayChannel(-1, SFXC[id], 0);
}

static void move_cursor(int dx, int dy) {
  if (S.mode == MODE_CONTEXT) { S.csel = (S.csel + dy + S.nchoices) % S.nchoices; return; }
  if (S.mode == MODE_KEYBOARD) {
    S.kb_row = (S.kb_row + dy + 6) % 6;
    int max = S.kb_row == KB_SPECIAL_ROW ? 4 : 10;
    if (dy && S.kb_row == KB_SPECIAL_ROW) S.kb_col = S.kb_col * 4 / 10;
    else if (dy && S.kb_row - dy == KB_SPECIAL_ROW) S.kb_col = S.kb_col * 10 / 4 + 1;
    S.kb_col = (S.kb_col + dx + max) % max;
  }
}

/* ------------------------------------------------------------------ */
/* Explorateur : les stockages de la console, leurs dossiers, et       */
/* copier / deplacer / supprimer. Le travail est fait par le bootstrap */
/* (fichier xjob) : il continue meme si l'ecran est ferme.             */
/* ------------------------------------------------------------------ */
int dx_df(const char *path, long long *avail, long long *total);
int dx_du(const char *path, long long *size, long long *files);

#define XPL_MAX_ST 12
typedef struct { char name[256], title[128], perm[12]; int dir; long long size, files, mtime; } XItem;   /* size : -1 inconnue */
#define XPL_MAX_IT 65536                         /* elements d'un dossier (tous, caches compris) */
enum { XV_LIST, XV_ACTIONS, XV_DEST, XV_CONFIRM, XV_PROGRESS, XV_FILE, XV_FOUILLE, XV_IMAGE, XV_EDIT, XV_AUDIO };
static struct {
  int inited, view, focus;                       /* focus : 0 stockages, 1 contenu */
  int nst, st_sel;
  struct { char path[64], name[64]; long long avail, total; } st[XPL_MAX_ST];
  char path[1024];                               /* dossier ouvert (chemin console) */
  int nit, sel, top;
  XItem *it;
  int act_sel, dest_sel, conf_sel, ndest;
  char src[1024], op[16], dst_dir[1024];
  Uint32 poll_t, started;
  char pstate[160], pfile[256];
  long long pdone, ptotal, pspeed;
  int pfiles, pend;
  int fav_on, fav_sel;                          /* ecran Ce PC : un favori est choisi */
  char conf_op[16], conf_why[200];             /* operation en attente de confirmation */
  int conf_level, conf_step, conf_back, prog_back;
} XS;

/* ===== selection multiple : R1 coche / decoche, L1 tout / rien ; les operations s'enchainent ===== */
#define XM_MAX 2048
static struct { char dir[1024]; int n; char (*name)[256]; } XM;          /* elements coches (dans XM.dir) */
static struct { int n, cut; char (*path)[1024]; } XCB;                    /* presse-papiers de plusieurs elements */
static struct { int active, shown, n, i, starting; char op[16], dst[1024]; char (*src)[1024]; char (*nn)[256]; } XJQ;   /* file d'operations */
static int xm_alloc(void) {
  if (!XM.name) XM.name = calloc(XM_MAX, sizeof *XM.name);
  if (!XCB.path) XCB.path = calloc(XM_MAX, sizeof *XCB.path);
  if (!XJQ.src) XJQ.src = calloc(XM_MAX, sizeof *XJQ.src);
  if (!XJQ.nn) XJQ.nn = calloc(XM_MAX, sizeof *XJQ.nn);
  return XM.name && XCB.path && XJQ.src && XJQ.nn ? 0 : -1;
}
static int xm_count(void) { return XM.n && !strcmp(XM.dir, XS.path) ? XM.n : 0; }
static int xm_find(const char *nm) { for (int i = 0; i < XM.n; i++) if (!strcmp(XM.name[i], nm)) return i; return -1; }
static int xm_is(const char *nm) { return xm_count() && xm_find(nm) >= 0; }
static void xm_clear(void) { XM.n = 0; }
static void xm_toggle(const char *nm) {
  if (xm_alloc()) return;
  if (strcmp(XM.dir, XS.path)) { XM.n = 0; snprintf(XM.dir, sizeof XM.dir, "%s", XS.path); }
  int i = xm_find(nm);
  if (i >= 0) { snprintf(XM.name[i], sizeof XM.name[0], "%s", XM.name[XM.n - 1]); XM.n--; }
  else if (XM.n < XM_MAX) snprintf(XM.name[XM.n++], sizeof XM.name[0], "%s", nm);
}

static void xpl_full(char *out, size_t n, const char *p) { snprintf(out, n, "%s%s", plat_root(), p[0] ? p : "/"); }   /* "" : racine */
static int xpl_is_mounted(const char *p) {       /* un disque est bien branche (pas le dossier vide) */
  char a[300], b[300];
  struct stat sa, sb;
  xpl_full(a, sizeof a, p);
  xpl_full(b, sizeof b, "/mnt");
  if (stat(a, &sa) || !S_ISDIR(sa.st_mode)) return 0;
  if (stat(b, &sb)) return 1;
  return sa.st_dev != sb.st_dev;
}
typedef struct { int nst; struct { char path[64], name[64]; long long avail, total; } st[XPL_MAX_ST]; } XStore;
static XStore xpl_new;                           /* resultat du fil de fond */
static SDL_atomic_t xpl_busy, xpl_ready;
static void xpl_storages_now(XStore *o);
static int xpl_storages_thread(void *u) {
  (void)u;
  xpl_storages_now(&xpl_new);
  SDL_AtomicSet(&xpl_ready, 1);
  SDL_AtomicSet(&xpl_busy, 0);
  return 0;
}
/* espace libre relu sans bloquer l'ecran (le service des dossiers peut prendre 0,3 s) */
static void xpl_storages(void) {
  if (SDL_AtomicGet(&xpl_busy)) return;
  SDL_AtomicSet(&xpl_busy, 1);
  SDL_Thread *t = SDL_CreateThread(xpl_storages_thread, "xpl", NULL);
  if (t) SDL_DetachThread(t);
  else xpl_storages_thread(NULL);
}
static int xhp_pending;                           /* un branchement a ete vu : annoncer les changements */
static void xpl_list(void);
static void toast(const char *msg);
static void xpl_storages_take(void) {
  if (!SDL_AtomicGet(&xpl_ready)) return;
  SDL_AtomicSet(&xpl_ready, 0);
  if (xhp_pending) {                             /* ce qui arrive et ce qui part, comme un PC */
    xhp_pending = 0;
    char msg[200] = "";
    for (int i = 0; i < xpl_new.nst; i++) {
      int was = 0;
      for (int k = 0; k < XS.nst; k++) was |= !strcmp(XS.st[k].path, xpl_new.st[i].path);
      if (!was && xpl_new.st[i].path[0]) { snprintf(msg, sizeof msg, tr("Branché : %s"), xpl_new.st[i].name); plat_log("xplorer : branche %s", xpl_new.st[i].path); }
    }
    for (int k = 0; k < XS.nst; k++) {
      int now = 0;
      for (int i = 0; i < xpl_new.nst; i++) now |= !strcmp(XS.st[k].path, xpl_new.st[i].path);
      if (now || !XS.st[k].path[0]) continue;
      snprintf(msg, sizeof msg, tr("Retiré : %s"), XS.st[k].name);
      plat_log("xplorer : retire %s", XS.st[k].path);
      size_t l = strlen(XS.st[k].path);
      if (XS.focus && !strncmp(XS.path, XS.st[k].path, l) && (XS.path[l] == '/' || !XS.path[l])) {
        XS.path[0] = 0;                          /* on etait dedans : retour aux stockages */
        XS.focus = 0;
        XS.sel = XS.top = 0;
      }
    }
    if (msg[0]) { toast(msg); sfx(SFX_MOVE); }
  }
  char cur[64];
  snprintf(cur, sizeof cur, "%s", XS.st_sel >= 0 && XS.st_sel < XS.nst ? XS.st[XS.st_sel].path : "");
  XS.nst = xpl_new.nst;
  memcpy(XS.st, xpl_new.st, sizeof XS.st);
  for (int i = 0; i < XS.nst; i++) if (!strcmp(XS.st[i].path, cur)) XS.st_sel = i;   /* la selection suit son stockage */
  if (XS.st_sel >= XS.nst) XS.st_sel = XS.nst - 1;
  if (XS.st_sel < 0) XS.st_sel = 0;
}
/* surveillance des ports USB : le bootstrap donne une empreinte de ce qui est branche */
static SDL_atomic_t xhp_busy, xhp_changed;
static char xhp_sig[2048];
static Uint32 xhp_t;
static int xhp_thread(void *u) {
  (void)u;
  char *txt = NULL;
  size_t len = 0;
  if (!dx_net_query("?usbsig", &txt, &len) && txt && len) {
    if (strcmp(txt, xhp_sig)) {
      int first = !xhp_sig[0];
      snprintf(xhp_sig, sizeof xhp_sig, "%s", txt);
      if (!first) SDL_AtomicSet(&xhp_changed, 1);
    }
  }
  free(txt);
  SDL_AtomicSet(&xhp_busy, 0);
  return 0;
}
static void xpl_hotplug(void) {
  if (SDL_AtomicGet(&xhp_changed) && !SDL_AtomicGet(&xpl_busy)) {
    SDL_AtomicSet(&xhp_changed, 0);
    xhp_pending = 1;
    xpl_storages();
  }
  if (SDL_GetTicks() - xhp_t < 1500 || SDL_AtomicGet(&xhp_busy)) return;
  xhp_t = SDL_GetTicks();
  SDL_AtomicSet(&xhp_busy, 1);
  SDL_Thread *t = SDL_CreateThread(xhp_thread, "xhp", NULL);
  if (t) SDL_DetachThread(t);
  else SDL_AtomicSet(&xhp_busy, 0);
}
static void xpl_storages_now(XStore *o) {
#define XS (*o)
  XS.nst = 0;
  snprintf(XS.st[XS.nst].path, 64, "%s", "");    /* tout le disque, comme en FTP */
  snprintf(XS.st[XS.nst].name, 64, "%s", tr("Console (tout le disque)"));
  XS.nst++;
  struct { const char *p; const char *n; } fixed = { "/data", "Data" };
  snprintf(XS.st[XS.nst].path, 64, "%s", fixed.p);
  snprintf(XS.st[XS.nst].name, 64, "%s", tr(fixed.n));
  XS.nst++;
  for (int k = 0; k < 2; k++)
    for (int i = 0; i < 8 && XS.nst < XPL_MAX_ST; i++) {
      char p[64];
      snprintf(p, sizeof p, k ? "/mnt/ext%d" : "/mnt/usb%d", i);
      if (!xpl_is_mounted(p)) continue;
      snprintf(XS.st[XS.nst].path, 64, "%s", p);
      if (k) snprintf(XS.st[XS.nst].name, 64, tr("Stockage étendu %d"), i);
      else snprintf(XS.st[XS.nst].name, 64, tr("Disque USB %d"), i + 1);
      XS.nst++;
    }
  if (XS.nst < XPL_MAX_ST) {                     /* telephone en transfert de fichiers (MTP, lu par le bootstrap) */
    char *txt = NULL;
    size_t len = 0;
    if (!dx_net_query("?mtp", &txt, &len) && txt && len > 1) {
      txt[strcspn(txt, "\n")] = 0;
      char nm[256];
      snprintf(nm, sizeof nm, tr("Téléphone : %s"), txt);
      snprintf(XS.st[XS.nst].path, 64, "%s", "/mtp");
      snprintf(XS.st[XS.nst].name, 64, "%s", nm);
      XS.nst++;
    }
    free(txt);
  }
  if (XS.nst < XPL_MAX_ST) {                     /* PC du reseau local (XPLORER PC lance sur le PC) */
    char *txt = NULL;
    size_t len = 0;
    if (!dx_net_query("?pc", &txt, &len) && txt && len > 1) {
      txt[strcspn(txt, "\n")] = 0;
      char nm[256];
      if (!strcmp(txt, "?")) snprintf(nm, sizeof nm, "%s", tr("PC : à accepter (tape OUI sur le PC)"));
      else snprintf(nm, sizeof nm, tr("PC : %s"), txt);
      snprintf(XS.st[XS.nst].path, 64, "%s", "/pc");
      snprintf(XS.st[XS.nst].name, 64, "%s", nm);
      XS.nst++;
    }
    free(txt);
  }
  if (XS.nst < XPL_MAX_ST) {                     /* lecteur de disques : nom du jeu si un disque est la */
    snprintf(XS.st[XS.nst].path, 64, "%s", "/mnt/disc");
    snprintf(XS.st[XS.nst].name, 64, "%s", tr("Lecteur de disques (vide)"));
    if (xpl_is_mounted("/mnt/disc")) {
      char app[300], id[64] = "", title[200] = "";
      xpl_full(app, sizeof app, "/mnt/disc/app");
      DIR *d = opendir(app);
      struct dirent *e;
      while (d && (e = readdir(d)) && !id[0]) if (e->d_name[0] != '.') snprintf(id, sizeof id, "%s", e->d_name);
      if (d) closedir(d);
      if (id[0]) {                               /* le titre, si le jeu est installe */
        char inst[300];
        snprintf(inst, sizeof inst, "/user/app/%s", id);
        xpl_full(app, sizeof app, inst);
        if (scan_folder_title(app, title, sizeof title)) title[0] = 0;
      }
      char nm[256];
      snprintf(nm, sizeof nm, tr("Disque : %s"), title[0] ? title : id[0] ? id : tr("Lecteur de disques"));
      snprintf(XS.st[XS.nst].name, 64, "%s", nm);
    }
    XS.nst++;
  }
  for (int i = 0; i < XS.nst; i++) {
    char f[300];
    if (!XS.st[i].path[0]) { XS.st[i].avail = XS.st[i].total = -1; continue; }   /* racine : pas un disque a elle seule */
    xpl_full(f, sizeof f, XS.st[i].path);
    if (dx_df(f, &XS.st[i].avail, &XS.st[i].total)) XS.st[i].avail = XS.st[i].total = -1;
  }
  {
    char lg[400] = "";
    for (int i = 0; i < XS.nst; i++) {
      size_t l = strlen(lg);
      snprintf(lg + l, sizeof lg - l, " %s (%lld Mo libres)", XS.st[i].path, XS.st[i].avail >= 0 ? XS.st[i].avail >> 20 : -1);
    }
    plat_log("xplorer : stockages%s", lg);
  }
#undef XS
}
static int xpl_cmp(const void *a, const void *b) {
  const XItem *x = a, *y = b;
  if (x->dir != y->dir) return y->dir - x->dir;  /* dossiers d'abord */
  return strcasecmp(x->name, y->name);
}
static void xpl_list(void) {
  Uint64 t0 = SDL_GetPerformanceCounter();
  if (!XS.it) XS.it = calloc(XPL_MAX_IT, sizeof *XS.it);
  XS.nit = 0;
  if (!XS.it) return;
  char f[1100];
  xpl_full(f, sizeof f, XS.path);
  DIR *d = opendir(f);
  struct dirent *e;
  while (d && (e = readdir(d)) && XS.nit < XPL_MAX_IT) {
    if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
    XItem *t = &XS.it[XS.nit];
    snprintf(t->name, sizeof t->name, "%s", e->d_name);
    char c[1400];
    snprintf(c, sizeof c, "%s/%s", f, e->d_name);
    struct stat st;
    t->dir = e->d_type == DT_DIR;
    t->size = t->files = -1;
    t->mtime = 0;
    t->title[0] = t->perm[0] = 0;
    if (!xlstat(c, &st)) {                         /* type et droits, comme en FTP (drwxr-xr-x, crw-rw-rw-...) */
      mode_t m = st.st_mode;
      if (S_ISLNK(m) && !xstat(c, &st)) m = st.st_mode | 0;   /* lien : on suit la cible */
      t->mtime = st.st_mtime;
      char *q = t->perm;
      *q++ = S_ISDIR(m) ? 'd' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b' : S_ISLNK(m) ? 'l' : S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '-';
      for (int k = 8; k >= 0; k--) *q++ = (m >> k) & 1 ? "xwr"[k % 3] : '-';
      *q = 0;
      if (!t->dir) {
        t->dir = S_ISDIR(m);
        t->size = t->dir ? -1 : (S_ISCHR(m) || S_ISBLK(m)) ? -4 : st.st_size;   /* -4 : peripherique */
      }
    }
    if (t->dir && (!strncmp(f, "/mtp", 4) || !strncmp(f, "/pc/", 4) || scan_folder_title(c, t->title, sizeof t->title))) t->title[0] = 0;   /* un jeu : son vrai nom */
    XS.nit++;
  }
  if (d) closedir(d);
  qsort(XS.it, XS.nit, sizeof *XS.it, xpl_cmp);
  int games = 0;
  for (int i = 0; i < XS.nit; i++) games += XS.it[i].title[0] != 0;
  plat_log("xplorer : %s, %d elements dont %d jeux, debut : %s %s %s (%.0f ms)", XS.path, XS.nit, games,
           XS.nit > 0 ? XS.it[0].name : "-", XS.nit > 1 ? XS.it[1].name : "-", XS.nit > 2 ? XS.it[2].name : "-",
           (SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency());
  if (XS.sel >= XS.nit) XS.sel = XS.nit - 1;
  if (XS.sel < 0) XS.sel = 0;
}
static void xpl_size_str(long long b, char *out, size_t n) {
  if (b < 0) snprintf(out, n, "—");
  else if (b >= 1000LL * 1000 * 1000) snprintf(out, n, "%.1f Go", b / 1e9);
  else if (b >= 1000LL * 1000) snprintf(out, n, "%.0f Mo", b / 1e6);
  else if (b >= 1000) snprintf(out, n, "%.0f Ko", b / 1e3);
  else snprintf(out, n, "%lld o", b);
}
static int xpl_storage_of(const char *p) {       /* stockage qui contient ce chemin */
  for (int i = 0; i < XS.nst; i++) {
    size_t l = strlen(XS.st[i].path);
    if (l && !strncmp(p, XS.st[i].path, l) && (p[l] == '/' || !p[l])) return i;
  }
  return -1;
}
static void toast(const char *msg);
static void xpl_open_storage(int i) {
  if (!strcmp(XS.st[i].path, "/mnt/disc") && !xpl_is_mounted("/mnt/disc")) { toast(tr("Aucun disque dans le lecteur")); return; }
  XS.st_sel = i;
  snprintf(XS.path, sizeof XS.path, "%s", XS.st[i].path);
  XS.sel = XS.top = 0;
  XS.focus = 1;
  xpl_list();
}
/* ===== favoris : dossiers epingles dans le volet de gauche (fichier favoris.txt) ===== */
#define XFAV_MAX 12
static struct { char path[XFAV_MAX][1024]; int n, loaded; } XFAV;
static void xfav_load(void) {
  if (XFAV.loaded) return;
  XFAV.loaded = 1;
  char p[PATH_LEN];
  data_path(p, sizeof p, "favoris.txt");
  FILE *f = fopen(p, "r");
  if (!f) return;
  char l[1100];
  while (XFAV.n < XFAV_MAX && fgets(l, sizeof l, f)) {
    l[strcspn(l, "\r\n")] = 0;
    if (l[0] == '/') snprintf(XFAV.path[XFAV.n++], sizeof XFAV.path[0], "%s", l);
  }
  fclose(f);
}
static void xfav_save(void) {
  char p[PATH_LEN], t[PATH_LEN + 8];
  data_path(p, sizeof p, "favoris.txt");
  snprintf(t, sizeof t, "%s.tmp", p);
  FILE *f = fopen(t, "w");
  if (!f) { toast(tr("Enregistrement impossible")); return; }
  for (int i = 0; i < XFAV.n; i++) fprintf(f, "%s\n", XFAV.path[i]);
  fclose(f);
  rename(t, p);
}
static int xfav_find(const char *path) {
  xfav_load();
  for (int i = 0; i < XFAV.n; i++) if (!strcmp(XFAV.path[i], path)) return i;
  return -1;
}
static const char *xfav_name(int i) {
  const char *b = strrchr(XFAV.path[i], '/');
  return b && b[1] ? b + 1 : XFAV.path[i];
}
static void xfav_toggle(const char *path) {
  if (!path || path[0] != '/') return;
  int i = xfav_find(path);
  if (i >= 0) {
    memmove(XFAV.path[i], XFAV.path[i + 1], (size_t)(XFAV.n - i - 1) * sizeof XFAV.path[0]);
    XFAV.n--;
    toast(tr("Retiré des favoris"));
  } else {
    if (XFAV.n >= XFAV_MAX) { toast(tr("12 favoris au maximum")); return; }
    snprintf(XFAV.path[XFAV.n++], sizeof XFAV.path[0], "%s", path);
    toast(tr("Ajouté aux favoris"));
  }
  if (XS.fav_sel >= XFAV.n) XS.fav_sel = XFAV.n - 1;
  if (XS.fav_sel < 0) XS.fav_sel = 0;
  if (!XFAV.n) XS.fav_on = 0;
  xfav_save();
  plat_log("xplorer : favoris %s %s (%d)", i >= 0 ? "-" : "+", path, XFAV.n);
}
static void xfav_open(int i) {
  if (i < 0 || i >= XFAV.n) return;
  snprintf(XS.path, sizeof XS.path, "%s", XFAV.path[i]);
  int si = xpl_storage_of(XS.path);
  XS.st_sel = si >= 0 ? si : 0;                  /* ○ remonte jusqu'a ce stockage */
  XS.sel = XS.top = 0;
  XS.focus = 1;
  XS.fav_on = 0;
  xpl_list();
}
static void xpl_init(void) {
  xfav_load();
  xpl_hotplug();
  xpl_storages_take();
  if (XS.inited) return;
  XS.inited = 1;
  xpl_storages();
}
/* zones sensibles de la console. 2 : essentiel (elle peut ne plus demarrer), 1 : important
   (jeux, sauvegardes, jailbreak), 0 : rien de particulier */
static int xw_under(const char *p, const char *root) {
  size_t l = strlen(root);
  return !strncmp(p, root, l) && (p[l] == '/' || !p[l]);
}
static int xw_risk(const char *p, const char **why) {
  static const char *const R2[] = { "/system", "/system_ex", "/system_data", "/system_tmp", "/preinst", "/preinst2", "/update",
                                    "/dev", "/usr", "/proc", "/user/system", "/user/home", "/mnt/sandbox" };
  if (!p || !p[0] || !strcmp(p, "/")) { *why = "La racine de la console : tout le système en dépend"; return 2; }
  for (size_t i = 0; i < sizeof R2 / sizeof *R2; i++)
    if (xw_under(p, R2[i])) { *why = "Zone système : la console peut ne plus démarrer"; return 2; }
  int depth = 0;
  for (const char *c = p; *c; c++) depth += *c == '/';
  if (depth == 1 || (xw_under(p, "/mnt") && depth == 2)) { *why = "Un disque ou un dossier racine entier"; return 2; }
  if (xw_under(p, "/user/app") || xw_under(p, "/user/patch") || xw_under(p, "/user/addcont") || xw_under(p, "/user/appmeta"))
    { *why = "Jeux et applications installés : ils peuvent ne plus se lancer"; return 1; }
  if (xw_under(p, "/user/savedata") || xw_under(p, "/user/license"))
    { *why = "Sauvegardes et licences : elles peuvent être perdues"; return 1; }
  if (xw_under(p, "/user")) { *why = "Données de la console"; return 1; }
  if (xw_under(p, "/data/etaHEN") || xw_under(p, "/data/payloads"))
    { *why = "Jailbreak et ses payloads : le jailbreak peut ne plus marcher"; return 1; }
  return 0;
}
static int xw_job_risk(const char *op, const char **why) {
  int lvl = 0;
  const char *w = "";
  char t[2400];
  const char *base = strrchr(XS.src, '/') ? strrchr(XS.src, '/') + 1 : XS.src;
#define XW_CHK(path) do { const char *ww = ""; int l = xw_risk(path, &ww); if (l > lvl) { lvl = l; w = ww; } } while (0)
  if (!strcmp(op, "delete") || !strcmp(op, "move") || !strcmp(op, "rename") || !strcmp(op, "chmod") ||
      !strcmp(op, "patch") || !strcmp(op, "write") || !strcmp(op, "mount")) XW_CHK(XS.src);
  if (!strcmp(op, "rename")) XW_CHK(xw_newname);
  if (!strcmp(op, "move") || !strcmp(op, "copy")) { snprintf(t, sizeof t, "%s/%s", strcmp(XS.dst_dir, "/") ? XS.dst_dir : "", xw_newname[0] ? xw_newname : base); XW_CHK(t); }
  if (!strcmp(op, "mkdir")) { snprintf(t, sizeof t, "%s/%s", strcmp(XS.dst_dir, "/") ? XS.dst_dir : "", xw_newname); XW_CHK(t); }
  if (!strcmp(op, "extract")) XW_CHK(XS.dst_dir);
#undef XW_CHK
  if (!strcmp(op, "mount") && lvl < 1) { lvl = 1; w = "Le disque passe en écriture : tous ses fichiers deviennent modifiables"; }
  *why = w;
  return lvl;
}
static void xpl_job_now(const char *op);
/* toute operation qui modifie quelque chose passe ici : zone sensible -> confirmation (deux fois
   si la console peut ne plus demarrer), sinon elle part tout de suite. Supprimer demande toujours. */
static void xpl_job(const char *op) {
  if (!XJQ.starting) { XJQ.active = 0; XJQ.shown = 0; }   /* operation seule : pas de file */
  {                                              /* telephone : copier, deplacer, supprimer, renommer, nouveau dossier */
    int ms = xw_under(XS.src, "/mtp"), md = xw_under(XS.dst_dir, "/mtp");
    int ok = !strcmp(op, "copy") || !strcmp(op, "move") || !strcmp(op, "delete") || !strcmp(op, "rename") || !strcmp(op, "mkdir");
    if ((ms || md) && !ok) { toast(tr("Pas possible sur un téléphone")); return; }
    if (ms && md && (!strcmp(op, "copy") || !strcmp(op, "move"))) { toast(tr("D'un dossier du téléphone à un autre : pas pris en charge")); return; }
    int ps = xw_under(XS.src, "/pc"), pd = xw_under(XS.dst_dir, "/pc");
    if ((ps || pd) && !ok) { toast(tr("Pas possible sur le PC")); return; }
    if (ps && pd && (!strcmp(op, "copy") || !strcmp(op, "move"))) { toast(tr("D'un dossier du PC à un autre : fais-le sur le PC")); return; }
  }
  const char *why = "";
  int lvl = xw_job_risk(op, &why);
  int back = XS.view == XV_EDIT || XS.view == XV_FILE ? XS.view : XV_LIST;
  if (!lvl && strcmp(op, "delete")) { XS.prog_back = back; xpl_job_now(op); return; }
  snprintf(XS.conf_op, sizeof XS.conf_op, "%s", op);
  snprintf(XS.conf_why, sizeof XS.conf_why, "%s", why);
  XS.conf_level = lvl; XS.conf_step = 0; XS.conf_sel = 0; XS.conf_back = back;
  XS.view = XV_CONFIRM;
  if (lvl) plat_log("xplorer : confirmation demandee (%s %s, niveau %d)", op, XS.src, lvl);
}
static void xpl_job_now(const char *op) {
  char tp[PATH_LEN], jp[PATH_LEN], pp[PATH_LEN];
  data_path(tp, sizeof tp, "xjob.tmp");
  data_path(jp, sizeof jp, "xjob");
  data_path(pp, sizeof pp, "cache/xprog");
  remove(pp);                                    /* l'etat precedent ne compte plus */
  FILE *f = fopen(tp, "w");
  if (!f) { toast("Impossible de lancer l'opération"); XS.view = XV_LIST; return; }
  fprintf(f, "%s\n%s\n%s\n%s\n", op, XS.src, XS.dst_dir, xw_newname);   /* 4e ligne : nom a donner (copie en double) */
  xw_newname[0] = 0;
  fclose(f);
  rename(tp, jp);
  snprintf(XS.op, sizeof XS.op, "%s", op);
  XS.view = XV_PROGRESS;
  XS.pend = 0;
  XS.pstate[0] = XS.pfile[0] = 0;
  XS.pdone = XS.ptotal = XS.pspeed = 0;
  XS.pfiles = 0;
  XS.started = SDL_GetTicks();
  XS.poll_t = 0;
  plat_log("xplorer : %s %s -> %s", op, XS.src, XS.dst_dir[0] ? XS.dst_dir : "-");
}
static void xpl_poll(void) {
  if (SDL_GetTicks() - XS.poll_t < 250) return;
  XS.poll_t = SDL_GetTicks();
  char pp[PATH_LEN];
  data_path(pp, sizeof pp, "cache/xprog");
  FILE *f = fopen(pp, "r");
  if (!f) return;
  char l[6][300] = { { 0 } };
  for (int i = 0; i < 6 && fgets(l[i], sizeof l[i], f); i++) l[i][strcspn(l[i], "\r\n")] = 0;
  fclose(f);
  snprintf(XS.pstate, sizeof XS.pstate, "%s", l[0]);
  XS.pdone = atoll(l[1]); XS.ptotal = atoll(l[2]); XS.pspeed = atoll(l[3]); XS.pfiles = atoi(l[4]);
  snprintf(XS.pfile, sizeof XS.pfile, "%s", l[5]);
  if (!XS.pend && (!strcmp(l[0], "fini") || !strcmp(l[0], "annule") || !strncmp(l[0], "erreur", 6))) {
    if (XJQ.active) {                             /* file : element suivant, ou fin (erreur / annulation : on s'arrete) */
      if (!strcmp(l[0], "fini") && XJQ.i + 1 < XJQ.n) {
        XJQ.i++;
        snprintf(XS.src, sizeof XS.src, "%s", XJQ.src[XJQ.i]);
        snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s", XJQ.dst);
        snprintf(xw_newname, sizeof xw_newname, "%s", XJQ.nn[XJQ.i]);
        xpl_job_now(XJQ.op);
        return;
      }
      XJQ.active = 0;
      if (!strcmp(l[0], "fini")) {
        xm_clear();
        if (XCB.n && XCB.cut && !strcmp(XJQ.op, "move")) { XCB.n = 0; xw_clip[0] = 0; }   /* couper : une seule fois */
      }
    }
    XS.pend = 1;
    sfx(strcmp(l[0], "fini") ? SFX_ERROR : SFX_OK);
    xpl_storages();                              /* espace libre a jour (en fond) */
    Uint64 t0 = SDL_GetPerformanceCounter();
    if (XS.focus) xpl_list();
    double ms = (SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency();
    if (ms > 30) plat_log("lenteur : xplorer, liste en %.0f ms", ms);
  }
}

/* taille de l'element choisi : calculee en fond (un gros jeu = des milliers de fichiers) */
static struct { char path[1100], want[1100]; long long size, files; SDL_atomic_t busy, ready; Uint32 sel_t; int sel_i; } XDU;
static int xpl_du_thread(void *u) {
  (void)u;
  char full[1200];
  xpl_full(full, sizeof full, XDU.path);
  const char *q = XDU.path;                      /* le bootstrap lit le vrai chemin */
  if (dx_du(q, &XDU.size, &XDU.files)) XDU.size = XDU.files = -1;
  SDL_AtomicSet(&XDU.ready, 1);
  SDL_AtomicSet(&XDU.busy, 0);
  return 0;
}
static void xpl_du_tick(void) {
  if (SDL_AtomicGet(&XDU.ready)) {               /* resultat : range dans l'element correspondant */
    SDL_AtomicSet(&XDU.ready, 0);
    plat_log("xplorer : taille de %s : %lld Mo, %lld fichiers", XDU.path, XDU.size >= 0 ? XDU.size >> 20 : -1, XDU.files);
    for (int i = 0; i < XS.nit; i++) {
      char p[1100];
      snprintf(p, sizeof p, "%s/%s", XS.path, XS.it[i].name);
      if (!strcmp(p, XDU.path)) { XS.it[i].size = XDU.size < 0 ? -2 : XDU.size; XS.it[i].files = XDU.files; }
    }
  }
  if (!XS.focus || !XS.nit || XS.sel >= XS.nit) return;
  /* telephone : pas de taille automatique (parcourir tout le stockage par l'USB occuperait la
     connexion de longues minutes : plus moyen d'ouvrir un dossier pendant ce temps) */
  if (!strncmp(XS.path, "/mtp", 4) && (XS.path[4] == '/' || !XS.path[4])) return;
  if (XDU.sel_i != XS.sel) { XDU.sel_i = XS.sel; XDU.sel_t = SDL_GetTicks(); return; }
  XItem *t = &XS.it[XS.sel];
  if (!t->dir || t->size != -1 || SDL_GetTicks() - XDU.sel_t < 300 || SDL_AtomicGet(&XDU.busy)) return;
  snprintf(XDU.path, sizeof XDU.path, "%s/%s", XS.path, t->name);
  SDL_AtomicSet(&XDU.busy, 1);
  t->size = -3;                                  /* en cours */
  SDL_Thread *th = SDL_CreateThread(xpl_du_thread, "xdu", NULL);
  if (th) SDL_DetachThread(th);
  else { SDL_AtomicSet(&XDU.busy, 0); t->size = -2; }
}
static const char *xpl_conf_label(int i) {
  int del = !strcmp(XS.conf_op, "delete");
  if (!i) return tr(del ? "Non, garder" : "Non, annuler");
  if (XS.conf_level == 2 && XS.conf_step == 0) return tr("Je comprends le risque, continuer");
  return tr(del ? "Oui, supprimer pour de bon" : "Oui, continuer");
}

/* XPLORER + : copie ou deplacement vers une cle USB, le stockage interne (/data) ou le stockage
   etendu, au choix dans le meme dossier ou a la racine du disque. Disque absent : il est signale. */
#define XW_MAXD (2 * XPL_MAX_ST + 2)
static char xw_dest_dir[XW_MAXD][1024];
static char xw_dest_lbl[XW_MAXD][220];
static int xw_ndest;
static const char *xw_dest_label(int i) { return xw_dest_lbl[i]; }
static void xw_dest_add(int st, const char *dir, int is_root) {
  if (xw_ndest >= XW_MAXD) return;
  char fr[32], warn[96] = "";
  xpl_size_str(XS.st[st].avail, fr, sizeof fr);
  long long need = XS.sel < XS.nit ? XS.it[XS.sel].size : -1;
  if (need >= 0 && XS.st[st].avail >= 0 && need > XS.st[st].avail) snprintf(warn, sizeof warn, "  ·  %s", tr("pas assez de place"));
  snprintf(xw_dest_dir[xw_ndest], sizeof xw_dest_dir[0], "%s", dir);
  snprintf(xw_dest_lbl[xw_ndest], sizeof xw_dest_lbl[0], "%s  ›  %s%s  ·  %s %s%s", XS.st[st].name, dir,
           is_root ? tr("  (racine)") : "", fr, tr("libres"), warn);
  xw_ndest++;
}
static void xpl_open_dest(void) {
  {                                              /* disques branches ou retires depuis : liste a jour */
    static XStore now;
    xpl_storages_now(&now);
    XS.nst = now.nst;
    memcpy(XS.st, now.st, sizeof XS.st);
    if (XS.st_sel >= XS.nst) XS.st_sel = XS.nst ? XS.nst - 1 : 0;
  }
  int si = xpl_storage_of(XS.src);
  const char *slash = strrchr(XS.src, '/');
  char parent[1024];
  snprintf(parent, sizeof parent, "%.*s", (int)(slash - XS.src), XS.src);
  if (!parent[0]) snprintf(parent, sizeof parent, "/");
  const char *rel = si >= 0 ? parent + strlen(XS.st[si].path) : "";
  xw_ndest = 0;
  static const char *const KIND[3] = { "/mnt/usb", "/mnt/ext", "/data" };   /* USB, etendu, interne */
  int seen[3] = { 0, 0, 0 };
  for (int k = 0; k < 3; k++)
    for (int i = 0; i < XS.nst; i++) {
      if (strncmp(XS.st[i].path, KIND[k], strlen(KIND[k]))) continue;
      seen[k] = 1;
      char same[1024];
      snprintf(same, sizeof same, "%s%s", XS.st[i].path, rel);
      if (i != si && rel[0] && (si < 0 || (strcmp(XS.st[si].path, "/mtp") && strcmp(XS.st[si].path, "/pc")))) xw_dest_add(i, same, 0);   /* meme dossier sur l'autre disque */
      if (strcmp(XS.st[i].path, parent)) xw_dest_add(i, XS.st[i].path, 1);   /* racine du disque */
    }
  static const char *const MISSING[2] = { "Disque USB : non branché", "Stockage étendu : non branché" };
  for (int k = 0; k < 2; k++)
    if (!seen[k] && xw_ndest < XW_MAXD) {
      xw_dest_dir[xw_ndest][0] = 0;
      snprintf(xw_dest_lbl[xw_ndest], sizeof xw_dest_lbl[0], "%s", tr(MISSING[k]));
      xw_ndest++;
    }
  XS.ndest = xw_ndest;
  XS.dest_sel = 0;
  XS.view = XV_DEST;
}

/* fichier ouvert avec ✕ : fiche (type, droits, proprietaire, taille, date) et contenu */
#define XF_MAX (1024 * 1024)                      /* XPLORER + : 1 Mo lu pour l'analyse */
static struct {
  char path[1100], info[6][160];
  unsigned char *buf;
  long len;
  int text, top, lines, isdev, wmenu, wsel;      /* wmenu : choix de la duree de surveillance */
  char full[1200];
  SDL_atomic_t busy, done;
  unsigned char *dbuf;
  long dlen;
} XF;
/* lecture d'un peripherique dans un fil a part : s'il ne repond pas, l'ecran ne se fige jamais */
static int xf_dev_thread(void *u) {
  (void)u;
  XF.dlen = 0;
  int fd = open(XF.full, O_RDONLY | O_NONBLOCK);
  if (fd < 0) {                                  /* l'application n'a pas le droit : le bootstrap lit */
    long r = dx_net_pread(XF.full, 0, XF.dbuf, 64 * 1024);
    XF.dlen = r > 0 ? r : r == 0 ? 0 : -1;
    SDL_AtomicSet(&XF.done, 1);
    SDL_AtomicSet(&XF.busy, 0);
    return 0;
  }
  if (fd >= 0) {
    fd_set rs; FD_ZERO(&rs); FD_SET(fd, &rs);
    struct timeval tv = { 0, 500 * 1000 };
    if (select(fd + 1, &rs, NULL, NULL, &tv) > 0) { long r = read(fd, XF.dbuf, 64 * 1024); XF.dlen = r > 0 ? r : 0; }
    close(fd);
  } else XF.dlen = -1;
  SDL_AtomicSet(&XF.done, 1);
  SDL_AtomicSet(&XF.busy, 0);
  return 0;
}
static int xf_line_count(void) {
  if (!XF.text) return (int)((XF.len + 15) / 16);
  int n = 1;
  for (long i = 0; i < XF.len; i++) if (XF.buf[i] == '\n') n++;
  return n;
}
/* surveillance : -1 si le peripherique n'est pas surveille, 0 sans limite, sinon l'heure de fin */
static long long xf_watched(const char *path) {
  char lp[PATH_LEN], line[300];
  data_path(lp, sizeof lp, "cache/surveiller");
  FILE *f = fopen(lp, "r");
  long long end = -1;
  while (f && end < 0 && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    char *tab = strchr(line, '\t');
    long long e = 0;
    if (tab) { *tab = 0; e = strtoll(tab + 1, NULL, 10); }
    if (!strcmp(line, path) && (!e || e > (long long)time(NULL))) end = e;
  }
  if (f) fclose(f);
  return end;
}
/* ajoute (end >= 0) ou retire (end < 0) un peripherique de la liste lue par le bootstrap */
static void xf_watch_set(const char *path, long long end) {
  char lp[PATH_LEN], tp[PATH_LEN], line[300];
  data_path(lp, sizeof lp, "cache/surveiller");
  snprintf(tp, sizeof tp, "%s.tmp", lp);
  int n = 0;
  FILE *in = fopen(lp, "r"), *out = fopen(tp, "w");
  if (!out) { if (in) fclose(in); return; }
  while (in && fgets(line, sizeof line, in)) {
    line[strcspn(line, "\r\n")] = 0;
    char copy[300];
    snprintf(copy, sizeof copy, "%s", line);
    char *tab = strchr(copy, '\t');
    if (tab) *tab = 0;
    if (!line[0] || !strcmp(copy, path)) continue;
    fprintf(out, "%s\n", line); n++;
  }
  if (in) fclose(in);
  if (end >= 0) { fprintf(out, "%s\t%lld\n", path, end); n++; }
  fclose(out);
  if (n) rename(tp, lp); else { remove(tp); remove(lp); }
  plat_log("xplorer : surveillance %s %s", end >= 0 ? "lancee" : "arretee", path);
}
static const int XW_DUR[5] = { 120, 300, 900, 3600, 0 };          /* secondes, 0 = jusqu'a l'arret */
static const char *const XW_DUR_NAMES[5] = { "2 minutes", "5 minutes", "15 minutes", "1 heure", "Jusqu'à ce que je l'arrête" };
static const char *xf_dur_label(int i) { return tr(XW_DUR_NAMES[i]); }

static void xf_classify(void);
static void xpl_open_file(void) {
  char p[1100];
  snprintf(p, sizeof p, "%s/%s", XS.path, XS.it[XS.sel].name);
  if (xi_is_image(XS.it[XS.sel].name)) { xi_open(p, XV_LIST); return; }   /* image : visionneuse */
  if (xau_is_audio(XS.it[XS.sel].name)) { xau_open(p, XV_LIST); return; }   /* audio : lecteur */
  xpl_open_path(p);
}
static void xpl_open_path(const char *p) {
  snprintf(XF.path, sizeof XF.path, "%s", p);
  XF.wmenu = 0;
  XH.on = 0;
  if (XH.mod && XH.nmod) memset(XH.mod, 0, XF_MAX / 8 + 1);
  XH.nmod = 0;
  XFOL.on = 0;
  char full[1200];
  xpl_full(full, sizeof full, XF.path);
  struct stat st;
  for (int i = 0; i < 6; i++) XF.info[i][0] = 0;
  XF.len = 0; XF.top = 0; XF.text = 0; XF.isdev = 0;
  if (!XF.buf) XF.buf = malloc(XF_MAX);
  if (xlstat(full, &st)) { snprintf(XF.info[0], 160, "%s : %s", tr("Erreur"), strerror(errno)); XS.view = XV_FILE; return; }
  mode_t m = st.st_mode;
  const char *type = S_ISREG(m) ? "Fichier" : S_ISCHR(m) ? "Périphérique (caractère)" : S_ISBLK(m) ? "Périphérique (bloc)"
                   : S_ISLNK(m) ? "Lien" : S_ISFIFO(m) ? "Tube" : S_ISSOCK(m) ? "Prise réseau" : "Autre";
  /* seul un vrai fichier est lu ici ; tout le reste (peripherique, lien comme /dev/stdin, tube...)
     est lu dans un fil a part : une lecture qui attend sans fin ne fige jamais l'ecran */
  struct stat ts;
  XF.isdev = xstat(full, &ts) || !S_ISREG(ts.st_mode);
  char perm[11];
  perm[0] = S_ISDIR(m) ? 'd' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b' : S_ISLNK(m) ? 'l' : '-';
  for (int k = 8; k >= 0; k--) perm[9 - k] = (m >> k) & 1 ? "xwr"[k % 3] : '-';
  perm[10] = 0;
  char sz[32], date[32];
  xpl_size_str(st.st_size, sz, sizeof sz);
  strftime(date, sizeof date, "%d/%m/%Y %H:%M", localtime(&st.st_mtime));
  snprintf(XF.info[0], 160, "%s  ·  %s", tr(type), perm);
  snprintf(XF.info[1], 160, tr("Propriétaire %d  ·  groupe %d  ·  inode %llu"), (int)st.st_uid, (int)st.st_gid, (unsigned long long)st.st_ino);
  snprintf(XF.info[2], 160, tr("Taille %s (%lld octets)  ·  modifié le %s"), sz, (long long)st.st_size, date);
  if (S_ISCHR(m) || S_ISBLK(m)) {
    snprintf(XF.info[3], 160, tr("Pilote %d, unité %d"), (int)major(st.st_rdev), (int)minor(st.st_rdev));
  }
  /* contenu : fichier normal lu ici ; peripherique lu dans un fil a part (jamais bloquant) */
  if (XF.isdev) {
    snprintf(XF.full, sizeof XF.full, "%s", full);
    if (!XF.dbuf) XF.dbuf = malloc(64 * 1024);
    if (XF.dbuf && !SDL_AtomicGet(&XF.busy)) {
      SDL_AtomicSet(&XF.busy, 1);
      SDL_AtomicSet(&XF.done, 0);
      SDL_Thread *th = SDL_CreateThread(xf_dev_thread, "xdev", NULL);
      if (th) SDL_DetachThread(th); else SDL_AtomicSet(&XF.busy, 0);
      snprintf(XF.info[4], 160, "%s", tr("Lecture du périphérique…"));
    } else snprintf(XF.info[4], 160, "%s", tr("Un autre périphérique ne répond pas encore"));
  } else {
    int fd = xopen(full);
    if (fd < 0) snprintf(XF.info[4], 160, "%s : %s", tr("Lecture impossible"), strerror(errno));
    else {
      for (long r; XF.buf && XF.len < XF_MAX && (r = xread(fd, XF.buf + XF.len, XF_MAX - XF.len)) > 0;) XF.len += r;
      xclose(fd);
      if (!XF.len) snprintf(XF.info[4], 160, "%s", tr("Fichier vide"));
      else if (st.st_size > XF_MAX) snprintf(XF.info[4], 160, tr("Début du fichier : %ld premiers octets"), XF.len);
    }
  }
  xf_classify();
  xa_analyse(XF.isdev ? -1 : (long long)st.st_size);
  XS.view = XV_FILE;
  plat_log("xplorer : ouverture de %s (%lld octets, %ld lus)", XF.path, (long long)st.st_size, XF.len);
}

static void xf_classify(void) {
  int bin = 0;
  for (long i = 0; i < XF.len && i < 4096; i++) {
    unsigned char c = XF.buf[i];
    if (c == 0 || (c < 9) || (c > 13 && c < 32 && c != 27)) bin++;
  }
  XF.text = XF.len > 0 && bin * 50 < (XF.len < 4096 ? XF.len : 4096);
  XF.lines = xf_line_count();
}
static void draw_xpl_file(void) {
  if (XF.isdev && SDL_AtomicGet(&XF.done)) {
    SDL_AtomicSet(&XF.done, 0);
    if (XF.dlen > 0 && XF.buf) { memcpy(XF.buf, XF.dbuf, XF.dlen); XF.len = XF.dlen; snprintf(XF.info[4], 160, tr("%ld octets reçus du périphérique"), XF.len); }
    else snprintf(XF.info[4], 160, "%s", tr(XF.dlen < 0 ? "Lecture impossible" : "Le périphérique n'a rien envoyé"));
    xf_classify();
    xa_analyse(-1);
    plat_log("xplorer : peripherique %s : %ld octets recus", XF.path, XF.dlen);
  }
  xa_draw();                                     /* fenetre d'analyse (onglets) */
}

static void xpl_input(int in) {
  xpl_init();
  if (XS.view == XV_FOUILLE) { xq_input(in); return; }
  if (XS.view == XV_IMAGE) { xi_input(in); return; }
  if (XS.view == XV_EDIT) { xe_input(in); return; }
  if (XS.view == XV_AUDIO) { xau_input(in); return; }
  if (XS.view == XV_FILE && XF.wmenu) {          /* choix de la duree de surveillance */
    if (in == IN_UP || in == IN_DOWN) { XF.wsel = (XF.wsel + (in == IN_UP ? 4 : 1)) % 5; sfx(SFX_MOVE); }
    else if (in == IN_BACK || in == IN_MOVE) { XF.wmenu = 0; sfx(SFX_BACK); }
    else if (in == IN_OK) {
      int d = XW_DUR[XF.wsel];
      xf_watch_set(XF.path, d ? (long long)time(NULL) + d : 0);
      XF.wmenu = 0;
      toast(tr("Surveillance lancée : tout ce que le périphérique envoie est enregistré"));
      sfx(SFX_OK);
    }
    return;
  }
  if (XS.view == XV_FILE && XH.on) { xh_input(in); return; }   /* editeur hexadecimal */
  if (XS.view == XV_FILE && in == IN_R1 && xa_full_ok()) { xh_begin(); sfx(SFX_OK); return; }
  if (XS.view == XV_FILE && in == IN_L1 && xa_full_ok()) { xfol_toggle(); sfx(SFX_OK); return; }
  if (XS.view == XV_FILE) {
    int page = 20;
    if (in == IN_UP) XF.top--;
    else if (in == IN_DOWN) XF.top++;
    else if (in == IN_L2) XF.top -= page;
    else if (in == IN_R2) XF.top += page;
    if (in == IN_BACK || in == IN_OK) { XS.view = xa_file_close(); sfx(SFX_BACK); return; }   /* retour a la fouille si on en vient */
    if (xa_full_ok() && (in == IN_MENU || in == IN_MOVE)) { xb_start(in == IN_MOVE); sfx(SFX_OK); return; }
    if (in != IN_MOVE && in != IN_MENU) { xa_input(in); return; }
    if (in == IN_MOVE && XF.isdev) {
      if (xf_watched(XF.path) >= 0) { xf_watch_set(XF.path, -1); toast(tr("Surveillance arrêtée")); sfx(SFX_BACK); }
      else { XF.wmenu = 1; XF.wsel = 1; sfx(SFX_OK); }
      return;
    }
    if (in == IN_MENU && XF.isdev) {             /* △ : sauvegarde verifiee du disque (sflash0...) */
      snprintf(XS.src, sizeof XS.src, "%s", XF.path);
      data_path(XS.dst_dir, sizeof XS.dst_dir, "sauvegardes");
      xpl_job("dump");
      sfx(SFX_OK);
      return;
    }
    if (XF.top < 0) XF.top = 0;
    if (XF.top > XF.lines - 1) XF.top = XF.lines - 1;
    return;
  }
  if (XS.view == XV_PROGRESS) {
    if (XS.pend && (in == IN_OK || in == IN_BACK)) { xw_back_to(XS.prog_back, !strcmp(XS.pstate, "fini"), XS.op); sfx(SFX_BACK); }
    else if (!XS.pend && in == IN_BACK) {        /* annuler : le bootstrap efface la copie partielle */
      char cp[PATH_LEN];
      data_path(cp, sizeof cp, "cache/xcancel");
      FILE *f = fopen(cp, "w");
      if (f) fclose(f);
      toast("Annulation…");
      sfx(SFX_BACK);
    }
    return;
  }
  if (XS.view == XV_ACTIONS || XS.view == XV_DEST || XS.view == XV_CONFIRM) {
    int *sel = XS.view == XV_ACTIONS ? &XS.act_sel : XS.view == XV_DEST ? &XS.dest_sel : &XS.conf_sel;
    int n = XS.view == XV_ACTIONS ? xw_nacts : XS.view == XV_DEST ? XS.ndest : 2;
    if (in == IN_UP || in == IN_DOWN) { *sel = (*sel + (in == IN_UP ? -1 : 1) + n) % n; sfx(SFX_MOVE); return; }
    if (in == IN_BACK || in == IN_MENU) {
      if (XS.view == XV_CONFIRM) xw_back_to(XS.conf_back, -1, XS.conf_op);
      else XS.view = XS.view == XV_ACTIONS ? XV_LIST : XV_ACTIONS;
      sfx(SFX_BACK);
      return;
    }
    if (in != IN_OK) return;
    sfx(SFX_OK);
    if (XS.view == XV_ACTIONS) {
      xw_action();
      return;
    } else if (XS.view == XV_DEST) {
      if (!xw_dest_dir[XS.dest_sel][0]) {        /* disque absent */
        toast(XS.dest_sel == XS.ndest - 1 && strstr(xw_dest_lbl[XS.dest_sel], tr("Stockage étendu : non branché"))
              ? "Branche le stockage étendu, puis □ Actualiser" : "Branche une clé USB, puis □ Actualiser");
        return;
      }
      snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s", xw_dest_dir[XS.dest_sel]);
      if (xm_count()) { char d[1024]; snprintf(d, sizeof d, "%s", XS.dst_dir); xjq_start(xw_move ? "move" : "copy", d, xm_to_batch()); return; }
      xpl_job(xw_move ? "move" : "copy");
      return;
    } else {
      if (XS.conf_sel != 1) { xw_back_to(XS.conf_back, -1, XS.conf_op); return; }
      if (XS.conf_level == 2 && XS.conf_step == 0) { XS.conf_step = 1; XS.conf_sel = 0; return; }   /* seconde confirmation */
      plat_log("xplorer : confirme (%s %s)", XS.conf_op, XS.src);
      XS.prog_back = XS.conf_back;
      xpl_job_now(XS.conf_op);
    }
    return;
  }
  /* liste */
  if (!XS.focus) {                               /* les stockages */
    switch (in) {
    case IN_UP:
      if (XS.fav_on) { if (XS.fav_sel > 0) XS.fav_sel--; else XS.fav_on = 0; sfx(SFX_MOVE); }
      else if (XS.st_sel > 0) { XS.st_sel--; sfx(SFX_MOVE); }
      break;
    case IN_DOWN:
      if (XS.fav_on) { if (XS.fav_sel < XFAV.n - 1) { XS.fav_sel++; sfx(SFX_MOVE); } }
      else if (XS.st_sel < XS.nst - 1) { XS.st_sel++; sfx(SFX_MOVE); }
      else if (XFAV.n) { XS.fav_on = 1; XS.fav_sel = 0; sfx(SFX_MOVE); }   /* sous les stockages : les favoris */
      break;
    case IN_OK: case IN_RIGHT:
      if (XS.fav_on) { xfav_open(XS.fav_sel); sfx(SFX_OK); }
      else if (XS.nst) { xpl_open_storage(XS.st_sel); sfx(SFX_OK); }
      break;
    case IN_MOVE: xpl_storages(); toast("Stockages actualisés"); break;
    case IN_MENU:
      if (XS.fav_on) { xw_open_fav_actions(); sfx(SFX_OK); break; }
      if (XS.nst && !strcmp(XS.st[XS.st_sel].path, "/mnt/disc")) {
        if (!xpl_is_mounted("/mnt/disc")) { toast(tr("Aucun disque dans le lecteur")); break; }
        xw_open_disc_actions();
        sfx(SFX_OK);
        break;
      }
      /* fall through */
    case IN_SEARCH:
      if (XS.fav_on) { xq_open(XFAV.path[XS.fav_sel]); sfx(SFX_OK); }
      else if (XS.nst) { xq_open(XS.st[XS.st_sel].path); sfx(SFX_OK); }
      break;
    }
    return;
  }
  int page = 10;
  switch (in) {
  case IN_UP: if (XS.sel > 0) { XS.sel--; sfx(SFX_MOVE); } break;
  case IN_DOWN: if (XS.sel < XS.nit - 1) { XS.sel++; sfx(SFX_MOVE); } break;
  case IN_L2: XS.sel = XS.sel > page ? XS.sel - page : 0; sfx(SFX_MOVE); break;
  case IN_R2: XS.sel = XS.sel + page < XS.nit ? XS.sel + page : XS.nit - 1; if (XS.sel < 0) XS.sel = 0; sfx(SFX_MOVE); break;
  case IN_OK: case IN_RIGHT:
    if (XS.nit && !XS.it[XS.sel].dir && in == IN_OK) { xpl_open_file(); sfx(SFX_OK); break; }   /* fichier : fiche et contenu */
    if (XS.nit && XS.it[XS.sel].dir) {
      size_t l = strlen(XS.path);
      snprintf(XS.path + l, sizeof XS.path - l, "/%s", XS.it[XS.sel].name);
      XS.sel = XS.top = 0;
      xpl_list();
      sfx(SFX_OK);
    }
    break;
  case IN_BACK: case IN_LEFT: {
    if (!strcmp(XS.path, XS.st[XS.st_sel].path) || !strchr(XS.path, '/')) { XS.focus = 0; sfx(SFX_BACK); break; }
    char *sl = strrchr(XS.path, '/');
    char prev[256];
    snprintf(prev, sizeof prev, "%s", sl + 1);
    *sl = 0;
    xpl_list();
    for (int i = 0; i < XS.nit; i++) if (!strcmp(XS.it[i].name, prev)) XS.sel = i;   /* on revient sur le dossier quitte */
    sfx(SFX_BACK);
    break;
  }
  case IN_MENU:
    if (XS.nit) snprintf(XS.src, sizeof XS.src, "%s/%s", XS.path, XS.it[XS.sel].name);
    xw_open_actions(XS.nit > 0);
    sfx(SFX_OK);
    break;
  case IN_MOVE: xpl_list(); toast("Liste actualisée"); break;
  case IN_SEARCH: xq_open(XS.path); sfx(SFX_OK); break;
  case IN_R1:                                    /* cocher / decocher, puis element suivant */
    if (XS.nit && XS.sel < XS.nit) {
      xm_toggle(XS.it[XS.sel].name);
      if (XS.sel < XS.nit - 1) XS.sel++;
      sfx(SFX_MOVE);
    }
    break;
  case IN_L1:                                    /* tout cocher, ou tout decocher */
    if (xm_count()) xm_clear();
    else for (int i = 0; i < XS.nit; i++) if (!xm_is(XS.it[i].name)) xm_toggle(XS.it[i].name);
    sfx(SFX_MOVE);
    break;
  }
}

static const char *xpl_hint(void) {
  if (XS.view == XV_PROGRESS) return XS.pend ? "✕  OK" : "○  Annuler";
  if (XS.view == XV_FILE || XS.view == XV_FOUILLE || XS.view == XV_IMAGE || XS.view == XV_EDIT || XS.view == XV_AUDIO) return "";
  if (XS.view != XV_LIST) return "✕  Choisir      ○  Retour";
  if (!XS.focus) return "▲▼  Choisir      ✕  Ouvrir      △  Fouiller      □  Actualiser      OPTIONS  Quitter";
  return "✕  Ouvrir      ○  Retour      △  Actions      R1  Cocher      L1  Tout      L2 R2  Page      OPTIONS  Quitter";
}

static void xpl_bar(int x, int y, int w, int h, double k, uint32_t c) {
  if (k < 0) k = 0;
  if (k > 1) k = 1;
  fill_round(x, y, w, h, h / 2, 0xffffff, 28);
  if (k > 0) fill_round(x, y, (int)(w * k) < h ? h : (int)(w * k), h, h / 2, c, 255);
}

static void draw_xpl_progress(void) {
  xpl_poll();
  int pw = 1160, ph = 470, px = (W - pw) / 2, py = (H - ph) / 2;
  glass_panel(px, py, pw, ph);
  const char *base = strrchr(XS.src, '/') ? strrchr(XS.src, '/') + 1 : XS.src;
  static const char *const OPS[][3] = {          /* operation, titre, message de fin */
    { "move", "Déplacement", "Terminé : déplacé, l'original a été supprimé" },
    { "copy", "Copie", "Terminé : copie vérifiée" },
    { "dump", "Sauvegarde", "Terminé : image complète, empreinte SHA-256 enregistrée à côté" },
    { "elf", "Lancement du payload", "Terminé : payload envoyé au chargeur ELF" },
    { "patch", "Modification des octets", "Terminé : octets modifiés, original gardé en .orig" },
    { "delete", "Suppression", "Terminé : supprimé" },
    { "rename", "Renommage", "Terminé : renommé" },
    { "mkdir", "Nouveau dossier", "Terminé : dossier créé" },
    { "chmod", "Droits", "Terminé : droits modifiés" },
    { "mount", "Remontage en écriture", "Terminé : le disque est en écriture jusqu'au prochain redémarrage" },
    { "write", "Enregistrement du texte", "Terminé : enregistré, original gardé en .orig" },
    { "extract", "Extraction", "Terminé : archive extraite" },
    { "uninstall", "Désinstallation", "Terminé : désinstallé" },
    { "dumper", "ps5-app-dumper", "Terminé : ps5-app-dumper est lancé" } };
  const char *title = "Opération", *done_msg = "Terminé";
  for (size_t i = 0; i < sizeof OPS / sizeof *OPS; i++) if (!strcmp(XS.op, OPS[i][0])) { title = OPS[i][1]; done_msg = OPS[i][2]; }
  draw_text(S.f22, tr(title), px + 50, py + 36, S.th->accent, 0, 0);
  if (XJQ.shown && XJQ.n > 1) {
    char k[64];
    snprintf(k, sizeof k, tr("Élément %d / %d"), XJQ.i + 1, XJQ.n);
    draw_text(S.f22, k, px + pw - 50, py + 36, S.th->accent, 2, 0);
  }
  draw_text(S.f36, base, px + 50, py + 70, 0xffffff, 0, pw - 100);
  if (XS.dst_dir[0]) {
    char to[1100];
    snprintf(to, sizeof to, "→  %s", XS.dst_dir);
    draw_text(S.f22, to, px + 50, py + 124, 0x9aa4b5, 0, pw - 100);
  }
  const char *st = XS.pstate;
  uint32_t ac = S.th->accent;
  char line[300];
  if (!st[0]) {
    snprintf(line, sizeof line, "%s", tr(SDL_GetTicks() - XS.started > 5000 ? "En attente du bootstrap…" : "Préparation…"));
  } else if (!strcmp(st, "fini")) {
    ac = 0x35d07f;
    snprintf(line, sizeof line, "%s", tr(done_msg));
  } else if (!strcmp(st, "annule")) {
    ac = 0xffb340;
    snprintf(line, sizeof line, "%s", tr("Annulé : rien n'a été changé, l'original est intact"));
  } else if (!strncmp(st, "erreur:", 7)) {
    ac = 0xff4d6a;
    static const char *const ERR[][2] = {
      { "emplacement non autorise", "emplacement non autorisé (système)" },
      { "introuvable", "introuvable" },
      { "destination dans la source", "la destination est dans la source" },
      { "existe deja a destination", "existe déjà à la destination, rien n'a été touché" },
      { "pas assez de place", "pas assez de place sur le disque de destination" },
      { "copie impossible", "copie impossible (disque plein ou retiré ?), l'original est intact" },
      { "copie incomplete", "copie incomplète, l'original est gardé" },
      { "copie faite", "copié, mais l'original n'a pas pu être entièrement supprimé" },
      { "suppression incomplete", "suppression incomplète" },
      { "zone systeme protegee", "zone système protégée" },
      { "lecture du peripherique impossible", "lecture du périphérique impossible" },
      { "ce peripherique n'est pas un disque", "ce périphérique n'est pas un disque (rien à sauvegarder)" },
      { "aucun disque dans le lecteur", "aucun disque dans le lecteur" },
      { "chargeur ELF injoignable", "chargeur ELF injoignable (port 9021) : lance un chargeur d'abord" },
      { "envoi interrompu", "envoi interrompu" },
      { "lecture impossible", "lecture impossible" },
      { "ecriture impossible", "écriture impossible" },
      { "copie interrompue", "copie interrompue, fichier effacé" },
      { "dossier essentiel", "dossier essentiel de la console : opération refusée" },
      { "kstuff deja actif", "kstuff est déjà actif : le relancer ferait planter la console" },
      { "ps5-app-dumper introuvable", "ps5-app-dumper introuvable : copie ps5-app-dumper.elf dans /data/payloads (github.com/EchoStretch/ps5-app-dumper)" },
      { "nom invalide", "nom invalide" },
      { "renommage impossible", "renommage impossible" },
      { "creation impossible", "création du dossier impossible" },
      { "droits invalides", "droits invalides (octal attendu, ex : 755)" },
      { "droits refuses", "droits refusés par le système de fichiers" },
      { "disque introuvable", "disque introuvable" },
      { "remontage impossible", "remontage impossible : ce disque reste en lecture seule" },
      { "archive illisible", "archive illisible ou format non pris en charge" },
      { "extraction incomplete", "extraction incomplète (archive abîmée ou disque plein ?)" },
      { "remplacement impossible", "remplacement du fichier impossible, l'original est intact" },
      { "ce n'est pas un fichier", "ce n'est pas un fichier" },
      { "le telephone est en lecture seule", "le téléphone est en lecture seule" },
      { "telephone debranche ou verrouille", "téléphone débranché ou verrouillé" },
      { "telephone occupe", "le téléphone est occupé, réessaie dans un instant" },
      { "copie impossible (telephone", "copie impossible : téléphone débranché ou verrouillé ? Rien n'a été gardé à moitié" },
      { "operation impossible sur le telephone", "opération impossible sur un téléphone" },
      { "suppression refusee par le telephone", "suppression refusée par le téléphone" },
      { "PC non associe", "ce PC n'a pas accepté la console (ouvre « PC » et tape OUI sur le PC)" },
      { "PC eteint ou XPLORER PC ferme", "PC éteint ou XPLORER PC fermé" },
      { "dossier protege du PC", "dossier protégé du PC (Windows, programmes ou racine d'un disque)" },
      { "acces refuse par Windows", "accès refusé par Windows" },
      { "operation impossible sur le PC", "opération impossible sur le PC" },
      { "suppression refusee par le PC", "suppression refusée par le PC" },
      { "choisis d'abord un disque du PC", "choisis d'abord un disque du PC (C:, D:…)" },
      { "copie d'un disque entier du PC", "copie d'un disque entier du PC : choisis des dossiers" },
      { "copie depuis le PC impossible", "copie depuis le PC impossible (PC éteint ou XPLORER PC fermé ?), rien n'a été gardé à moitié" },
      { "copie faite, original pas supprime du PC", "copie faite, mais l'original n'a pas été supprimé du PC" },
      { "envoi vers le PC impossible", "envoi vers le PC impossible (PC éteint, XPLORER PC fermé ou disque plein ?), rien n'a été gardé à moitié" },
      { "PC injoignable", "PC injoignable" },
      { "entre le telephone et le PC", "entre le téléphone et le PC : passe par la console" },
      { "envoi vers le telephone impossible", "envoi vers le téléphone impossible (débranché, verrouillé ou plein ?), rien n'a été gardé à moitié" },
    };
    const char *msg = st + 7;
    for (size_t i = 0; i < sizeof ERR / sizeof ERR[0]; i++) if (!strncmp(st + 7, ERR[i][0], strlen(ERR[i][0]))) msg = ERR[i][1];
    snprintf(line, sizeof line, "%s : %s", tr("Erreur"), tr(msg));
  } else if (!strcmp(st, "suppression")) {
    snprintf(line, sizeof line, "%s", tr("Copie vérifiée, suppression de l'original…"));
  } else {
    char a[32], b[32], v[32];
    xpl_size_str(XS.pdone, a, sizeof a);
    xpl_size_str(XS.ptotal, b, sizeof b);
    xpl_size_str(XS.pspeed, v, sizeof v);
    if (XS.ptotal <= 0 && XS.pfiles > 0) snprintf(line, sizeof line, tr("%d fichiers   ·   %s"), XS.pfiles, a);
    else snprintf(line, sizeof line, "%s / %s   ·   %s/s", a, b, v);
  }
  double k = XS.ptotal > 0 ? (double)XS.pdone / XS.ptotal : (!strcmp(st, "fini") ? 1 : 0);
  if (!strcmp(st, "encours") && XS.ptotal <= 0) k = fmod(SDL_GetTicks() / 1500.0, 1.0);   /* suppression : en cours */
  xpl_bar(px + 50, py + 200, pw - 100, 22, k, ac);
  if (XS.ptotal > 0 && !XS.pend) {
    char pc[16];
    snprintf(pc, sizeof pc, "%d %%", (int)(k * 100));
    draw_text(S.f48, pc, px + pw - 50, py + 250, 0xffffff, 2, 0);
    if (XS.pspeed > 0 && XS.ptotal > XS.pdone) {
      long rest = (long)((XS.ptotal - XS.pdone) / XS.pspeed);
      char eta[64];
      snprintf(eta, sizeof eta, tr("encore %ld min %02ld s"), rest / 60, rest % 60);
      draw_text(S.f22, eta, px + pw - 50, py + 316, 0x9aa4b5, 2, 0);
    }
  }
  draw_text(S.f30, line, px + 50, py + 252, XS.pend ? ac : 0xffffff, 0, XS.pend ? pw - 100 : pw - 400);
  if (XS.pfile[0] && !XS.pend) draw_text(S.f22, XS.pfile, px + 50, py + 300, 0x9aa4b5, 0, pw - 400);
  if (XS.pend && !strcmp(XS.op, "dumper") && !strcmp(st, "fini")) {   /* la suite se fait dans son interface web */
    draw_text(S.f22, tr("Démarre le jeu du disque, puis ouvre l'adresse affichée par la console (port 8081)"), px + 50, py + 304, 0xc8c8c8, 0, pw - 100);
    draw_text(S.f22, tr("depuis un téléphone, un PC ou le navigateur de la PS5, et choisis la clé USB de destination."), px + 50, py + 338, 0xc8c8c8, 0, pw - 100);
  }
  int long_op = !strcmp(XS.op, "copy") || !strcmp(XS.op, "move") || !strcmp(XS.op, "dump") || !strcmp(XS.op, "extract");
  draw_text(S.f22, tr(XS.pend ? "✕  OK" : long_op ? "○  Annuler  ·  la copie partielle est effacée, l'original ne bouge pas" : "Patiente…"),
            px + 50, py + ph - 64, 0x9aa4b5, 0, pw - 100);
}

/* XPLORER + : fenetre facon Explorateur de fichiers de Windows (mode sombre) sur fond vert neon */
#define XW_X 44
#define XW_Y 30
#define XW_W (W - 2 * XW_X)
#define XW_H (H - 2 * XW_Y)
#define XW_NAV 420                               /* volet de navigation */
#define XW_ACC (g_mac ? 0x0a84ff : 0x4dff7a)     /* bleu macOS, ou vert neon de l'icone */
#define XW_LIME (g_mac ? 0xffd60a : 0xc6ff3d)    /* jaune macOS, ou vert citron (le + de l'icone) */

/* apparence : couleurs de l'icone, vert neon sur noir */
static void xw_look(Look *t) {
  snprintf(t->wallpaper, sizeof t->wallpaper, "%s", g_mac ? "fond_mac.jpg" : "dev_xplorer_fond.jpg");
  t->accent = XW_ACC;
  t->accent2 = g_mac ? 0x0060df : 0x17a845;
  t->sfx = 60;                                   /* volume des sons d'interface */
}

/* theme : lu au demarrage, change depuis OPTIONS, garde dans theme.txt */
static void xw_theme_load(void) {
  char p[PATH_LEN], b[16] = "";
  data_path(p, sizeof p, "theme.txt");
  FILE *f = fopen(p, "r");
  if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
  g_mac = !strncmp(b, "mac", 3);
}
static void xw_theme_set(int mac) {
  g_mac = mac;
  xw_look(&S.cur);
  bk_src = NULL;                                 /* le flou du nouveau fond sera refait */
  char p[PATH_LEN];
  data_path(p, sizeof p, "theme.txt");
  FILE *f = fopen(p, "w");
  if (f) { fputs(mac ? "mac\n" : "windows\n", f); fclose(f); }
  plat_log("xplorer : theme %s", mac ? "Mac" : "Windows");
}
static void xw_desktop(void) {
  SDL_Texture *wall = wallpaper();
  if (wall) {
    int iw, ih;
    SDL_QueryTexture(wall, NULL, NULL, &iw, &ih);
    SDL_Rect src = { 0, 0, iw, ih };
    if ((long)iw * H > (long)ih * W) { src.w = (int)((long)ih * W / H); src.x = (iw - src.w) / 2; }
    else { src.h = (int)((long)iw * H / W); src.y = (ih - src.h) / 2; }
    SDL_SetTextureAlphaMod(wall, 255);
    SDL_RenderCopy(S.r, wall, &src, NULL);
  } else {
    set_color(C_DESK, 255);
    SDL_Rect full = { 0, 0, W, H };
    SDL_RenderFillRect(S.r, &full);
  }
}

static void xw_rect(int x, int y, int w, int h, uint32_t c, int a) {
  set_color(c, a);
  SDL_Rect r = { x, y, w, h };
  SDL_RenderFillRect(S.r, &r);
}

/* icones dessinees (pas d'images) */
/* ===== icones des themes : planches installees par le bootstrap (dossier icones), 192 px chacune ;
   l'ancien dessin sert de secours si la planche manque ===== */
enum { IC_DOSSIER, IC_CONSOLE, IC_DATA, IC_USB, IC_EXTERNE, IC_DISQUE, IC_JEU, IC_FICHIER, IC_TEXTE, IC_IMAGE,
       IC_AUDIO, IC_VIDEO, IC_ARCHIVE, IC_PROGRAMME, IC_PAQUET, IC_REGLAGES, IC_BASE, IC_PERIPH, IC_COUNT };
static int xw_is_archive(const char *name);
static int xw_icon(int idx, int x, int y, int s) {
  static SDL_Texture *tex[2];
  static Uint32 tried[2];
  int t = g_mac ? 1 : 0;
  if (!tex[t] && (!tried[t] || SDL_GetTicks() - tried[t] > 5000)) {   /* nouvel essai si la planche arrive plus tard */
    char path[PATH_LEN];
    snprintf(path, sizeof path, "%s/icones/%s", plat_data_dir(), t ? "icones_mac.png" : "icones_windows.png");
    tex[t] = load_tex(path);
    if (tex[t]) { SDL_SetTextureBlendMode(tex[t], SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(tex[t], SDL_ScaleModeLinear); }
    else if (!tried[t]) plat_log("icones absentes : %s", path);
    tried[t] = SDL_GetTicks();
  }
  if (!tex[t] || idx < 0 || idx >= IC_COUNT) return 0;
  SDL_Rect src = { idx * 192, 0, 192, 192 }, dst = { x, y, s, s };
  SDL_RenderCopy(S.r, tex[t], &src, &dst);
  return 1;
}
static void xw_folder(int x, int y, int s) {
  if (xw_icon(IC_DOSSIER, x, y, s)) return;
  fill_round(x, y + s / 8, s * 9 / 20, s / 4, s / 12, 0xd9a632, 255);           /* onglet */
  fill_round(x, y + s / 4, s, s * 5 / 8, s / 12, 0xe8b73f, 255);                /* dos */
  fill_round(x, y + s * 3 / 8, s, s / 2, s / 12, 0xffd664, 255);                /* devant */
}
static void xw_file(int x, int y, int s, uint32_t band) {
  int w = s * 3 / 4, xx = x + (s - w) / 2;
  fill_round(xx, y, w, s, s / 14, 0xe9ebee, 255);
  fill_round(xx + w - s / 4, y, s / 4, s / 4, s / 20, 0xb9bec6, 255);           /* coin plie */
  if (band) fill_round(xx + s / 10, y + s * 5 / 8, w - s / 5, s / 6, s / 24, band, 255);
  else for (int k = 0; k < 3; k++) xw_rect(xx + s / 8, y + s * (4 + k * 2) / 12, w - s / 4, s > 30 ? 2 : 1, 0x9aa1ab, 255);
}
static void xw_drive(int x, int y, int s, int system);
static void xw_disc(int x, int y, int s) {       /* disque optique */
  if (xw_icon(IC_DISQUE, x, y, s)) return;
  fill_round(x, y, s, s, s / 2, 0xc9d3de, 255);
  fill_round(x + s / 8, y + s / 8, s * 3 / 4, s * 3 / 4, s * 3 / 8, 0x9fb4c8, 255);
  fill_round(x + s * 5 / 16, y + s * 5 / 16, s * 3 / 8, s * 3 / 8, s * 3 / 16, 0xe8eef4, 255);
  fill_round(x + s * 7 / 16, y + s * 7 / 16, s / 8, s / 8, s / 16, C_WIN, 255);
}
static void xw_store_icon(int i, int x, int y, int s) {
  const char *p = XS.st[i].path;
  int ic = !p[0] ? IC_CONSOLE : !strcmp(p, "/mnt/disc") ? IC_DISQUE : !strncmp(p, "/mnt/usb", 8) ? IC_USB
         : !strncmp(p, "/mnt/ext", 8) ? IC_EXTERNE : !strcmp(p, "/mtp") || !strcmp(p, "/pc") ? IC_PERIPH : IC_DATA;
  if (xw_icon(ic, x, y, s)) return;
  if (!XS.st[i].path[0]) xw_drive(x, y, s, 1);
  else if (!strcmp(XS.st[i].path, "/mnt/disc")) xw_disc(x, y + s / 10, s * 8 / 10);
  else xw_drive(x, y, s, 0);
}
static void xw_drive(int x, int y, int s, int system) {
  if (xw_icon(system ? IC_CONSOLE : IC_DATA, x, y, s)) return;
  if (system) {                                  /* tout le disque : un ecran */
    fill_round(x, y + s / 10, s, s * 5 / 8, s / 14, 0xc7ccd3, 255);
    fill_round(x + s / 16, y + s / 10 + s / 16, s - s / 8, s * 5 / 8 - s / 8, s / 20, C_SCREEN, 255);
    xw_rect(x + s * 7 / 16, y + s * 3 / 4 - 2, s / 8, s / 8, 0xa9afb8, 255);
    fill_round(x + s / 4, y + s * 7 / 8 - 2, s / 2, s / 14 + 2, 2, 0xc7ccd3, 255);
    return;
  }
  fill_round(x, y + s / 4, s, s / 2, s / 10, 0xc7ccd3, 255);
  fill_round(x + s / 12, y + s / 4 + s / 12, s - s / 6, s / 2 - s / 6, s / 16, 0x8e959f, 255);
  fill_round(x + s * 3 / 4, y + s / 2 - s / 20, s / 10, s / 10, s / 20, 0x6ee06e, 255);
}
static uint32_t xw_ext_color(const char *name) {
  const char *e = strrchr(name, '.');
  if (!e) return 0;
  static const struct { const char *e; uint32_t c; } M[] = {
    { ".elf", 0xc0392b }, { ".bin", 0x8e44ad }, { ".self", 0xc0392b }, { ".sprx", 0x8e44ad }, { ".prx", 0x8e44ad },
    { ".pkg", 0x2e86de }, { ".png", 0x27ae60 }, { ".jpg", 0x27ae60 }, { ".jpeg", 0x27ae60 }, { ".json", 0xe67e22 },
    { ".txt", 0x7f8c8d }, { ".log", 0x7f8c8d }, { ".ini", 0x7f8c8d }, { ".xml", 0xe67e22 }, { ".mp3", 0xd35400 },
    { ".at9", 0xd35400 }, { ".db", 0x16a085 }, { ".zip", 0xf1c40f }, { ".rar", 0xf1c40f }, { ".7z", 0xf1c40f },
  };
  for (size_t i = 0; i < sizeof M / sizeof M[0]; i++) if (!strcasecmp(e, M[i].e)) return M[i].c;
  return 0x2e86de;
}
static int xw_kind_icon(const char *name) {     /* icone d'apres le nom du fichier */
  const char *e = strrchr(name, '.');
  if (xi_is_image(name)) return IC_IMAGE;
  if (xau_is_audio(name)) return IC_AUDIO;
  if (xw_is_archive(name)) return IC_ARCHIVE;
  if (!e) return IC_FICHIER;
  static const struct { const char *e; int ic; } M[] = {
    { ".mp4", IC_VIDEO }, { ".mkv", IC_VIDEO }, { ".webm", IC_VIDEO }, { ".avi", IC_VIDEO }, { ".mov", IC_VIDEO }, { ".m4v", IC_VIDEO },
    { ".elf", IC_PROGRAMME }, { ".bin", IC_PROGRAMME }, { ".self", IC_PROGRAMME }, { ".prx", IC_PROGRAMME }, { ".sprx", IC_PROGRAMME },
    { ".exe", IC_PROGRAMME }, { ".dll", IC_PROGRAMME }, { ".so", IC_PROGRAMME }, { ".pkg", IC_PAQUET }, { ".iso", IC_DISQUE },
    { ".exfat", IC_DISQUE }, { ".ffpkg", IC_PAQUET }, { ".txt", IC_TEXTE }, { ".log", IC_TEXTE }, { ".md", IC_TEXTE },
    { ".csv", IC_TEXTE }, { ".xml", IC_TEXTE }, { ".html", IC_TEXTE }, { ".json", IC_REGLAGES }, { ".ini", IC_REGLAGES },
    { ".cfg", IC_REGLAGES }, { ".conf", IC_REGLAGES }, { ".sfo", IC_REGLAGES }, { ".db", IC_BASE }, { ".sqlite", IC_BASE },
    { ".sqlite3", IC_BASE } };
  for (size_t i = 0; i < sizeof M / sizeof M[0]; i++) if (!strcasecmp(e, M[i].e)) return M[i].ic;
  return IC_FICHIER;
}
static void xw_item_icon(const XItem *t, int x, int y, int s) {
  if (xw_icon(t->dir ? (t->title[0] ? IC_JEU : IC_DOSSIER) : t->size == -4 ? IC_PERIPH : xw_kind_icon(t->name), x, y, s)) return;
  if (t->dir) xw_folder(x, y, s);
  else if (t->size == -4) xw_drive(x, y, s, 0);
  else xw_file(x, y, s, xw_ext_color(t->name));
}
static void xw_type(const XItem *t, char *out, size_t n) {
  if (t->title[0]) { snprintf(out, n, "%s", tr("Jeu")); return; }
  if (t->dir) { snprintf(out, n, "%s", tr("Dossier de fichiers")); return; }
  if (t->size == -4) { snprintf(out, n, "%s", tr("Périphérique")); return; }
  const char *e = strrchr(t->name, '.');
  if (!e || !e[1] || e == t->name || strlen(e) > 9) { snprintf(out, n, "%s", tr("Fichier")); return; }
  char up[12];
  size_t k = 0;
  for (e++; *e && k < sizeof up - 1; e++) up[k++] = (char)toupper((unsigned char)*e);
  up[k] = 0;
  snprintf(out, n, tr("Fichier %s"), up);
}

/* nom du stockage qui contient le dossier ouvert (le plus long chemin qui correspond) */
static int xw_store_of(const char *p) {
  int best = -1;
  size_t bl = 0;
  for (int i = 0; i < XS.nst; i++) {
    size_t l = strlen(XS.st[i].path);
    if (!strncmp(p, XS.st[i].path, l) && (p[l] == '/' || !p[l]) && (best < 0 || l > bl)) { best = i; bl = l; }
  }
  return best;
}

/* barre de commandes : les touches de la manette, en groupes separes comme dans Windows */
static void xw_commands(int x, int y, int w, int h) {
  char buf[400];
  snprintf(buf, sizeof buf, "%s", tr(xpl_hint()));
  char *seg[12];
  int ns = 0;
  for (char *p = buf; *p && ns < 12;) {
    while (*p == ' ') p++;
    if (!*p) break;
    seg[ns++] = p;
    char *q = strstr(p, "      ");
    if (!q) break;
    *q = 0;
    p = q + 6;
  }
  int cx = x + 18, right = x + w - 18;
  for (int i = 0; i < ns; i++) {
    int last = i == ns - 1 && strstr(seg[i], "OPTIONS");
    int tw = text_w(S.f22, seg[i]) + 32;
    int bx = last ? right - tw : cx;
    if (bx + tw > right && !last) break;
    fill_round(bx, y + 8, tw, h - 16, 6, 0xffffff, 10);
    /* le symbole de la touche en vert, la suite en blanc */
    char *sp = strstr(seg[i], "  ");
    if (sp) {
      *sp = 0;
      int gw = draw_text(S.f22, seg[i], bx + 16, y + (h - 30) / 2, XW_ACC, 0, 0);
      draw_text(S.f22, sp + 2, bx + 16 + gw + 10, y + (h - 30) / 2, 0xffffff, 0, 0);
      *sp = ' ';
    } else draw_text(S.f22, seg[i], bx + 16, y + (h - 30) / 2, 0xffffff, 0, 0);
    if (!last) {
      cx = bx + tw + 8;
      if (i == 0 || i == 1) { xw_rect(cx + 4, y + 16, 1, h - 32, 0xffffff, 40); cx += 18; }
    }
  }
}

static void draw_xpl_win(void) {
  const int x = XW_X, y = XW_Y, w = XW_W, h = XW_H;
  /* fenetre : matiere sombre teintee par le bureau (mica) */
  const int rad = g_mac ? 16 : 12;
  fill_round(x - 2, y + 6, w + 4, h + 4, rad + 2, 0x000000, g_mac ? 130 : 90);   /* ombre */
  if (backdrop_grab()) tex_round(BK_SMALL, x, y, w, h, rad, 255, 0xffffff);
  fill_round(x, y, w, h, rad, C_WIN, g_mac ? 236 : 228);
  outline_round(x, y, w, h, rad, 1, 0xffffff, g_mac ? 40 : 26);
  const char *tname = tr("Ce PC");
  if (XS.focus) {
    const char *b = strrchr(XS.path, '/');
    tname = XS.path[0] ? (b && b[1] ? b + 1 : XS.path) : "/";
    int si = xw_store_of(XS.path);
    if (si >= 0 && !strcmp(XS.path, XS.st[si].path)) tname = XS.st[si].name;
  }
  int my_top;
  if (g_mac) {                                   /* Finder : pastilles, ‹ ›, titre, recherche */
    int tb = 76;
    fill_round(x, y, w, tb, rad, C_BAR, 250);
    xw_rect(x, y + tb - rad, w, rad, C_BAR, 250);
    static const uint32_t LIGHTS[3] = { 0xff5f57, 0xfebc2e, 0x28c840 };
    for (int i = 0; i < 3; i++) fill_round(x + 28 + i * 30, y + tb / 2 - 8, 16, 16, 8, LIGHTS[i], 255);
    draw_text(S.f30, "‹", x + 150, y + 16, XS.focus ? 0xffffff : 0x6a6a6a, 1, 0);
    draw_text(S.f30, "›", x + 190, y + 16, 0x6a6a6a, 1, 0);
    draw_text(S.f26, tname, x + 230, y + 22, 0xffffff, 0, w / 3);
    int sbw = 400, sx = x + w - sbw - 24;
    fill_round(sx, y + 19, sbw, 38, 9, C_FIELD, 255);
    outline_round(sx + 14, y + 29, 14, 14, 7, 2, 0x9d9d9d, 255);
    for (int k = 0; k < 5; k++) xw_rect(sx + 25 + k, y + 41 + k, 3, 2, 0x9d9d9d, 255);
    char q[200];
    snprintf(q, sizeof q, tr("Fouiller dans %s  (R3)"), tname);
    draw_text(S.f22, q, sx + 40, y + 24, 0x8e8e93, 0, sbw - 56);
    time_t now = time(NULL);
    char clk[32];
    strftime(clk, sizeof clk, "%H:%M", localtime(&now));
    draw_text(S.f22, clk, sx - 24, y + 24, 0xc8c8c8, 2, 0);
    xw_rect(x, y + tb, w, 1, 0x000000, 170);
    my_top = y + tb + 1;
  } else {
  /* onglets */
  int ty = y, th = 58;
  xw_drive(x + 22, ty + 15, 28, 1);
  int nw = draw_text(S.f22, "XPLORER", x + 62, ty + 14, 0xffffff, 0, 0);
  draw_text(S.f22, "+", x + 62 + nw + 6, ty + 14, XW_LIME, 0, 0);
  int tabx = x + 62 + nw + 50, tabw = 360;
  fill_round(tabx, ty + 10, tabw, th - 10 + 12, 10, C_BAR, 255);
  xw_folder(tabx + 18, ty + 22, 24);
  draw_text(S.f22, tname, tabx + 54, ty + 18, 0xffffff, 0, tabw - 100);
  draw_text(S.f22, "✕", tabx + tabw - 30, ty + 18, 0xc8c8c8, 1, 0);
  draw_text(S.f26, "+", tabx + tabw + 30, ty + 14, 0xc8c8c8, 1, 0);
  {                                              /* heure, a la place des boutons de fenetre */
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char clk[32], day[32];
    strftime(clk, sizeof clk, "%H:%M", tm);
    snprintf(day, sizeof day, "%02d/%02d/%04d", tm->tm_mday, tm->tm_mon + 1, tm->tm_year + 1900);
    int dw = draw_text(S.f22, day, x + w - 24, ty + 16, 0x9d9d9d, 2, 0);
    draw_text(S.f22, clk, x + w - 24 - dw - 20, ty + 16, 0xffffff, 2, 0);
  }

  /* barre d'adresse et barre de commandes */
  int ay = ty + th, ah = 64, cy = ay + ah, ch = 60;
  xw_rect(x, ay, w, ah + ch, C_BAR, 255);
  static const char *const NAVB[4] = { "←", "→", "↑", "↻" };
  for (int i = 0; i < 4; i++)
    draw_text(S.f26, NAVB[i], x + 40 + i * 52, ay + 14, i == 1 || (i == 2 && !XS.focus) ? 0x6a6a6a : 0xffffff, 1, 0);
  int sbw = 440, abx = x + 240, abw = w - 240 - sbw - 40;
  fill_round(abx, ay + 11, abw, 42, 6, C_FIELD, 255);
  outline_round(abx, ay + 11, abw, 42, 6, 1, 0xffffff, 22);
  {                                              /* chemin en fil d'Ariane : Ce PC › stockage › dossiers */
    char seg[24][128];
    int n = 0;
    snprintf(seg[n++], sizeof seg[0], "%s", tr("Ce PC"));
    if (XS.focus) {
      int si = xw_store_of(XS.path);
      const char *rest = XS.path;
      if (si >= 0) { snprintf(seg[n++], sizeof seg[0], "%s", XS.st[si].name); rest = XS.path + strlen(XS.st[si].path); }
      char tmp[1024];
      snprintf(tmp, sizeof tmp, "%s", rest);
      for (char *tok = strtok(tmp, "/"); tok && n < 24; tok = strtok(NULL, "/")) snprintf(seg[n++], sizeof seg[0], "%s", tok);
    }
    int avail = abw - 70, first = 0, tot;
    for (;;) {                                   /* trop long : les premiers morceaux sont caches */
      tot = first ? text_w(S.f22, "«  ›  ") : 0;
      for (int i = first; i < n; i++) tot += text_w(S.f22, seg[i]) + (i < n - 1 ? text_w(S.f22, "  ›  ") : 0);
      if (tot <= avail || first >= n - 1) break;
      first++;
    }
    xw_drive(abx + 12, ay + 19, 26, 1);
    int px = abx + 50;
    if (first) px += draw_text(S.f22, "«  ›  ", px, ay + 17, 0x9d9d9d, 0, 0);
    for (int i = first; i < n; i++) {
      px += draw_text(S.f22, seg[i], px, ay + 17, 0xffffff, 0, avail - (px - abx - 50));
      if (i < n - 1) px += draw_text(S.f22, "  ›  ", px, ay + 17, 0x9d9d9d, 0, 0);
    }
  }
  {                                              /* recherche (decor, comme dans Windows) */
    int sx = x + w - sbw - 20;
    fill_round(sx, ay + 11, sbw, 42, 6, C_FIELD, 255);
    outline_round(sx, ay + 11, sbw, 42, 6, 1, 0xffffff, 22);
    char q[200];
    snprintf(q, sizeof q, tr("Fouiller dans %s  (R3)"), tname);
    draw_text(S.f22, q, sx + 16, ay + 17, 0x8a8a8a, 0, sbw - 70);
    outline_round(sx + sbw - 40, ay + 22, 16, 16, 8, 2, 0xc8c8c8, 255);
    for (int k = 0; k < 6; k++) xw_rect(sx + sbw - 27 + k, ay + 36 + k, 3, 2, 0xc8c8c8, 255);
  }
  xw_rect(x + 16, cy, w - 32, 1, 0xffffff, 18);
  xw_commands(x, cy, w, ch);
  my_top = cy + ch;
  }

  /* zone principale */
  int my = my_top, sb = 42, mh = y + h - sb - my;
  if (!g_mac) xw_rect(x, my, w, 1, 0x000000, 140);
  xw_rect(x, my + 1, w, mh - 1, C_PANE, 255);
  if (g_mac) xw_rect(x, my + 1, XW_NAV, mh - 1, 0x2a2a2d, 200);   /* barre laterale un peu plus claire */
  xw_rect(x + XW_NAV, my + 1, 1, mh - 1, 0xffffff, 22);

  /* volet de navigation : Ce PC et ses stockages */
  int ny = my + 18, rh = 52, cur_st = XS.focus ? xw_store_of(XS.path) : XS.fav_on ? -1 : XS.st_sel;
  if (g_mac) draw_text(S.f22, tr("Emplacements"), x + 28, ny + 12, 0x8e8e93, 0, 0);
  else {
    draw_text(S.f22, "⌄", x + 26, ny + 6, 0xc8c8c8, 1, 0);
    xw_drive(x + 48, ny + 10, 28, 1);
    draw_text(S.f22, tr("Ce PC"), x + 88, ny + 10, 0xffffff, 0, 0);
  }
  for (int i = 0; i < XS.nst; i++) {
    int ry = ny + rh * (i + 1);
    if (ry + rh > my + mh - 10) break;
    if (i == cur_st) {
      if (g_mac) fill_round(x + 12, ry, XW_NAV - 24, rh - 6, 8, XS.focus ? 0xffffff : XW_ACC, XS.focus ? 22 : 220);
      else {
        fill_round(x + 10, ry, XW_NAV - 20, rh - 6, 6, 0xffffff, XS.focus ? 16 : 26);
        if (!XS.focus) fill_round(x + 12, ry + 13, 4, rh - 32, 2, XW_ACC, 255);
      }
    }
    xw_store_icon(i, x + 70, ry + 8, 30);
    draw_text(S.f22, XS.st[i].name, x + 112, ry + 10, 0xffffff, 0, XW_NAV - 130);
  }
  if (XFAV.n) {                                  /* favoris, sous les stockages */
    int fy = ny + rh * (XS.nst + 1) + 12;
    if (fy + rh < my + mh - 10) {
      if (g_mac) draw_text(S.f22, tr("Favoris"), x + 28, fy + 12, 0x8e8e93, 0, 0);
      else {
        draw_text(S.f22, "⌄", x + 26, fy + 6, 0xc8c8c8, 1, 0);
        draw_text(S.f22, "★", x + 62, fy + 8, XW_LIME, 1, 0);
        draw_text(S.f22, tr("Favoris"), x + 88, fy + 10, 0xffffff, 0, 0);
      }
      for (int k = 0; k < XFAV.n; k++) {
        int ry = fy + rh * (k + 1);
        if (ry + rh > my + mh - 10) break;
        int on = XS.focus ? !strcmp(XS.path, XFAV.path[k]) : XS.fav_on && k == XS.fav_sel;
        if (on) {
          if (g_mac) fill_round(x + 12, ry, XW_NAV - 24, rh - 6, 8, XS.focus ? 0xffffff : XW_ACC, XS.focus ? 22 : 220);
          else {
            fill_round(x + 10, ry, XW_NAV - 20, rh - 6, 6, 0xffffff, XS.focus ? 16 : 26);
            if (!XS.focus) fill_round(x + 12, ry + 13, 4, rh - 32, 2, XW_ACC, 255);
          }
        }
        draw_text(S.f22, "★", x + 85, ry + 10, XW_LIME, 1, 0);
        draw_text(S.f22, xfav_name(k), x + 112, ry + 10, 0xffffff, 0, XW_NAV - 130);
      }
    }
  }

  int cx = x + XW_NAV + 1, cw = w - XW_NAV - 1;
  char status[300] = "";
  if (!XS.focus) {
    /* Ce PC : peripheriques et lecteurs, en tuiles */
    int gy = my + 22;
    draw_text(S.f22, "⌄", cx + 30, gy, 0xc8c8c8, 1, 0);
    draw_text(S.f22, tr("Périphériques et lecteurs"), cx + 50, gy, 0xffffff, 0, 0);
    if (!XS.nst) draw_text(S.f26, "…", cx + 50, gy + 60, 0x9d9d9d, 0, 0);
    int tw = (cw - 90) / 2, tht = 132, cols = 2;
    for (int i = 0; i < XS.nst; i++) {
      int tx = cx + 30 + (i % cols) * (tw + 30), tyy = gy + 54 + (i / cols) * (tht + 20);
      if (tyy + tht > my + mh) break;
      int on = i == XS.st_sel && !XS.fav_on;
      if (on) {
        fill_round(tx, tyy, tw, tht, 8, XW_ACC, 40);
        outline_round(tx, tyy, tw, tht, 8, 2, XW_ACC, 200);
      } else fill_round(tx, tyy, tw, tht, 8, 0xffffff, 8);
      xw_store_icon(i, tx + 20, tyy + 22, 84);
      draw_text(S.f26, XS.st[i].name, tx + 126, tyy + 16, 0xffffff, 0, tw - 146);
      if (!strcmp(XS.st[i].path, "/mnt/disc")) {
        if (XS.st[i].total > 0) {
          char b[32], line[160];
          xpl_size_str(XS.st[i].total, b, sizeof b);
          snprintf(line, sizeof line, "%s  ·  %s", b, tr("lecture seule"));
          draw_text(S.f22, line, tx + 126, tyy + 64, 0x9d9d9d, 0, tw - 146);
          draw_text(S.f22, tr("△  Copier le jeu (ps5-app-dumper), fouiller"), tx + 126, tyy + 92, XW_ACC, 0, tw - 146);
        } else draw_text(S.f22, tr("Aucun disque dans le lecteur"), tx + 126, tyy + 64, 0x9d9d9d, 0, tw - 146);
      } else if (XS.st[i].total > 0) {
        double used = 1.0 - (double)XS.st[i].avail / XS.st[i].total;
        int bw = tw - 150;
        xw_rect(tx + 126, tyy + 64, bw, 16, C_TRACK, 255);
        xw_rect(tx + 126, tyy + 64, (int)(bw * (used < 0 ? 0 : used > 1 ? 1 : used)), 16, used > 0.9 ? 0xda3b3b : C_USED, 255);
        char a[32], b[32], line[120];
        xpl_size_str(XS.st[i].avail, a, sizeof a);
        xpl_size_str(XS.st[i].total, b, sizeof b);
        snprintf(line, sizeof line, tr("%s libres sur %s"), a, b);
        draw_text(S.f22, line, tx + 126, tyy + 88, 0x9d9d9d, 0, tw - 146);
      } else draw_text(S.f22, XS.st[i].path[0] ? XS.st[i].path : "/", tx + 126, tyy + 64, 0x9d9d9d, 0, tw - 146);
    }
    if (XFAV.n) {                                /* dossiers favoris, sous les peripheriques */
      int rows = (XS.nst + cols - 1) / cols;
      int fy = gy + 54 + rows * (tht + 20) + 6;
      if (fy + 40 < my + mh) {
        draw_text(S.f22, "⌄", cx + 30, fy, 0xc8c8c8, 1, 0);
        draw_text(S.f22, tr("Dossiers favoris"), cx + 50, fy, 0xffffff, 0, 0);
        int fw = (cw - 120) / 3, fh = 86;
        for (int k = 0; k < XFAV.n; k++) {
          int fx = cx + 30 + (k % 3) * (fw + 30), fyy = fy + 44 + (k / 3) * (fh + 16);
          if (fyy + fh > my + mh) break;
          int on = XS.fav_on && k == XS.fav_sel;
          if (on) {
            fill_round(fx, fyy, fw, fh, 8, XW_ACC, 40);
            outline_round(fx, fyy, fw, fh, 8, 2, XW_ACC, 200);
          } else fill_round(fx, fyy, fw, fh, 8, 0xffffff, 8);
          draw_text(S.f36, "★", fx + 38, fyy + 20, XW_LIME, 1, 0);
          draw_text(S.f26, xfav_name(k), fx + 70, fyy + 12, 0xffffff, 0, fw - 90);
          draw_text(S.f22, XFAV.path[k], fx + 70, fyy + 50, 0x9d9d9d, 0, fw - 90);
        }
      }
    }
    snprintf(status, sizeof status, tr("%d éléments"), XS.nst + XFAV.n);
  } else {
    /* dossier : vue Details (Nom, Modifie le, Type, Taille, Droits) */
    int hy = my + 10, hh = 44;
    int c_size = cx + cw - 260, c_perm = cx + cw - 230, c_type = cx + cw - 700, c_date = cx + cw - 1000;
    static const char *const COLS[4] = { "Nom", "Modifié le", "Type", "Taille" };
    int colx[4] = { cx + 70, c_date, c_type, c_size - 120 };
    for (int i = 0; i < 4; i++) {
      draw_text(S.f22, COLS[i], colx[i], hy + 8, 0xc8c8c8, 0, 0);
      if (i) xw_rect(colx[i] - 16, hy + 8, 1, hh - 16, 0xffffff, 30);
    }
    xw_rect(c_perm - 16, hy + 8, 1, hh - 16, 0xffffff, 30);
    draw_text(S.f22, "Attributs", c_perm, hy + 8, 0xc8c8c8, 0, 0);
    draw_text(S.f22, "˄", colx[0] + 200, hy - 6, 0x8a8a8a, 1, 0);
    int ly = hy + hh + 4, lr = 48, vis = (my + mh - ly - 8) / lr;
    if (vis < 1) vis = 1;
    if (XS.sel < XS.top) XS.top = XS.sel;
    if (XS.sel >= XS.top + vis) XS.top = XS.sel - vis + 1;
    if (!XS.nit) draw_text(S.f22, tr("Ce dossier est vide."), cx + cw / 2, ly + 40, 0x9d9d9d, 1, 0);
    for (int i = XS.top; i < XS.nit && i < XS.top + vis; i++) {
      const XItem *t = &XS.it[i];
      int ry = ly + (i - XS.top) * lr, on = i == XS.sel;
      if (g_mac && !on && (i & 1)) xw_rect(cx + 10, ry, cw - 34, lr - 4, 0xffffff, 7);
      int mk = xm_is(t->name);
      if (mk && !on) fill_round(cx + 10, ry, cw - 34, lr - 4, g_mac ? 7 : 5, XW_LIME, 34);
      if (on) fill_round(cx + 10, ry, cw - 34, lr - 4, g_mac ? 7 : 5, XW_ACC, g_mac ? 215 : 52);
      xw_item_icon(t, cx + 26, ry + 8, 28);
      if (mk) {                                  /* coche, en bas a droite de l'icone */
        fill_round(cx + 42, ry + 22, 22, 22, 11, XW_LIME, 255);
        draw_text(S.f22, "✓", cx + 53, ry + 17, 0x10140c, 1, 0);
      }
      int namew = c_date - 30 - colx[0];
      if (t->title[0]) {
        int tw = draw_text(S.f22, t->title, colx[0], ry + 9, 0xffffff, 0, namew);
        if (tw + 20 < namew) draw_text(S.f22, t->name, colx[0] + tw + 14, ry + 9, 0x8a8a8a, 0, namew - tw - 14);
      } else draw_text(S.f22, t->name, colx[0], ry + 9, 0xffffff, 0, namew);
      if (t->mtime > 0) {
        char d[40];
        time_t mt = (time_t)t->mtime;
        struct tm *tm = localtime(&mt);
        if (tm) { strftime(d, sizeof d, "%d/%m/%Y %H:%M", tm); draw_text(S.f22, d, c_date, ry + 9, 0x9d9d9d, 0, 0); }
      }
      char ty2[64];
      xw_type(t, ty2, sizeof ty2);
      draw_text(S.f22, ty2, c_type, ry + 9, 0x9d9d9d, 0, c_size - 140 - c_type);
      char sz[32] = "";
      if (t->size >= 0) xpl_size_str(t->size, sz, sizeof sz);
      else if (t->size == -3) snprintf(sz, sizeof sz, "…");
      if (sz[0]) draw_text(S.f22, sz, c_size, ry + 9, 0x9d9d9d, 2, 0);
      if (t->perm[0]) draw_text(S.f22, t->perm, c_perm, ry + 9, 0x7a7a7a, 0, 0);
    }
    if (XS.nit > vis) {
      int lh = vis * lr - 4, kh = lh * vis / XS.nit, ky = ly + (lh - kh) * XS.top / (XS.nit - vis);
      if (kh < 30) kh = 30;
      fill_round(cx + cw - 14, ky, 5, kh, 2, 0x9d9d9d, 200);
    }
    int ns = snprintf(status, sizeof status, tr("%d éléments"), XS.nit);
    if (xm_count() && ns > 0 && ns < (int)sizeof status) {
      snprintf(status + ns, sizeof status - ns, "    |    ");
      size_t l = strlen(status);
      snprintf(status + l, sizeof status - l, tr("%d éléments sélectionnés"), xm_count());
    } else if (XS.nit && XS.sel < XS.nit && ns > 0 && ns < (int)sizeof status) {
      const XItem *t = &XS.it[XS.sel];
      char sz[32] = "";
      if (t->size >= 0) xpl_size_str(t->size, sz, sizeof sz);
      snprintf(status + ns, sizeof status - ns, "    |    %s%s%s", tr("1 élément sélectionné"), sz[0] ? "    " : "", sz);
      if (t->dir && t->files >= 0) {
        size_t l = strlen(status);
        snprintf(status + l, sizeof status - l, tr("  ·  %lld fichiers"), t->files);
      }
    }
  }

  if (xw_clip[0]) {                              /* presse-papiers */
    size_t l = strlen(status);
    char what[300];
    if (XCB.n > 1) snprintf(what, sizeof what, tr("%d éléments"), XCB.n);
    else snprintf(what, sizeof what, "%s", strrchr(xw_clip, '/') ? strrchr(xw_clip, '/') + 1 : xw_clip);
    snprintf(status + l, sizeof status - l, "    |    %s : %s (%s)", tr("Presse-papiers"), what, tr(xw_clip_cut ? "coupé" : "copié"));
  }
  /* barre d'etat */
  int sy = y + h - sb;
  draw_text(S.f22, status, x + 24, sy + 6, 0xc8c8c8, 0, w - 700);
  {
    static char info[160];
    static Uint32 info_t;
    if (!info_t || SDL_GetTicks() - info_t > 5000) {
      char ip[64]; long long mb; int tc;
      plat_sysinfo(ip, sizeof ip, &mb, &tc);
      info[0] = 0;
      if (ip[0]) snprintf(info, sizeof info, "%s", ip);
      if (mb >= 0) {
        size_t l = strlen(info);
        snprintf(info + l, sizeof info - l, "%s", l ? "    " : "");
        l = strlen(info);
        snprintf(info + l, sizeof info - l, mb >= 10240 ? tr("%lld Go libres") : tr("%lld Mo libres"), mb >= 10240 ? mb / 1024 : mb);
      }
      if (tc > 0) { size_t l = strlen(info); snprintf(info + l, sizeof info - l, "    %d°C", tc); }
      info_t = SDL_GetTicks();
    }
    int iw = draw_text(S.f22, "☰  ▦", x + w - 24, sy + 6, 0xc8c8c8, 2, 0);
    draw_text(S.f22, info, x + w - 24 - iw - 30, sy + 6, 0x9d9d9d, 2, 0);
  }
}

/* ===== XPLORER + : analyse d'un fichier ou d'un dossier =====
   identifier le format, interpreter ses en-tetes (formats PS4/PS5 compris), decompresser ou decoder
   ce qui est emballe, reveler ce qui est cache dedans et dire en clair a quoi il sert. */
#include <zlib.h>
#include <stdarg.h>
enum { XT_ANA, XT_MAP, XT_TXT, XT_HEX, XT_STR, XT_DEC, XT_COUNT };
static const char *const XT_NAMES[XT_COUNT] = { "Analyse", "Carte", "Texte", "Hexadécimal", "Chaînes", "Décodé" };
#define XA_MAX 2000
#define XA_STR_MAX 200000
static struct {
  char head[300], sub[400];
  int n;
  char k[XA_MAX][56];
  char v[XA_MAX][300];
  unsigned char *dec;
  long declen;
  char decwhat[96];
  int tab, top[XT_COUNT], isdir;
  int *soff, *slen, nstr, nstr16;
  char hints[400];
} XA;

static uint16_t xa16(const unsigned char *p, int be) { return be ? (uint16_t)((p[0] << 8) | p[1]) : (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t xa32(const unsigned char *p, int be) {
  return be ? ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]
            : (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t xa64(const unsigned char *p, int be) {
  return be ? ((uint64_t)xa32(p, 1) << 32) | xa32(p + 4, 1) : (uint64_t)xa32(p, 0) | ((uint64_t)xa32(p + 4, 0) << 32);
}
static void xa_add(const char *k, const char *fmt, ...) {
  if (XA.n >= XA_MAX) return;
  snprintf(XA.k[XA.n], sizeof XA.k[0], "%s", k[0] ? tr(k) : "");
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(XA.v[XA.n], sizeof XA.v[0], fmt, ap);
  va_end(ap);
  XA.n++;
}
static void xa_sep(const char *title) { xa_add("", "§%s", tr(title)); }      /* titre de partie */
static void xa_size(long long n, char *o, size_t on) {
  char s[32];
  xpl_size_str(n, s, sizeof s);
  snprintf(o, on, "%s (%lld %s)", s, n, tr("octets"));
}
static void xa_cstr(const unsigned char *p, long max, char *o, size_t on) {   /* texte imprimable borne */
  size_t k = 0;
  for (long i = 0; i < max && p[i] && k < on - 1; i++) {
    char c = p[i] >= 32 && p[i] < 127 ? (char)p[i] : p[i] >= 0x80 ? (char)p[i] : '.';
    o[k++] = c;
  }
  o[k] = 0;
}
static int xa_has(const char *hay, const char *needle) {   /* recherche sans tenir compte des majuscules */
  size_t n = strlen(needle);
  for (; *hay; hay++) if (!strncasecmp(hay, needle, n)) return 1;
  return 0;
}

/* nature d'un contenu d'apres ses premiers octets (signature) */
static const char *xa_kind(const unsigned char *b, long n) {
  if (n >= 4 && !memcmp(b, "\x7f" "ELF", 4)) return "Programme ELF";
  if (n >= 4 && !memcmp(b, "\x4f\x15\x3d\x1d", 4)) return "Exécutable signé PS4 (SELF)";
  if (n >= 4 && !memcmp(b, "\x54\x14\xf5\xee", 4)) return "Exécutable signé PS5 (SELF)";
  if (n >= 4 && !memcmp(b, "\x7f" "CNT", 4)) return "Paquet PS4 (PKG)";
  if (n >= 4 && !memcmp(b, "\x7f" "FIH", 4)) return "Paquet PS5 (PKG)";
  if (n >= 4 && !memcmp(b, "\0PSF", 4)) return "Fiche de jeu (param.sfo)";
  if (n >= 8 && !memcmp(b, "\x89" "PNG\r\n\x1a\n", 8)) return "Image PNG";
  if (n >= 3 && !memcmp(b, "\xff\xd8\xff", 3)) return "Image JPEG";
  if (n >= 6 && (!memcmp(b, "GIF87a", 6) || !memcmp(b, "GIF89a", 6))) return "Image GIF";
  if (n >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WEBP", 4)) return "Image WebP";
  if (n >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) return "Son WAV / ATRAC9";
  if (n >= 30 && !memcmp(b, "BM", 2) && xa32(b + 2, 0) > 26) return "Image BMP";
  if (n >= 4 && !memcmp(b, "DDS ", 4)) return "Texture DDS";
  if (n >= 4 && !memcmp(b, "GNF ", 4)) return "Texture GNF (PS4/PS5)";
  if (n >= 4 && !memcmp(b, "PK\3\4", 4)) return "Archive ZIP";
  if (n >= 6 && !memcmp(b, "7z\xbc\xaf\x27\x1c", 6)) return "Archive 7-Zip";
  if (n >= 4 && !memcmp(b, "Rar!", 4)) return "Archive RAR";
  if (n >= 3 && !memcmp(b, "\x1f\x8b\x08", 3)) return "Données compressées gzip";
  if (n >= 2 && b[0] == 0x78 && (b[1] == 0x01 || b[1] == 0x5e || b[1] == 0x9c || b[1] == 0xda)) return "Flux compressé zlib";
  if (n >= 4 && !memcmp(b, "\x28\xb5\x2f\xfd", 4)) return "Données compressées zstd";
  if (n >= 6 && !memcmp(b, "\xfd" "7zXZ", 6)) return "Données compressées xz";
  if (n >= 3 && !memcmp(b, "BZh", 3)) return "Données compressées bzip2";
  if (n >= 263 && !memcmp(b + 257, "ustar", 5)) return "Archive TAR";
  if (n >= 16 && !memcmp(b, "SQLite format 3", 16)) return "Base de données SQLite";
  if (n >= 64 && !memcmp(b, "MZ", 2)) return "Programme Windows (EXE / DLL)";
  if (n >= 4 && !memcmp(b, "%PDF", 4)) return "Document PDF";
  if (n >= 3 && !memcmp(b, "ID3", 3)) return "Son MP3";
  if (n >= 2 && b[0] == 0xff && (b[1] & 0xe0) == 0xe0 && (b[1] & 0x06)) return "Son MP3";
  if (n >= 4 && !memcmp(b, "OggS", 4)) return "Son Ogg";
  if (n >= 4 && !memcmp(b, "fLaC", 4)) return "Son FLAC";
  if (n >= 12 && !memcmp(b + 4, "ftyp", 4)) return "Vidéo MP4";
  if (n >= 4 && !memcmp(b, "\x1a\x45\xdf\xa3", 4)) return "Vidéo MKV / WebM";
  if (n >= 0x8006 && !memcmp(b + 0x8001, "CD001", 5)) return "Image disque ISO";
  for (long o = 0x8001; o + 5 <= n && o < 0x8001 + 16 * 2048; o += 2048)   /* descripteurs de volume UDF */
    if (!memcmp(b + o, "BEA01", 5) || !memcmp(b + o, "NSR02", 5) || !memcmp(b + o, "NSR03", 5)) return "Disque UDF (DVD / Blu-ray)";
  if (n >= 6 && !memcmp(b, "SCECDF", 6)) return "Fiche de jeu enveloppée (SCECDF)";
  if (n >= 4 && !memcmp(b, "\xca\xfe\xba\xbe", 4)) return "Programme Java / macOS";
  if (n >= 4 && !memcmp(b, "\0asm", 4)) return "Module WebAssembly";
  if (n >= 4 && !memcmp(b, "\xd0\xcf\x11\xe0", 4)) return "Document Office (ancien)";
  if (n >= 3 && !memcmp(b, "\xef\xbb\xbf", 3)) return "Texte UTF-8 (avec BOM)";
  if (n >= 2 && (!memcmp(b, "\xff\xfe", 2) || !memcmp(b, "\xfe\xff", 2))) return "Texte UTF-16";
  if (n >= 2 && !memcmp(b, "#!", 2)) return "Script";
  if (n >= 5 && !memcmp(b, "<?xml", 5)) return "Document XML";
  return NULL;
}
static int xa_is_text(const unsigned char *b, long n) {
  if (n <= 0) return 0;
  long bad = 0, m = n < 8192 ? n : 8192;
  for (long i = 0; i < m; i++) { unsigned char c = b[i]; if (c == 0 || c < 9 || (c > 13 && c < 32 && c != 27)) bad++; }
  return bad * 50 < m;
}
static int xa_utf8_ok(const unsigned char *b, long n) {
  for (long i = 0; i < n;) {
    unsigned char c = b[i];
    int k = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
    if (k < 0) return 0;
    if (i + k >= n && k) return 1;                /* coupe en fin de lecture */
    for (int j = 1; j <= k; j++) if ((b[i + j] & 0xc0) != 0x80) return 0;
    i += k + 1;
  }
  return 1;
}
static double xa_entropy(const unsigned char *b, long n) {
  if (n <= 0) return 0;
  long c[256] = { 0 };
  for (long i = 0; i < n; i++) c[b[i]]++;
  double h = 0;
  for (int i = 0; i < 256; i++) if (c[i]) { double p = (double)c[i] / n; h -= p * log(p) / log(2.0); }
  return h;
}

/* chaines lisibles (5 caracteres ou plus) : ce que le fichier dit de lui-meme */
static void xa_strings(const unsigned char *b, long n) {
  if (!XA.soff) { XA.soff = malloc(XA_STR_MAX * sizeof(int)); XA.slen = malloc(XA_STR_MAX * sizeof(int)); }
  XA.nstr = 0;
  if (!XA.soff || !XA.slen) return;
  long s = -1;
  for (long i = 0; i <= n && XA.nstr < XA_STR_MAX; i++) {
    int ok = i < n && ((b[i] >= 32 && b[i] < 127) || b[i] == '\t');
    if (ok && s < 0) s = i;
    if (!ok && s >= 0) {
      if (i - s >= 5) { XA.soff[XA.nstr] = (int)s; XA.slen[XA.nstr] = (int)(i - s); XA.nstr++; }
      s = -1;
    }
  }
  XA.nstr16 = 0;
  for (int par = 0; par < 2; par++) {            /* texte UTF-16 (Windows, Sony) : caractere puis octet nul */
    s = -1;
    for (long i = par; i + 1 <= n && XA.nstr < XA_STR_MAX; i += 2) {
      int ok = i + 1 < n && b[i + 1] == 0 && ((b[i] >= 32 && b[i] < 127) || b[i] == '\t');
      if (ok && s < 0) s = i;
      if (!ok && s >= 0) {
        if ((i - s) / 2 >= 5) { XA.soff[XA.nstr] = (int)s; XA.slen[XA.nstr] = -(int)((i - s) / 2); XA.nstr++; XA.nstr16++; }
        s = -1;
      }
    }
  }
}
/* une chaine, en texte simple (UTF-16 converti) */
static void xa_str_get(const unsigned char *b, int i, char *o, size_t on) {
  int l = XA.slen[i], u = l < 0;
  if (u) l = -l;
  size_t k = 0;
  for (int j = 0; j < l && k < on - 1; j++) o[k++] = (char)b[XA.soff[i] + (u ? j * 2 : j)];
  o[k] = 0;
}
/* indices de fonction trouves dans les chaines */
static void xa_hints(const unsigned char *b) {
  static const struct { const char *kw, *what; } K[] = {
    { "ftp", "serveur FTP" }, { "socket", "réseau" }, { "listen", "réseau (attend des connexions)" },
    { "http", "web (HTTP)" }, { "curl", "téléchargement" }, { "klog", "journal système" },
    { "gdb", "débogage" }, { "ptrace", "contrôle d'autres processus" }, { "kstuff", "kstuff (patchs du système)" },
    { "etahen", "etaHEN" }, { "elfldr", "chargeur ELF" }, { "jailbreak", "jailbreak" }, { "kernel_base", "exploit système" },
    { "kdata", "mémoire système" }, { "sceKernel", "fonctions système Sony" }, { "libkernel", "bibliothèque système PlayStation" },
    { "sceRegMgr", "registre système" }, { "shellcore", "ShellCore (interface de la console)" }, { "SceShellUI", "interface de la console" },
    { "nmount", "montage de disques" }, { "/mnt/usb", "clés USB" }, { "/dev/sflash", "mémoire flash système" },
    { "sqlite", "base de données" }, { "app.db", "liste des applications" }, { "sceAppInst", "installation d'applications" },
    { "fself", "exécutables non signés (fself)" }, { "fpkg", "paquets non officiels (fpkg)" }, { "notification", "notifications à l'écran" },
    { "sceSysmodule", "modules système" }, { "SDL", "interface graphique (SDL)" }, { "OpenGL", "rendu 3D" },
    { "cheat", "codes de triche" }, { "patch", "correctifs" }, { "decrypt", "déchiffrement" }, 
    { "sha256", "empreintes SHA-256" },  { "password", "mots de passe" }, 
    { "ps5", "PS5" }, { "ps4", "PS4" }, { "orbis", "système Orbis (PS4)" }, { "prospero", "système Prospero (PS5)" },
  };
  int seen[sizeof K / sizeof K[0]] = { 0 }, got = 0;
  XA.hints[0] = 0;
  char tmp[160];
  for (int i = 0; i < XA.nstr; i++) {
    xa_str_get(b, i, tmp, sizeof tmp);
    for (size_t k = 0; k < sizeof K / sizeof K[0]; k++)
      if (!seen[k] && xa_has(tmp, K[k].kw)) { seen[k] = 1; got++; }
  }
  for (size_t k = 0; k < sizeof K / sizeof K[0]; k++) {
    if (!seen[k]) continue;
    int dup = 0;                                 /* deux mots, meme sens : une seule fois */
    for (size_t j = 0; j < k; j++) if (seen[j] && !strcmp(K[j].what, K[k].what)) dup = 1;
    if (dup) continue;
    size_t l = strlen(XA.hints);
    snprintf(XA.hints + l, sizeof XA.hints - l, "%s%s", l ? ", " : "", tr(K[k].what));
  }
  (void)got;
}

static void xa_sfo(const unsigned char *b, long n, char *title, size_t tn, char *tid, size_t tidn, char *cat, size_t cn) {
  if (n < 20 || memcmp(b, "\0PSF", 4)) return;
  uint32_t kt = xa32(b + 8, 0), dt = xa32(b + 12, 0), cnt = xa32(b + 16, 0);
  xa_sep("Fiche de jeu (param.sfo)");
  for (uint32_t i = 0; i < cnt && i < 200; i++) {
    long e = 20 + (long)i * 16;
    if (e + 16 > n) break;
    uint16_t ko = xa16(b + e, 0), fmt = xa16(b + e + 2, 0);
    uint32_t len = xa32(b + e + 4, 0), off = xa32(b + e + 12, 0);
    if (kt + ko >= n || dt + off >= n) continue;
    char key[64], val[260];
    xa_cstr(b + kt + ko, n - kt - ko, key, sizeof key);
    const unsigned char *v = b + dt + off;
    if (fmt == 0x0404 && dt + off + 4 <= n) {
      uint32_t u = xa32(v, 0);
      if (!strcmp(key, "SYSTEM_VER")) snprintf(val, sizeof val, "%x.%02x  (%s)", u >> 24, (u >> 16) & 0xff, tr("firmware minimum"));
      else snprintf(val, sizeof val, "%u  (0x%x)", u, u);
    } else {
      long m = len < sizeof val ? len : sizeof val - 1;
      if (dt + off + m > n) m = n - dt - off;
      xa_cstr(v, m, val, sizeof val);
    }
    if (!strcmp(key, "TITLE") && title) snprintf(title, tn, "%s", val);
    if (!strcmp(key, "TITLE_ID") && tid) snprintf(tid, tidn, "%s", val);
    if (!strcmp(key, "CATEGORY") && cat) snprintf(cat, cn, "%s", val);
    if (!strcmp(key, "CATEGORY")) {
      static const struct { const char *c, *m; } C[] = { { "gd", "jeu" }, { "gp", "mise à jour de jeu" }, { "ac", "contenu additionnel" },
        { "gde", "application" }, { "gdc", "application" }, { "gda", "application système" }, { "gdk", "application" } };
      for (size_t c = 0; c < sizeof C / sizeof C[0]; c++)
        if (!strcmp(val, C[c].c)) { size_t l = strlen(val); snprintf(val + l, sizeof val - l, "  (%s)", tr(C[c].m)); }
    }
    xa_add(key, "%s", val);
  }
}
static const char *xa_cat_name(const char *c) {
  return !strcmp(c, "gd") ? "Jeu" : !strcmp(c, "gp") ? "Mise à jour" : !strcmp(c, "ac") ? "Contenu additionnel" : "Application";
}

static void xa_elf(const unsigned char *b, long n, int *payload, int *sony) {
  int cls = b[4], be = b[5] == 2;
  static const struct { int v; const char *m; } ABI[] = { { 0, "System V" }, { 3, "Linux" }, { 9, "FreeBSD (base de la PS4 et de la PS5)" } };
  const char *abi = "autre";
  for (size_t i = 0; i < sizeof ABI / sizeof ABI[0]; i++) if (ABI[i].v == b[7]) abi = ABI[i].m;
  xa_sep("Programme ELF");
  xa_add("Format", "%s, %s, %s %s", cls == 2 ? "64 bits" : "32 bits", tr(be ? "gros-boutiste" : "petit-boutiste"), tr("système"), tr(abi));
  if (cls != 2 || n < 64) return;
  uint16_t type = xa16(b + 16, be), mach = xa16(b + 18, be);
  uint64_t entry = xa64(b + 24, be), phoff = xa64(b + 32, be), shoff = xa64(b + 40, be);
  uint16_t phes = xa16(b + 54, be), phn = xa16(b + 56, be), shes = xa16(b + 58, be), shn = xa16(b + 60, be), shs = xa16(b + 62, be);
  const char *tn = type == 1 ? "objet relogeable (.o)" : type == 2 ? "exécutable" : type == 3 ? "exécutable relogeable ou bibliothèque"
                 : type == 4 ? "vidage mémoire (après un plantage)" : type == 0xfe00 ? "exécutable Sony (SCE_EXEC)"
                 : type == 0xfe10 ? "exécutable Sony dynamique (eboot)" : type == 0xfe18 ? "module Sony (PRX / SPRX)"
                 : type == 0xfe0c ? "bibliothèque de liaison Sony" : "inconnu";
  *sony = type >= 0xfe00;
  xa_add("Type", "%s  (0x%x)", tr(tn), type);
  xa_add("Processeur", "%s", tr(mach == 62 ? "x86-64 (celui de la PS4 et de la PS5)" : mach == 183 ? "ARM 64 bits" : mach == 3 ? "x86 32 bits" : mach == 40 ? "ARM" : "autre"));
  xa_add("Point d'entrée", "0x%llx", (unsigned long long)entry);
  long long mem = 0;
  int loads = 0, wx = 0, dyn = 0, scep = 0;
  char interp[128] = "";
  for (int i = 0; i < phn && i < 64; i++) {
    uint64_t o = phoff + (uint64_t)i * phes;
    if (o + 56 > (uint64_t)n) break;
    uint32_t pt = xa32(b + o, be), fl = xa32(b + o + 4, be);
    uint64_t poff = xa64(b + o + 8, be), fsz = xa64(b + o + 32, be), msz = xa64(b + o + 40, be);
    if (pt == 1) { loads++; mem += (long long)msz; if ((fl & 1) && (fl & 2)) wx = 1; }
    if (pt == 2) dyn = 1;
    if (pt == 3 && poff + fsz <= (uint64_t)n) xa_cstr(b + poff, (long)fsz, interp, sizeof interp);
    if (pt >= 0x61000000 && pt <= 0x61000010) scep = 1;
  }
  char ms[64];
  xa_size(mem, ms, sizeof ms);
  xa_add("Segments", "%u  ·  %d %s  ·  %s %s", phn, loads, tr("chargés en mémoire"), ms, tr("une fois lancé"));
  if (interp[0]) xa_add("Chargeur demandé", "%s", interp);
  xa_add("Liens", "%s", tr(dyn ? "dynamique : utilise des bibliothèques du système" : "statique : tout est inclus, il marche seul"));
  if (scep) xa_add("Marques Sony", "%s", tr("paramètres de processus ou de module PlayStation présents"));
  if (wx) xa_add("Mémoire", "%s", tr("une zone à la fois modifiable et exécutable (courant pour un payload)"));
  /* sections et bibliotheques necessaires */
  if (shoff && shn && shs < shn && shoff + (uint64_t)shn * shes <= (uint64_t)n) {
    uint64_t so = shoff + (uint64_t)shs * shes, stro = xa64(b + so + 24, be), strsz = xa64(b + so + 32, be);
    char names[300] = "";
    uint64_t dyno = 0, dyns = 0, dstr = 0;
    for (int i = 0; i < shn && stro + strsz <= (uint64_t)n; i++) {
      uint64_t s = shoff + (uint64_t)i * shes;
      uint32_t nm = xa32(b + s, be);
      if (nm >= strsz) continue;
      char sn[48];
      xa_cstr(b + stro + nm, (long)(strsz - nm), sn, sizeof sn);
      if (!sn[0]) continue;
      if (!strcmp(sn, ".dynamic")) { dyno = xa64(b + s + 24, be); dyns = xa64(b + s + 32, be); }
      if (!strcmp(sn, ".dynstr")) dstr = xa64(b + s + 24, be);
      size_t l = strlen(names);
      if (l < sizeof names - 50) snprintf(names + l, sizeof names - l, "%s%s", l ? " " : "", sn);
    }
    xa_add("Sections", "%u  ·  %s", shn, names);
    if (dyno && dstr && dyno + dyns <= (uint64_t)n) {
      char libs[300] = "";
      for (uint64_t d = dyno; d + 16 <= dyno + dyns; d += 16) {
        uint64_t tag = xa64(b + d, be), val = xa64(b + d + 8, be);
        if (!tag) break;
        if (tag == 1 && dstr + val < (uint64_t)n) {
          char ln[64];
          xa_cstr(b + dstr + val, n - (long)(dstr + val), ln, sizeof ln);
          size_t l = strlen(libs);
          if (l < sizeof libs - 70) snprintf(libs + l, sizeof libs - l, "%s%s", l ? ", " : "", ln);
        }
      }
      if (libs[0]) xa_add("Bibliothèques", "%s", libs);
    }
  } else if (shn) xa_add("Sections", "%u  (%s)", shn, tr("table hors de la partie lue"));
  *payload = mach == 62 && (type == 2 || type == 3) && (b[7] == 9 || b[7] == 0) && !interp[0];
}

static json_t *xa_find_json(const unsigned char *b, long n, const char *key) {
  char want[64];
  snprintf(want, sizeof want, "\"%s\"", key);
  size_t wl = strlen(want);
  for (long i = 0; i + (long)wl < n; i++) {
    if (b[i] != '"' || memcmp(b + i, want, wl)) continue;
    for (long st = i - 1, tries = 0; st >= 0 && i - st < 65536 && tries < 64; st--) {   /* debut de l'objet */
      if (b[st] != '{') continue;
      tries++;
      json_error_t err;
      json_t *j = json_loadb((const char *)b + st, (size_t)(n - st), JSON_DISABLE_EOF_CHECK, &err);
      if (j && json_is_object(j) && json_object_get(j, key)) return j;
      if (j) json_decref(j);
    }
  }
  return NULL;
}
/* "0x0820000000000000" -> "8.20" */
static void xa_fw(const char *v, char *o, size_t on) {
  unsigned long long x = v ? strtoull(v, NULL, 16) : 0;
  if (!x) { snprintf(o, on, "%s", v ? v : "?"); return; }
  snprintf(o, on, "%llx.%02llx", (x >> 56) & 0xff, (x >> 48) & 0xff);
}
/* fiche d'application PS5 trouvee dans un paquet ou sur un disque */
static int xa_param5(const unsigned char *b, long n, char *title, size_t tn) {
  json_t *j = xa_find_json(b, n, "localizedParameters");
  if (!j) return 0;
  xa_sep("Fiche d'application PS5 (param.json, en clair)");
  json_t *lp = json_object_get(j, "localizedParameters");
  const char *dl = json_string_value(json_object_get(lp, "defaultLanguage"));
  const char *nm = dl ? json_string_value(json_object_get(json_object_get(lp, dl), "titleName")) : NULL;
  const char *loc = json_string_value(json_object_get(json_object_get(lp, i18n_locale()), "titleName"));
  if (loc) nm = loc;
  if (nm) { xa_add("Titre", "%s", nm); snprintf(title, tn, "%s", nm); }
  static const char *const KEYS[] = { "titleId", "contentId", "contentVersion", "masterVersion", "sdkVersion", "applicationCategoryType" };
  for (size_t k = 0; k < sizeof KEYS / sizeof KEYS[0]; k++) {
    json_t *v = json_object_get(j, KEYS[k]);
    if (json_is_string(v)) xa_add(KEYS[k], "%s", json_string_value(v));
    else if (json_is_integer(v)) xa_add(KEYS[k], "%lld", (long long)json_integer_value(v));
  }
  const char *fw = json_string_value(json_object_get(j, "requiredSystemSoftwareVersion"));
  if (fw) { char f[32]; xa_fw(fw, f, sizeof f); xa_add("Firmware minimum", "%s", f); }
  int nl = 0;
  const char *key;
  json_t *v;
  json_object_foreach(lp, key, v) if (json_is_object(v)) nl++;
  if (nl) xa_add("Langues", "%d", nl);
  json_decref(j);
  return 1;
}
static void xa_pkg(const unsigned char *b, long n, char *title, size_t tn, char *cid, size_t cn) {
  xa_sep("Paquet PS4 (PKG)");
  if (n < 0x100) return;
  xa_cstr(b + 0x40, 36, cid, cn);
  char tid[16] = "";
  if (strlen(cid) >= 16) snprintf(tid, sizeof tid, "%.9s", cid + 7);
  uint32_t files = xa32(b + 0x0c, 1), entries = xa32(b + 0x10, 1), table = xa32(b + 0x18, 1);
  uint32_t drm = xa32(b + 0x70, 1), ct = xa32(b + 0x74, 1), cf = xa32(b + 0x78, 1);
  uint64_t body = xa64(b + 0x28, 1), csize = xa64(b + 0x38, 1);
  xa_add("Identifiant", "%s", cid);
  if (tid[0]) xa_add("Code du jeu", "%s", tid);
  const char *ctn = ct == 0x1a ? "jeu ou application (GD)" : ct == 0x1b ? "contenu additionnel (AC)" : ct == 0x1c ? "licence de contenu additionnel (AL)"
                  : ct == 0x1e ? "correctif (DP)" : "autre";
  xa_add("Contenu", "%s  (0x%x)", tr(ctn), ct);
  xa_add("Protection", "%s  (0x%x)", tr(drm == 0 ? "aucune" : drm == 0xf ? "licence PS4 nécessaire" : "autre"), drm);
  xa_add("Drapeaux", "0x%08x", cf);
  char s1[64], s2[64];
  xa_size((long long)body, s1, sizeof s1);
  xa_size((long long)csize, s2, sizeof s2);
  xa_add("Corps", "%s  ·  %s %s", s1, tr("contenu"), s2);
  xa_add("Fichiers", "%u  ·  %u %s", files, entries, tr("entrées dans la table"));
  for (uint32_t i = 0; i < entries && i < 256; i++) {   /* param.sfo est en clair dans la table : on le lit */
    uint64_t e = table + (uint64_t)i * 32;
    if (e + 32 > (uint64_t)n) break;
    uint32_t id = xa32(b + e, 1), off = xa32(b + e + 16, 1), sz = xa32(b + e + 20, 1);
    if (id == 0x1000 && (uint64_t)off + sz <= (uint64_t)n && !memcmp(b + off, "\0PSF", 4)) {
      xa_sfo(b + off, sz, title, tn, NULL, 0, NULL, 0);
      break;
    }
  }
}

static void xa_media(const unsigned char *b, long n, const char *kind) {
  if (!strcmp(kind, "Image PNG") && n >= 26) {
    static const char *const CT[] = { "gris", "?", "couleur", "palette", "gris + transparence", "?", "couleur + transparence" };
    xa_add("Dimensions", "%u × %u  ·  %u bits  ·  %s", xa32(b + 16, 1), xa32(b + 20, 1), b[24], tr(b[25] <= 6 ? CT[b[25]] : "?"));
  } else if (!strcmp(kind, "Image JPEG")) {
    for (long i = 2; i + 9 < n;) {
      if (b[i] != 0xff) { i++; continue; }
      unsigned char m = b[i + 1];
      if (m >= 0xc0 && m <= 0xc2) { xa_add("Dimensions", "%u × %u  ·  %u %s", xa16(b + i + 7, 1), xa16(b + i + 5, 1), b[i + 9], tr("canaux")); break; }
      if (m == 0xd8 || m == 0x01 || (m >= 0xd0 && m <= 0xd7)) { i += 2; continue; }
      i += 2 + xa16(b + i + 2, 1);
    }
  } else if (!strcmp(kind, "Image GIF")) xa_add("Dimensions", "%u × %u", xa16(b + 6, 0), xa16(b + 8, 0));
  else if (!strcmp(kind, "Image BMP")) xa_add("Dimensions", "%d × %d  ·  %u bits", (int)xa32(b + 18, 0), (int)xa32(b + 22, 0), xa16(b + 28, 0));
  else if (!strcmp(kind, "Texture DDS") && n >= 20) xa_add("Dimensions", "%u × %u", xa32(b + 16, 0), xa32(b + 12, 0));
  else if (!strcmp(kind, "Son WAV / ATRAC9") && n >= 60) {
    uint16_t fmt = xa16(b + 20, 0);
    int at9 = fmt == 0xfffe && !memcmp(b + 44, "\xd2\x42\xe1\x47", 4);
    xa_add("Son", "%s  ·  %u %s  ·  %u Hz", at9 ? "ATRAC9 (format PlayStation)" : fmt == 1 ? "PCM" : fmt == 0xfffe ? "PCM étendu" : "autre",
           xa16(b + 22, 0), tr("canaux"), xa32(b + 24, 0));
  } else if (!strcmp(kind, "Disque UDF (DVD / Blu-ray)")) {
    for (long o = 0x8001; o + 5 <= n && o < 0x8001 + 16 * 2048; o += 2048) {
      char id[6];
      memcpy(id, b + o, 5); id[5] = 0;
      if (id[0] >= 'A' && id[0] <= 'Z') xa_add("Descripteur", "%s  ·  %s 0x%lx", id, tr("à l'octet"), o - 1);
    }
    for (long o = 0; o + 512 <= n; o += 2048)  /* volume principal (etiquette 1) : nom du disque */
      if (b[o] == 1 && b[o + 1] == 0 && o >= 0x10000) {
        char vid[40];
        int l = b[o + 24 + 31];                  /* dstring : longueur dans le dernier octet */
        if (b[o + 24] == 8 && l > 1 && l < 32) {
          xa_cstr(b + o + 25, l - 1, vid, sizeof vid);
          xa_add("Nom du volume", "%s", vid);
          break;
        }
      }
  } else if (!strcmp(kind, "Image disque ISO")) {
    char vid[40];
    xa_cstr(b + 0x8028, 32, vid, sizeof vid);
    xa_add("Nom du volume", "%s", vid);
  } else if (!strcmp(kind, "Programme Windows (EXE / DLL)")) {
    uint32_t pe = xa32(b + 0x3c, 0);
    if (pe + 6 < (uint32_t)n && !memcmp(b + pe, "PE\0\0", 4))
      xa_add("Processeur", "%s", xa16(b + pe + 4, 0) == 0x8664 ? "x86-64" : xa16(b + pe + 4, 0) == 0x14c ? "x86 32 bits" : "autre");
  }
}

static void xa_archive(const unsigned char *b, long n, const char *kind) {
  char names[300] = "";
  int cnt = 0;
  if (!strcmp(kind, "Archive ZIP")) {
    for (long o = 0; o + 30 <= n && cnt < 4000 && !memcmp(b + o, "PK\3\4", 4);) {
      uint16_t fl = xa16(b + o + 6, 0), nl = xa16(b + o + 26, 0), el = xa16(b + o + 28, 0);
      uint32_t cs = xa32(b + o + 18, 0);
      char nm[80];
      xa_cstr(b + o + 30, nl < 79 ? nl : 79, nm, sizeof nm);
      size_t l = strlen(names);
      if (l < sizeof names - 90) snprintf(names + l, sizeof names - l, "%s%s", l ? ", " : "", nm);
      cnt++;
      if (fl & 8) break;                         /* taille inconnue ici : on s'arrete */
      o += 30 + nl + el + cs;
    }
  } else if (!strcmp(kind, "Archive TAR")) {
    for (long o = 0; o + 512 <= n && b[o] && cnt < 4000; cnt++) {
      char nm[101];
      xa_cstr(b + o, 100, nm, sizeof nm);
      long long sz = strtoll((const char *)b + o + 124, NULL, 8);
      size_t l = strlen(names);
      if (l < sizeof names - 110) snprintf(names + l, sizeof names - l, "%s%s", l ? ", " : "", nm);
      o += 512 + ((sz + 511) / 512) * 512;
    }
  } else if (!strcmp(kind, "Base de données SQLite") && n >= 100) {
    uint32_t ps = xa16(b + 16, 1);
    if (ps == 1) ps = 65536;
    xa_add("Pages", "%u × %u %s", xa32(b + 28, 1), ps, tr("octets"));
    for (long i = 0; i + 13 < n && cnt < 60; i++) {
      if (memcmp(b + i, "CREATE TABLE ", 13)) continue;
      long j = i + 13, k = 0;
      char nm[64];
      while (j < n && k < 63 && b[j] != '(' && b[j] != ' ' && b[j] != '\n') nm[k++] = b[j++];
      nm[k] = 0;
      size_t l = strlen(names);
      if (k && l < sizeof names - 70) snprintf(names + l, sizeof names - l, "%s%s", l ? ", " : "", nm);
      cnt++;
      i = j;
    }
    if (cnt) xa_add("Tables", "%d  ·  %s", cnt, names);
    return;
  } else return;
  if (cnt) xa_add("Contenu", "%d %s  ·  %s", cnt, tr("éléments vus"), names);
}

/* decompression ou decodage : ce qui est emballe est deballe */
static int xa_unpack(const unsigned char *b, long n, int gz) {
  if (!XA.dec) XA.dec = malloc(XF_MAX);
  if (!XA.dec) return 0;
  z_stream z;
  memset(&z, 0, sizeof z);
  if (inflateInit2(&z, gz ? 16 + MAX_WBITS : MAX_WBITS) != Z_OK) return 0;
  z.next_in = (Bytef *)b; z.avail_in = (uInt)n;
  z.next_out = XA.dec; z.avail_out = XF_MAX;
  int rc = inflate(&z, Z_NO_FLUSH);
  XA.declen = (long)z.total_out;
  inflateEnd(&z);
  return (rc == Z_OK || rc == Z_STREAM_END || rc == Z_BUF_ERROR) && XA.declen > 0;
}
static int xa_b64v(int c) {
  return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
       : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}
static int xa_text_decode(const unsigned char *b, long n) {   /* base64 ou hexadecimal ecrits en texte */
  long sig = 0, b64 = 0, hex = 0;
  for (long i = 0; i < n; i++) {
    unsigned char c = b[i];
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
    sig++;
    if (xa_b64v(c) >= 0 || c == '=') b64++;
    if (isxdigit(c)) hex++;
  }
  if (sig < 24) return 0;
  if (!XA.dec) XA.dec = malloc(XF_MAX);
  if (!XA.dec) return 0;
  XA.declen = 0;
  if (hex == sig && sig % 2 == 0) {
    int hi = -1;
    for (long i = 0; i < n && XA.declen < XF_MAX; i++) {
      int c = b[i];
      if (!isxdigit(c)) continue;
      int v = isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10);
      if (hi < 0) hi = v; else { XA.dec[XA.declen++] = (unsigned char)(hi * 16 + v); hi = -1; }
    }
    snprintf(XA.decwhat, sizeof XA.decwhat, "%s", tr("hexadécimal décodé"));
    return 1;
  }
  long spaces = 0;
  for (long i = 0; i < n; i++) spaces += b[i] == ' ';
  if (b64 == sig && !spaces && sig % 4 == 0) {
    unsigned acc = 0;
    int bits = 0;
    for (long i = 0; i < n && XA.declen < XF_MAX; i++) {
      int v = xa_b64v(b[i]);
      if (v < 0) continue;
      acc = (acc << 6) | (unsigned)v; bits += 6;
      if (bits >= 8) { bits -= 8; XA.dec[XA.declen++] = (unsigned char)(acc >> bits); }
    }
    snprintf(XA.decwhat, sizeof XA.decwhat, "%s", tr("base64 décodé"));
    return XA.declen > 0;
  }
  return 0;
}

/* signatures cachees plus loin dans le fichier */
static char xa_found[160];                       /* premier contenu cache trouve */
static void xa_hidden(const unsigned char *b, long n, long skip_to) {
  xa_found[0] = 0;
  static const struct { const char *sig; int len; const char *m; } HS[] = {
    { "\x7f" "ELF", 4, "Programme ELF" }, { "\x89" "PNG\r\n\x1a\n", 8, "Image PNG" }, { "\xff\xd8\xff\xe0", 4, "Image JPEG" },
    { "\xff\xd8\xff\xe1", 4, "Image JPEG" }, { "PK\3\4", 4, "Archive ZIP" }, { "\x1f\x8b\x08", 3, "Données gzip" },
    { "\0PSF", 4, "Fiche param.sfo" }, { "\x4f\x15\x3d\x1d", 4, "SELF PS4" }, { "\x54\x14\xf5\xee", 4, "SELF PS5" },
    { "\x7f" "CNT", 4, "Paquet PS4" }, { "SQLite format 3", 15, "Base SQLite" }, { "-----BEGIN", 10, "Clé ou certificat (PEM)" },
    { "OggS", 4, "Son Ogg" }, { "RIFF", 4, "Conteneur RIFF (son, image)" },
  };
  int found = 0;
  for (long o = skip_to; o + 16 < n && found < 14; o++) {
    for (size_t k = 0; k < sizeof HS / sizeof HS[0]; k++) {
      if (b[o] != (unsigned char)HS[k].sig[0] || memcmp(b + o, HS[k].sig, HS[k].len)) continue;
      if (!found) { xa_sep("Contenu caché plus loin"); snprintf(xa_found, sizeof xa_found, "%s %s 0x%lx", tr(HS[k].m), tr("à l'octet"), o); }
      xa_add("", "%s  ·  %s 0x%lx", tr(HS[k].m), tr("à l'octet"), o);
      found++;
      o += HS[k].len - 1;
      break;
    }
  }
}

static void xa_reset(void) {
  XA.n = 0; XA.head[0] = XA.sub[0] = XA.hints[0] = 0; XA.declen = 0; XA.decwhat[0] = 0; XA.nstr = 0;
  XA.tab = XT_ANA; XA.isdir = 0;
  for (int i = 0; i < XT_COUNT; i++) XA.top[i] = 0;
}

/* analyse du contenu lu dans XF.buf (fichier ou peripherique) */
static void xa_analyse(long long fsize) {
  xa_reset();
  const unsigned char *b = XF.buf;
  long n = XF.len;
  xa_sep("Fiche");
  static const char *const FK[5] = { "Nature", "Propriétaire", "Taille", "Lien", "Lecture" };
  for (int i = 0; i < 5; i++) if (XF.info[i][0]) xa_add(FK[i], "%s", XF.info[i]);
  if (!b || n <= 0) { snprintf(XA.head, sizeof XA.head, "%s", tr(XF.isdev ? "Périphérique : rien à lire pour l'instant" : "Fichier vide")); return; }
  const char *kind = xa_kind(b, n);
  int text = xa_is_text(b, n);
  const char *name = strrchr(XF.path, '/') ? strrchr(XF.path, '/') + 1 : XF.path;
  xa_strings(b, n);
  xa_hints(b);
  char title[200] = "", tid[32] = "", cat[16] = "", cid[64] = "";
  int payload = 0, sony = 0;
  if (kind && !strcmp(kind, "Programme ELF")) {
    xa_elf(b, n, &payload, &sony);
    if (payload) snprintf(XA.head, sizeof XA.head, "%s", tr("Payload PS4 / PS5 : programme à envoyer au chargeur ELF (port 9021)"));
    else if (sony) snprintf(XA.head, sizeof XA.head, "%s", tr("Programme Sony déchiffré (exécutable ou module du système / d'un jeu)"));
    else if (b[16] == 4) snprintf(XA.head, sizeof XA.head, "%s", tr("Vidage mémoire : l'état d'un programme au moment où il a planté"));
    else snprintf(XA.head, sizeof XA.head, "%s", tr("Programme ELF (Linux, BSD ou console)"));
  } else if (kind && strstr(kind, "SELF")) {
    int ps5 = b[0] == 0x54;
    xa_sep(ps5 ? "Exécutable signé PS5 (SELF)" : "Exécutable signé PS4 (SELF)");
    if (n >= 32) {
      uint16_t ne = xa16(b + 24, 0);
      char fs[64];
      xa_size((long long)xa64(b + 16, 0), fs, sizeof fs);
      xa_add("Version", "%u  ·  mode 0x%x  ·  %s 0x%x", b[4], b[5], tr("clé"), xa32(b + 8, 0));
      xa_add("Taille signée", "%s", fs);
      xa_add("Blocs signés", "%u", ne);
      long eo = 32 + (long)ne * 32;
      if (eo + 64 <= n && !memcmp(b + eo, "\x7f" "ELF", 4)) {
        xa_add("En-tête ELF", "%s 0x%lx", tr("lisible en clair à l'octet"), eo);
        xa_elf(b + eo, n - eo, &payload, &sony);
      }
    }
    snprintf(XA.head, sizeof XA.head, "%s", tr(ps5 ? "Exécutable officiel PS5, signé et chiffré par Sony : seul l'en-tête est lisible"
                                                   : "Exécutable officiel PS4, signé et chiffré par Sony : seul l'en-tête est lisible"));
  } else if (kind && !strcmp(kind, "Paquet PS4 (PKG)")) {
    xa_pkg(b, n, title, sizeof title, cid, sizeof cid);
    if (!title[0] && xa_param5(b, n, title, sizeof title))
      snprintf(XA.head, sizeof XA.head, tr("Paquet de jeu PS5 de « %s »  (%s)"), title, cid);
    else if (title[0]) snprintf(XA.head, sizeof XA.head, tr("Paquet d'installation PS4 de « %s »  (%s)"), title, cid);
    else snprintf(XA.head, sizeof XA.head, tr("Paquet d'installation PS4  (%s)"), cid);
  } else if (kind && !strcmp(kind, "Paquet PS5 (PKG)")) {
    xa_sep("Paquet PS5 (PKG)");
    if (fsize > 0) { char fs[64]; xa_size(fsize, fs, sizeof fs); xa_add("Taille", "%s", fs); }
    xa_add("Contenu", "%s", tr("chiffré (seul l'en-tête est lisible)"));
    if (xa_param5(b, n, title, sizeof title)) snprintf(XA.head, sizeof XA.head, tr("Paquet de jeu PS5 de « %s » (contenu chiffré)"), title);
    else snprintf(XA.head, sizeof XA.head, "%s", tr("Paquet d'installation PS5 (contenu chiffré)"));
  } else if (kind && !strcmp(kind, "Fiche de jeu enveloppée (SCECDF)")) {
    long o = 0;                                  /* la vraie fiche (PSF) est rangee plus loin dans le conteneur signe */
    while (o + 4 <= n && memcmp(b + o, "\0PSF", 4)) o++;
    xa_sep("Conteneur signé (SCECDF)");
    if (o + 20 <= n) {
      xa_add("Fiche", "%s 0x%lx", tr("à l'octet"), o);
      xa_sfo(b + o, n - o, title, sizeof title, tid, sizeof tid, cat, sizeof cat);
      snprintf(XA.head, sizeof XA.head, tr("Fiche de disque de jeu : « %s »  %s"), title[0] ? title : "?", tid);
    } else {
      json_t *j = xa_find_json(b, n, "masterVersion");
      if (j) {
        xa_sep("Fiche de disque PS5 (param.json)");
        json_t *d0 = json_array_get(json_object_get(j, "disc"), 0);
        const char *id = json_string_value(json_object_get(d0, "masterDataId"));
        const char *role = json_string_value(json_object_get(d0, "role"));
        const char *mv = json_string_value(json_object_get(j, "masterVersion"));
        const char *fw = json_string_value(json_object_get(j, "requiredSystemSoftwareVersion"));
        char f[32];
        xa_fw(fw, f, sizeof f);
        if (id) xa_add("Code du jeu", "%s", id);
        if (role) xa_add("Rôle", "%s", role);
        if (mv) xa_add("Version", "%s", mv);
        xa_add("Firmware minimum", "%s", f);
        xa_add("Disque", "%lld / %lld", (long long)json_integer_value(json_object_get(j, "discNumber")) + 1,
               (long long)json_integer_value(json_object_get(j, "discTotal")));
        snprintf(XA.head, sizeof XA.head, tr("Fiche de disque de jeu PS5 : %s  version %s  ·  firmware %s minimum"), id ? id : "?", mv ? mv : "?", f);
        json_decref(j);
      } else snprintf(XA.head, sizeof XA.head, "%s", tr("Conteneur signé de disque de jeu"));
    }
  } else if (kind && !strcmp(kind, "Fiche de jeu (param.sfo)")) {
    xa_sfo(b, n, title, sizeof title, tid, sizeof tid, cat, sizeof cat);
    snprintf(XA.head, sizeof XA.head, "%s : « %s »  %s", tr(xa_cat_name(cat)), title[0] ? title : "?", tid);
  } else if (kind) {
    xa_sep(kind);
    xa_media(b, n, kind);
    xa_archive(b, n, kind);
    snprintf(XA.head, sizeof XA.head, "%s", tr(kind));
    if (!strcmp(kind, "Données compressées gzip") || !strcmp(kind, "Flux compressé zlib")) {
      int gz = kind[0] == 'D';
      if (gz && (b[3] & 8) && n > 10) {            /* nom d'origine */
        long o = 10;
        if (b[3] & 4) o += 2 + xa16(b + 10, 0);
        char on[120];
        if (o < n) { xa_cstr(b + o, n - o, on, sizeof on); xa_add("Nom d'origine", "%s", on); }
      }
      if (xa_unpack(b, n, gz)) snprintf(XA.decwhat, sizeof XA.decwhat, "%s", tr(gz ? "gzip décompressé" : "zlib décompressé"));
    }
    if (!strcmp(kind, "Script") || !strcmp(kind, "Document XML")) {
      char l1[200];
      long k = 0;
      while (k < n && k < 199 && b[k] != '\n') { l1[k] = (char)b[k]; k++; }
      l1[k] = 0;
      xa_add("Première ligne", "%s", l1);
    }
  }
  if (!kind && text) {                           /* texte : JSON, config, ou code emballe */
    long i = 0;
    while (i < n && isspace(b[i])) i++;
    int lines = 1;
    long longest = 0, cur = 0, kv = 0;
    for (long k = 0; k < n; k++) {
      if (b[k] == '\n') { lines++; if (cur > longest) longest = cur; cur = 0; } else cur++;
      if (b[k] == '=' ) kv++;
    }
    xa_sep("Texte");
    xa_add("Lignes", "%d  ·  %s %ld %s", lines, tr("la plus longue :"), longest > cur ? longest : cur, tr("caractères"));
    xa_add("Encodage", "%s", tr(xa_utf8_ok(b, n) ? "UTF-8 valide" : "pas de l'UTF-8 (ancien encodage ?)"));
    if (i < n && (b[i] == '{' || b[i] == '[')) {
      json_error_t err;
      json_t *j = json_loadb((const char *)b, (size_t)n, 0, &err);
      if (!j) {
        xa_add("JSON", "%s %d, %s %d : %s", tr("invalide ligne"), err.line, tr("colonne"), err.column, err.text);
        snprintf(XA.head, sizeof XA.head, "%s", tr("Fichier JSON abîmé : l'erreur est indiquée ci-dessous"));
      } else {
        json_t *tidj = json_object_get(j, "titleId");
        if (tidj) {                              /* param.json d'une appli PS5 */
          xa_sep("Fiche d'application PS5 (param.json)");
          const char *name5 = NULL;
          json_t *lp = json_object_get(j, "localizedParameters");
          const char *dl = json_string_value(json_object_get(lp, "defaultLanguage"));
          if (dl) name5 = json_string_value(json_object_get(json_object_get(lp, dl), "titleName"));
          static const char *const KEYS[] = { "titleId", "contentId", "contentVersion", "masterVersion", "requiredSystemSoftwareVersion",
                                              "applicationCategoryType", "sdkVersion", "attribute" };
          if (name5) xa_add("Titre", "%s", name5);
          for (size_t k = 0; k < sizeof KEYS / sizeof KEYS[0]; k++) {
            json_t *v = json_object_get(j, KEYS[k]);
            if (!v) continue;
            if (json_is_string(v)) xa_add(KEYS[k], "%s", json_string_value(v));
            else if (json_is_integer(v)) xa_add(KEYS[k], "%lld", (long long)json_integer_value(v));
          }
          const char *ver = json_string_value(json_object_get(j, "contentVersion"));
          snprintf(XA.head, sizeof XA.head, tr("Fiche d'application PS5 : « %s »  %s  version %s"), name5 ? name5 : "?",
                   json_string_value(tidj) ? json_string_value(tidj) : "", ver ? ver : "?");
        } else {
          char keys[280] = "";
          int nk = 0;
          if (json_is_object(j)) {
            const char *key;
            json_t *v;
            json_object_foreach(j, key, v) {
              size_t l = strlen(keys);
              if (l < sizeof keys - 40) snprintf(keys + l, sizeof keys - l, "%s%s", l ? ", " : "", key);
              nk++;
            }
            xa_add("JSON", "%s %d %s : %s", tr("objet de"), nk, tr("clés"), keys);
          } else if (json_is_array(j)) xa_add("JSON", "%s %zu %s", tr("liste de"), json_array_size(j), tr("éléments"));
          snprintf(XA.head, sizeof XA.head, "%s", tr("Fichier JSON valide (réglages ou données)"));
        }
        json_decref(j);
      }
    } else if (xa_text_decode(b, n)) {
      snprintf(XA.head, sizeof XA.head, "%s", tr("Texte codé : son vrai contenu est dans l'onglet Décodé"));
    } else if (kv >= 2 && kv * 2 >= lines) {
      xa_add("Forme", "%s", tr("réglages « clé = valeur »"));
      snprintf(XA.head, sizeof XA.head, "%s", tr("Fichier de réglages"));
    } else snprintf(XA.head, sizeof XA.head, "%s", tr("Texte lisible"));
  }
  if (!XA.head[0] && XA.nstr16) {                /* le plus long texte UTF-16, montre tout de suite */
    int best = -1;
    for (int i = 0; i < XA.nstr; i++) if (XA.slen[i] < 0 && (best < 0 || XA.slen[i] < XA.slen[best])) best = i;
    char t16[200];
    xa_str_get(b, best, t16, sizeof t16);
    snprintf(XA.head, sizeof XA.head, tr("Texte UTF-16 caché dans des données binaires (%d passages)"), XA.nstr16);
    snprintf(XA.sub, sizeof XA.sub, "%s « %s »", tr("Révélé :"), t16);
  }
  if (!XA.head[0]) {
    double h = xa_entropy(b, n);
    snprintf(XA.head, sizeof XA.head, "%s", tr(h > 7.6 ? "Données chiffrées ou compressées : illisibles sans la clé ou le bon outil"
                                               : "Données binaires d'un format non reconnu"));
  }
  /* emballages successifs (base64 puis gzip...) : on deballe jusqu'au bout, 5 couches au plus */
  static unsigned char *xa_tmp;
  for (int layer = 0; layer < 5 && XA.declen > 0; layer++) {
    const char *dk = xa_kind(XA.dec, XA.declen);
    int gz = dk && !strcmp(dk, "Données compressées gzip"), zl = dk && !strcmp(dk, "Flux compressé zlib");
    int tx = !dk && xa_is_text(XA.dec, XA.declen);
    if (!gz && !zl && !tx) break;
    if (!xa_tmp) xa_tmp = malloc(XF_MAX);
    if (!xa_tmp) break;
    long n2 = XA.declen;
    memcpy(xa_tmp, XA.dec, n2);
    char prev[96];
    snprintf(prev, sizeof prev, "%s", XA.decwhat);
    int ok = gz || zl ? xa_unpack(xa_tmp, n2, gz) : xa_text_decode(xa_tmp, n2);
    if (!ok || XA.declen <= 0) { memcpy(XA.dec, xa_tmp, n2); XA.declen = n2; snprintf(XA.decwhat, sizeof XA.decwhat, "%s", prev); break; }
    char step[64];
    snprintf(step, sizeof step, "%s", gz ? tr("gzip décompressé") : zl ? tr("zlib décompressé") : XA.decwhat);
    snprintf(XA.decwhat, sizeof XA.decwhat, "%s  →  %s", prev, step);
  }
  /* contenu deballe : on dit ce qu'il est */
  if (XA.declen > 0) {
    const char *dk = xa_kind(XA.dec, XA.declen);
    xa_sep("Décodé");
    char ds[64];
    xa_size(XA.declen, ds, sizeof ds);
    xa_add("Méthode", "%s", XA.decwhat);
    const char *what = dk ? tr(dk) : tr(xa_is_text(XA.dec, XA.declen) ? "texte lisible" : "données binaires");
    xa_add("Résultat", "%s  ·  %s", ds, what);
    if (strstr(XA.head, tr("onglet Décodé"))) {      /* texte code : couches et contenu final */
      char sz2[32];
      xpl_size_str(XA.declen, sz2, sizeof sz2);
      snprintf(XA.head, sizeof XA.head, tr("Texte codé (%s) : il cache %s de %s"), XA.decwhat, what, sz2);
    } else {                                     /* le sens : ce qu'il y a dedans */
      size_t l = strlen(XA.head);
      snprintf(XA.head + l, sizeof XA.head - l, "  →  %s %s (%s)  ·  %s", tr("contient :"), what, ds, tr("onglet Décodé"));
    }
  }
  /* statistiques et empreinte */
  xa_sep("Statistiques");
  double h = xa_entropy(b, n);
  long zeros = 0, pr = 0;
  for (long k = 0; k < n; k++) { zeros += !b[k]; pr += b[k] >= 32 && b[k] < 127; }
  xa_add("Entropie", "%.2f / 8  ·  %s", h, tr(h > 7.6 ? "chiffré ou compressé" : h > 6.0 ? "binaire dense (code, image, son)"
                                                : h > 4.0 ? "binaire structuré ou texte" : "très répétitif"));
  xa_add("Composition", "%ld%% %s  ·  %ld%% %s", zeros * 100 / n, tr("d'octets nuls"), pr * 100 / n, tr("de caractères lisibles"));
  xa_add("Chaînes", "%d %s  ·  %d %s", XA.nstr, tr("chaînes lisibles (onglet Chaînes)"), XA.nstr16, tr("en UTF-16"));
  if (XA.hints[0]) xa_add("Fonctions repérées", "%s", XA.hints);
  {
    char hx[65];
    sha256_hex(b, (size_t)n, hx);
    xa_add(fsize >= 0 && n >= fsize ? "SHA-256" : "SHA-256 (début)", "%s", hx);
  }
  xa_hidden(b, n, kind ? 16 : 0);
  plat_log("analyse : %s", XA.head);
  if (!strstr(XA.head, "UTF-16")) XA.sub[0] = 0;
  if (XA.declen > 0 && xa_is_text(XA.dec, XA.declen)) {   /* message revele : son debut, tout de suite */
    char rv[200];
    long k = 0;
    for (long i = 0; i < XA.declen && k < (long)sizeof rv - 1; i++) {
      unsigned char c = XA.dec[i];
      char ch = c >= 32 ? (char)c : ' ';
      if (ch == ' ' && (!k || rv[k - 1] == ' ')) continue;
      rv[k++] = ch;
    }
    rv[k] = 0;
    snprintf(XA.sub, sizeof XA.sub, "%s « %s »", tr("Révélé :"), rv);
  }
  if (xa_found[0]) {
    size_t l = strlen(XA.sub);
    snprintf(XA.sub + l, sizeof XA.sub - l, "%s%s %s", l ? "   ·   " : "", tr("Caché dedans :"), xa_found);
  }
  if (XA.hints[0]) {
    size_t l = strlen(XA.sub);
    snprintf(XA.sub + l, sizeof XA.sub - l, "%s%s %s", l ? "   ·   " : "", tr("Fonctions repérées :"), XA.hints);
  }
  (void)name;
}

/* analyse d'un dossier : ce qu'il contient, et s'il s'agit d'un jeu, lequel */
static struct { long long size; int files, dirs, links, special; char ext[24][12]; int extn[24], next; char big[5][200]; long long bigs[5]; time_t newest; char newname[200]; } XD;
static SDL_atomic_t xd_running, xd_done, xd_cancel;
static Uint32 xd_t0;
static char xd_full[1200];
static void xa_walk(const char *full, const char *rel, int depth) {
  if (depth > 256 || SDL_AtomicGet(&xd_cancel)) return;
  DIR *d = opendir(full);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) && !SDL_AtomicGet(&xd_cancel)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char p[1400], r[600];
    snprintf(p, sizeof p, "%s/%s", full, e->d_name);
    snprintf(r, sizeof r, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
    struct stat st;
    if (xlstat(p, &st)) continue;
    if (S_ISLNK(st.st_mode)) { XD.links++; continue; }     /* lien : compte, jamais suivi (boucles) */
    if (S_ISDIR(st.st_mode)) { XD.dirs++; if (strcmp(p, "/dev")) xa_walk(p, r, depth + 1); continue; }
    if (!S_ISREG(st.st_mode)) { XD.special++; continue; }  /* peripherique, tube, prise */
    XD.files++;
    XD.size += st.st_size;
    if (st.st_mtime > XD.newest) { XD.newest = st.st_mtime; snprintf(XD.newname, sizeof XD.newname, "%s", r); }
    const char *dot = strrchr(e->d_name, '.');
    char ex[12];
    snprintf(ex, sizeof ex, "%s", dot && dot != e->d_name && strlen(dot) < 11 ? dot : tr("(sans)"));
    for (char *q = ex; *q; q++) *q = (char)tolower((unsigned char)*q);
    int k = 0;
    while (k < XD.next && strcmp(XD.ext[k], ex)) k++;
    if (k == XD.next && XD.next < 24) { snprintf(XD.ext[k], sizeof XD.ext[0], "%s", ex); XD.extn[k] = 0; XD.next++; }
    if (k < XD.next) XD.extn[k]++;
    for (int b = 0; b < 5; b++)
      if (st.st_size > XD.bigs[b]) {
        for (int m = 4; m > b; m--) { XD.bigs[m] = XD.bigs[m - 1]; memcpy(XD.big[m], XD.big[m - 1], sizeof XD.big[0]); }
        XD.bigs[b] = st.st_size;
        snprintf(XD.big[b], sizeof XD.big[0], "%s", r);
        break;
      }
  }
  closedir(d);
}
static int xd_thread(void *u) {
  (void)u;
  xa_walk(xd_full, "", 0);
  SDL_AtomicSet(&xd_done, 1);
  SDL_AtomicSet(&xd_running, 0);
  return 0;
}
static void xa_open_dir(const char *path) {
  xa_reset();
  XA.isdir = 1;
  XF.len = 0; XF.isdev = 0; XF.text = 0; XF.top = 0;
  for (int i = 0; i < 6; i++) XF.info[i][0] = 0;
  snprintf(XF.path, sizeof XF.path, "%s", path);
  char full[1200];
  xpl_full(full, sizeof full, path);
  memset(&XD, 0, sizeof XD);
  if (SDL_AtomicGet(&xd_running)) SDL_AtomicSet(&xd_cancel, 1);
  for (int i = 0; i < 100 && SDL_AtomicGet(&xd_running); i++) SDL_Delay(10);
  snprintf(xd_full, sizeof xd_full, "%s", full);
  xd_t0 = SDL_GetTicks();
  SDL_AtomicSet(&xd_cancel, 0);
  SDL_AtomicSet(&xd_done, 0);
  SDL_AtomicSet(&xd_running, 1);
  SDL_Thread *th = SDL_CreateThread(xd_thread, "dossier", NULL);
  if (th) SDL_DetachThread(th); else { SDL_AtomicSet(&xd_running, 0); SDL_AtomicSet(&xd_done, 1); }
  snprintf(XA.head, sizeof XA.head, "%s", tr("Analyse du dossier en cours…"));
  XS.view = XV_FILE;
}
/* resultat de l'analyse du dossier, une fois le parcours termine */
static void xa_dir_finish(void) {
  char full[1200];
  snprintf(full, sizeof full, "%s", xd_full);
  const char *path = XF.path;
  Uint32 t0 = xd_t0;
  XA.n = 0; XA.head[0] = 0;
  xa_sep("Dossier");
  char s[64];
  xa_size(XD.size, s, sizeof s);
  xa_add("Contenu", "%d %s  ·  %d %s  ·  %s%s", XD.files, tr("fichiers"), XD.dirs, tr("dossiers"), s,
         SDL_AtomicGet(&xd_cancel) ? tr("  (analyse arrêtée)") : "");
  if (XD.links || XD.special) xa_add("Autres", "%d %s  ·  %d %s", XD.links, tr("liens (non suivis)"), XD.special, tr("périphériques, tubes ou prises"));
  if (XD.newest) {
    char dt[32];
    strftime(dt, sizeof dt, "%d/%m/%Y %H:%M", localtime(&XD.newest));
    xa_add("Dernier modifié", "%s  ·  %s", dt, XD.newname);
  }
  for (int a = 0; a < XD.next; a++)                /* types les plus nombreux d'abord */
    for (int b = a + 1; b < XD.next; b++)
      if (XD.extn[b] > XD.extn[a]) {
        int t = XD.extn[a]; XD.extn[a] = XD.extn[b]; XD.extn[b] = t;
        char tt[12]; memcpy(tt, XD.ext[a], 12); memcpy(XD.ext[a], XD.ext[b], 12); memcpy(XD.ext[b], tt, 12);
      }
  char types[280] = "";
  for (int a = 0; a < XD.next && a < 10; a++) {
    size_t l = strlen(types);
    snprintf(types + l, sizeof types - l, "%s%s ×%d", l ? "   " : "", XD.ext[a], XD.extn[a]);
  }
  if (types[0]) xa_add("Types", "%s", types);
  if (XD.bigs[0] > 0) {
    xa_sep("Les plus gros fichiers");
    for (int b = 0; b < 5 && XD.bigs[b] > 0; b++) { char bs[32]; xpl_size_str(XD.bigs[b], bs, sizeof bs); xa_add(bs, "%s", XD.big[b]); }
  }
  /* un jeu ou une application ? */
  char pj[1300], title[200] = "", tid[32] = "", cat[16] = "";
  snprintf(pj, sizeof pj, "%s/sce_sys/param.json", full);
  json_error_t err;
  json_t *j = json_load_file(pj, 0, &err);
  if (j) {
    json_t *lp = json_object_get(j, "localizedParameters");
    const char *dl = json_string_value(json_object_get(lp, "defaultLanguage"));
    const char *nm = dl ? json_string_value(json_object_get(json_object_get(lp, dl), "titleName")) : NULL;
    const char *id = json_string_value(json_object_get(j, "titleId"));
    const char *ver = json_string_value(json_object_get(j, "contentVersion"));
    xa_sep("Application PS5");
    if (nm) xa_add("Titre", "%s", nm);
    if (id) xa_add("titleId", "%s", id);
    if (ver) xa_add("Version", "%s", ver);
    snprintf(XA.head, sizeof XA.head, tr("Jeu ou application PS5 : « %s »  %s"), nm ? nm : "?", id ? id : "");
    json_decref(j);
  } else {
    snprintf(pj, sizeof pj, "%s/sce_sys/param.sfo", full);
    FILE *f = fopen(pj, "rb");
    if (f) {
      static unsigned char sb[64 * 1024];
      long n = (long)fread(sb, 1, sizeof sb, f);
      fclose(f);
      xa_sfo(sb, n, title, sizeof title, tid, sizeof tid, cat, sizeof cat);
      snprintf(XA.head, sizeof XA.head, "%s PS4 : « %s »  %s", tr(xa_cat_name(cat)), title[0] ? title : "?", tid);
    }
  }
  snprintf(pj, sizeof pj, "%s/eboot.bin", full);
  struct stat es;
  if (!stat(pj, &es)) { char e1[32]; xpl_size_str(es.st_size, e1, sizeof e1); xa_add("eboot.bin", "%s  ·  %s", e1, tr("programme principal du jeu")); }
  if (!XA.head[0]) {
    const char *top = XD.next ? XD.ext[0] : "";
    if (XD.files) snprintf(XA.head, sizeof XA.head, tr("Dossier de %d fichiers (%s), surtout des %s"), XD.files, s, top);
    else snprintf(XA.head, sizeof XA.head, "%s", tr("Dossier sans fichiers"));
  }
  plat_log("xplorer : analyse du dossier %s (%d fichiers, %d dossiers, %u ms)", path, XD.files, XD.dirs, SDL_GetTicks() - t0);
}

/* ---- dessin de la fenetre d'analyse ---- */
static int xa_tab_ok(int t) {
  if (XA.isdir) return t == XT_ANA;
  if (t == XT_DEC) return XA.declen > 0;
  if (t == XT_MAP) return !XF.isdev;
  return 1;
}
static int xa_text_lines(const unsigned char *b, long n) { int l = 1; for (long i = 0; i < n; i++) l += b[i] == '\n'; return l; }
static int xa_tab_lines(int t) {
  switch (t) {
  case XT_ANA: return XA.n;
  case XT_MAP: return 0;
  case XT_TXT: return xa_text_lines(XF.buf, XF.len);
  case XT_HEX: return (int)((XF.len + 15) / 16);
  case XT_STR: return XA.nstr;
  case XT_DEC: return xa_is_text(XA.dec, XA.declen) ? xa_text_lines(XA.dec, XA.declen) : (int)((XA.declen + 15) / 16);
  }
  return 0;
}
static void xa_draw_text(const unsigned char *b, long n, int top, int vis, int x, int y, int lh, int w) {
  long pos = 0;
  for (int ln = 0; ln < top && pos < n; pos++) if (b[pos] == '\n') ln++;
  for (int r = 0; r < vis && pos < n; r++) {
    char line[400];
    int k = 0;
    while (pos < n && b[pos] != '\n' && k < (int)sizeof line - 1) { unsigned char c = b[pos++]; line[k++] = c == '\t' ? ' ' : c < 32 ? '.' : (char)c; }
    while (pos < n && b[pos] != '\n') pos++;
    pos++;
    line[k] = 0;
    if (!xa_utf8_ok((const unsigned char *)line, k)) for (int q = 0; q < k; q++) if ((unsigned char)line[q] >= 0x80) line[q] = '.';
    char num[16];
    snprintf(num, sizeof num, "%d", top + r + 1);
    draw_text(S.f22, num, x + 60, y + r * lh, 0x6a6a6a, 2, 0);
    draw_text(S.f22, line, x + 80, y + r * lh, 0xe0e0e0, 0, w - 90);
  }
}
static void xa_draw_hex(const unsigned char *b, long n, int top, int vis, int x, int y, int lh, int w) {
  static int cw;
  if (!cw) cw = text_w(S.f22, "00 ") + 2;
  int edit = XH.on && b == XF.buf;
  for (int r = 0; r < vis; r++) {
    long off = (long)(top + r) * 16;
    if (off >= n) break;
    char a[16], as[20], hx[4];
    snprintf(a, sizeof a, "%08lx", off);
    draw_text(S.f22, a, x, y + r * lh, XW_ACC, 0, 0);
    int q = 0;
    for (int c = 0; c < 16 && off + c < n; c++) {
      long i = off + c;
      int bx = x + 130 + c * cw + (c >= 8 ? cw / 2 : 0);
      int mod = edit && XH.mod && (XH.mod[i >> 3] >> (i & 7) & 1);
      if (edit && i == XH.cur) fill_round(bx - 4, y + r * lh - 2, cw - 4, lh - 2, 4, XW_ACC, 120);
      snprintf(hx, sizeof hx, "%02x", b[i]);
      draw_text(S.f22, hx, bx, y + r * lh, mod ? 0xffb340 : 0xe0e0e0, 0, 0);
      as[q++] = b[i] >= 32 && b[i] < 127 ? (char)b[i] : '.';
    }
    as[q] = 0;
    draw_text(S.f22, as, x + 130 + 16 * cw + cw / 2 + 24, y + r * lh, 0x9d9d9d, 0, w - (130 + 16 * cw + cw / 2 + 24));
  }
}
/* ===== editeur hexadecimal : modifications gardees en memoire, ecrites par le bootstrap ===== */
static void xh_mark(long i) {
  if (!(XH.mod[i >> 3] >> (i & 7) & 1)) { XH.mod[i >> 3] |= (unsigned char)(1 << (i & 7)); XH.nmod++; }
}
static void xh_begin(void) {
  if (!XF.len) { toast(tr("Fichier vide : rien à éditer")); return; }
  if (!XH.mod) XH.mod = calloc(XF_MAX / 8 + 1, 1);
  if (!XH.mod) return;
  XH.on = 1;
  XA.tab = XT_HEX;
  XH.cur = (long)XA.top[XT_HEX] * 16;
  if (XH.cur >= XF.len) XH.cur = XF.len - 1;
}
static void xh_follow_cursor(void) {
  int row = (int)(XH.cur / 16), *top = &XA.top[XT_HEX];
  if (row < *top) *top = row;
  if (row >= *top + 18) *top = row - 17;
}
static void xh_save(void) {
  char pp[PATH_LEN], tp[PATH_LEN];
  data_path(pp, sizeof pp, "cache/xpatch");
  snprintf(tp, sizeof tp, "%s.tmp", pp);
  FILE *f = fopen(tp, "w");
  if (!f) { toast(tr("Enregistrement impossible")); return; }
  for (long i = 0; i < XF.len;) {                /* zones modifiees : « debut octets-en-hexa » */
    if (!(XH.mod[i >> 3] >> (i & 7) & 1)) { i++; continue; }
    long st = i;
    fprintf(f, "%ld ", st);
    while (i < XF.len && i - st < 2000 && (XH.mod[i >> 3] >> (i & 7) & 1)) fprintf(f, "%02x", XF.buf[i++]);
    fprintf(f, "\n");
  }
  fclose(f);
  rename(tp, pp);
  plat_log("xplorer : edition de %s, %ld octets", XF.path, XH.nmod);
  snprintf(XS.src, sizeof XS.src, "%s", XF.path);
  XS.dst_dir[0] = 0;
  memset(XH.mod, 0, XF_MAX / 8 + 1);
  XH.nmod = 0;
  XH.on = 0;
  xpl_job("patch");
}
static void xh_kb_done(int ok, const char *txt) {
  if (!ok) return;
  int hi = -1, n = 0;
  for (const char *q = txt; *q && XH.cur < XF.len; q++) {
    int c = (unsigned char)*q;
    if (!isxdigit(c)) continue;
    int v = isdigit(c) ? c - '0' : tolower(c) - 'a' + 10;
    if (hi < 0) { hi = v; continue; }
    XF.buf[XH.cur] = (unsigned char)(hi * 16 + v);
    xh_mark(XH.cur);
    hi = -1; n++;
    if (XH.cur < XF.len - 1) XH.cur++;
  }
  xh_follow_cursor();
  char m[160];
  snprintf(m, sizeof m, tr("%d octets écrits  ·  %ld modifiés, pas encore enregistrés (△)"), n, XH.nmod);
  toast(m);
}
static void xh_input(int in) {
  long d = in == IN_UP ? -16 : in == IN_DOWN ? 16 : in == IN_LEFT ? -1 : in == IN_RIGHT ? 1 : in == IN_L2 ? -256 : in == IN_R2 ? 256 : 0;
  if (d) {
    XH.cur += d;
    if (XH.cur < 0) XH.cur = 0;
    if (XH.cur >= XF.len) XH.cur = XF.len - 1;
    xh_follow_cursor();
    sfx(SFX_MOVE);
    return;
  }
  if (in == IN_OK) { open_keyboard(tr("Octets à écrire en hexadécimal (ex : 90 90 EB FE)"), "", ACT_XHEX); return; }
  if (in == IN_MENU) {
    if (XH.nmod) { xh_save(); sfx(SFX_OK); }
    else toast(tr("Rien à enregistrer"));
    return;
  }
  if (in == IN_BACK || in == IN_R1) {
    if (XH.nmod) { char p2[1100]; snprintf(p2, sizeof p2, "%s", XF.path); xpl_open_path(p2); XA.tab = XT_HEX; toast(tr("Modifications annulées")); }
    XH.on = 0;
    sfx(SFX_BACK);
  }
}
/* ===== suivi en direct : la fin du fichier est relue chaque seconde (journaux) ===== */
static void xfol_toggle(void) {
  XFOL.on = !XFOL.on;
  XFOL.t = 0;
  XFOL.size = -1;
  if (XFOL.on) XA.tab = XT_TXT;
  plat_log("xplorer : suivi en direct %s (%s)", XFOL.on ? "actif" : "arrete", XF.path);
  toast(tr(XFOL.on ? "Suivi en direct : la fin du fichier s'affiche dès qu'elle change" : "Suivi en direct arrêté"));
}
static void xfol_tick(void) {
  if (!XFOL.on || SDL_GetTicks() - XFOL.t < 1000) return;
  XFOL.t = SDL_GetTicks();
  char full[1200];
  xpl_full(full, sizeof full, XF.path);
  struct stat st;
  if (xstat(full, &st) || st.st_size == XFOL.size) return;
  if (XFOL.size >= 0) plat_log("xplorer : suivi en direct, %s passe a %lld octets", XF.path, (long long)st.st_size);
  XFOL.size = st.st_size;
  int fd = xopen(full);
  if (fd < 0) return;
  long long off = st.st_size > XF_MAX ? st.st_size - XF_MAX : 0;
  xlseek(fd, off, SEEK_SET);
  XF.len = 0;
  for (long r; XF.len < XF_MAX && (r = xread(fd, XF.buf + XF.len, XF_MAX - XF.len)) > 0;) XF.len += r;
  xclose(fd);
  xf_classify();
  XA.top[XT_TXT] = 1 << 30;                      /* toujours la fin */
  char sz[32];
  xpl_size_str(st.st_size, sz, sizeof sz);
  snprintf(XA.sub, sizeof XA.sub, tr("●  Suivi en direct (L1 arrête)  ·  %s  ·  mis à jour à %s"), sz, "");
  time_t now = time(NULL);
  size_t l = strlen(XA.sub);
  strftime(XA.sub + l, sizeof XA.sub - l, "%H:%M:%S", localtime(&now));
}
static void xa_draw(void) {
  xb_merge();                                    /* analyse complete finie : ajoutee */
  xc_merge();                                    /* comparaison finie : resultat */
  xfol_tick();
  if (XA.isdir && SDL_AtomicGet(&xd_done)) { SDL_AtomicSet(&xd_done, 0); xa_dir_finish(); }
  if (XA.isdir && SDL_AtomicGet(&xd_running)) {
    char sz[32];
    xpl_size_str(XD.size, sz, sizeof sz);
    snprintf(XA.head, sizeof XA.head, tr("Analyse du dossier en cours…  %d fichiers, %d dossiers, %s"), XD.files, XD.dirs, sz);
  }
  if (xb_busy()) SDL_Delay(6);                   /* l'ecran laisse du temps a la lecture */
  int pw = W - 160, ph = H - 110, px = 80, py = 55;
  glass_panel(px, py, pw, ph);
  const char *name = strrchr(XF.path, '/') ? strrchr(XF.path, '/') + 1 : XF.path;
  if (XA.isdir) xw_folder(px + 30, py + 26, 40);
  else { XItem fake; memset(&fake, 0, sizeof fake); snprintf(fake.name, sizeof fake.name, "%s", name); fake.size = XF.isdev ? -4 : 0; xw_item_icon(&fake, px + 30, py + 26, 40); }
  draw_text(S.f30, name[0] ? name : "/", px + 88, py + 22, 0xffffff, 0, pw - 400);
  draw_text(S.f22, XF.path, px + 88, py + 64, 0x9d9d9d, 0, pw - 400);
  /* le sens, en une phrase */
  int two = XA.sub[0] || XF.isdev;
  fill_round(px + 30, py + 104, pw - 60, two ? 86 : 56, 8, XW_ACC, 34);
  fill_round(px + 30, py + 114, 5, two ? 66 : 36, 2, XW_ACC, 255);
  draw_text(S.f26, XA.head, px + 54, py + 114, 0xffffff, 0, pw - 110);
  if (XF.isdev) {                                /* surveillance : etat, temps restant, octets captures */
    static Uint32 chk;
    static long long end = -1, got;
    if (SDL_GetTicks() - chk > 500) {
      chk = SDL_GetTicks();
      end = xf_watched(XF.path);
      char cp[PATH_LEN], cf[PATH_LEN + 32];
      snprintf(cp, sizeof cp, "captures/%s.bin", strrchr(XF.path, '/') + 1);
      data_path(cf, sizeof cf, cp);
      struct stat cs;
      got = stat(cf, &cs) ? 0 : (long long)cs.st_size;
    }
    char g[32], line[300];
    xpl_size_str(got, g, sizeof g);
    if (end < 0) snprintf(line, sizeof line, tr("□  Surveiller ce périphérique en arrière-plan  ·  %s déjà capturés dans /data/xplorer/captures"), g);
    else if (!end) snprintf(line, sizeof line, tr("●  Surveillance en cours, jusqu'à l'arrêt (□)  ·  %s capturés"), g);
    else {
      long rest = (long)(end - (long long)time(NULL));
      if (rest < 0) rest = 0;
      snprintf(line, sizeof line, tr("●  Surveillance en cours, reste %ld min %02ld s (□ arrête)  ·  %s capturés"), rest / 60, rest % 60, g);
    }
    snprintf(XA.sub, sizeof XA.sub, "%s", line);
  }
  if (XA.sub[0]) draw_text(S.f22, XA.sub, px + 54, py + 152, XF.isdev && strncmp(XA.sub, "□", strlen("□")) ? 0x35d07f : C_SUB, 0, pw - 110);
  /* onglets */
  int ty = py + (two ? 206 : 176), tx = px + 30;
  for (int t = 0; t < XT_COUNT; t++) {
    if (!xa_tab_ok(t)) continue;
    int on = t == XA.tab;
    int tw = draw_text(S.f22, tr(XT_NAMES[t]), tx + 14, ty + 6, on ? 0xffffff : 0x9d9d9d, 0, 0);
    if (on) fill_round(tx + 14 + tw / 2 - 18, ty + 40, 36, 4, 2, XW_ACC, 255);
    tx += tw + 44;
  }
  if (XA.tab == XT_DEC && XA.decwhat[0]) draw_text(S.f22, XA.decwhat, px + pw - 40, ty + 6, 0x9d9d9d, 2, 0);
  int cy = ty + 52, ch = py + ph - 64 - cy;
  fill_round(px + 30, cy, pw - 60, ch, 8, C_WIN, 255);
  outline_round(px + 30, cy, pw - 60, ch, 8, 1, 0xffffff, 20);
  int lh = 32, vis = (ch - 20) / lh, total = xa_tab_lines(XA.tab);
  int *top = &XA.top[XA.tab];
  if (*top > total - vis) *top = total - vis;
  if (*top < 0) *top = 0;
  int x0 = px + 50, y0 = cy + 12, w = pw - 100;
  switch (XA.tab) {
  case XT_ANA:
    for (int r = 0; r < vis && *top + r < XA.n; r++) {
      int i = *top + r, yy = y0 + r * lh;
      if (XA.v[i][0] == '\xc2' && !strncmp(XA.v[i], "§", strlen("§"))) {   /* titre de partie */
        draw_text(S.f22, XA.v[i] + strlen("§"), x0, yy + 2, XW_ACC, 0, w);
        xw_rect(x0, yy + lh - 4, w, 1, 0xffffff, 26);
        continue;
      }
      if (XA.k[i][0]) draw_text(S.f22, XA.k[i], x0 + 10, yy, 0x9d9d9d, 0, 300);
      draw_text(S.f22, XA.v[i], x0 + (XA.k[i][0] ? 330 : 10), yy, 0xffffff, 0, w - 340);
    }
    break;
  case XT_MAP: xb_draw_map(x0, y0 + 10, w, ch - 30); break;
  case XT_TXT: xa_draw_text(XF.buf, XF.len, *top, vis, x0 - 20, y0, lh, w); break;
  case XT_HEX: xa_draw_hex(XF.buf, XF.len, *top, vis, x0, y0, lh, w); break;
  case XT_STR:
    if (!XA.nstr) draw_text(S.f22, tr("Aucune chaîne lisible"), x0, y0, 0x9d9d9d, 0, 0);
    for (int r = 0; r < vis && *top + r < XA.nstr; r++) {
      int i = *top + r;
      char o[24], s[300];
      snprintf(o, sizeof o, XA.slen[i] < 0 ? "0x%06x ¹⁶" : "0x%06x", XA.soff[i]);
      xa_str_get(XF.buf, i, s, sizeof s);
      draw_text(S.f22, o, x0, y0 + r * lh, XW_ACC, 0, 0);
      draw_text(S.f22, s, x0 + 130, y0 + r * lh, 0xe0e0e0, 0, w - 140);
    }
    break;
  case XT_DEC:
    if (xa_is_text(XA.dec, XA.declen)) xa_draw_text(XA.dec, XA.declen, *top, vis, x0 - 20, y0, lh, w);
    else xa_draw_hex(XA.dec, XA.declen, *top, vis, x0, y0, lh, w);
    break;
  }
  if (total > vis) {
    int kh = (ch - 20) * vis / total, ky = cy + 10 + (ch - 20 - kh) * *top / (total - vis);
    if (kh < 30) kh = 30;
    fill_round(px + pw - 44, ky, 5, kh, 2, 0x9d9d9d, 200);
    char pg[64];
    snprintf(pg, sizeof pg, tr("ligne %d / %d"), *top + 1, total);
    draw_text(S.f22, pg, px + pw - 40, py + ph - 48, 0x9d9d9d, 2, 0);
  }
  const char *hint = XA.isdir ? "▲▼  Défiler      L2 R2  Page      ○  Fermer"
                   : "◀ ▶  Onglets      △  Analyse complète      □  Extraire      R1  Éditer (hexa)      L1  Suivre en direct      ○  Fermer";
  if (XH.on) hint = "◀ ▶ ▲▼  Octet      ✕  Écrire des octets      △  Enregistrer (original en .orig)      ○  Quitter l'édition";
  if (XF.isdev) hint = "◀ ▶  Onglets      ▲▼  Défiler      △  Sauvegarder (image, ISO pour un disque)      □  Surveiller      ○  Fermer";
  draw_text(S.f22, tr(hint), px + 40, py + ph - 48, 0x9d9d9d, 0, pw - 400);
  if (XF.wmenu) draw_list_panel(tr("Surveiller pendant…"), 5, xf_dur_label, XF.wsel);
}
static void xa_input(int in) {
  int page = 20, *top = &XA.top[XA.tab];
  if (in == IN_UP) (*top)--;
  else if (in == IN_DOWN) (*top)++;
  else if (in == IN_L2) *top -= page;
  else if (in == IN_R2) *top += page;
  else if (in == IN_LEFT || in == IN_RIGHT) {
    int t = XA.tab;
    for (int k = 0; k < XT_COUNT; k++) {
      t = (t + (in == IN_RIGHT ? 1 : XT_COUNT - 1)) % XT_COUNT;
      if (xa_tab_ok(t)) break;
    }
    if (t != XA.tab) { XA.tab = t; sfx(SFX_MOVE); }
  }
  if (*top < 0) *top = 0;
}

/* ===== presse-papiers : Copier / Couper puis Coller ici, comme dans Windows ===== */
enum { XW_COPY, XW_CUT, XW_PASTE, XW_COPYTO, XW_MOVETO, XW_ANALYZE, XW_DELETE, XW_FOUILLE, XW_RESUME, XW_DISCISO, XW_DISCAN,
       XW_RUNELF, XW_COMPARE, XW_RENAME, XW_NEWFOLDER, XW_CHMOD, XW_REMOUNT, XW_EDITTEXT, XW_EXTRACT,
       XW_FAVHERE, XW_FAVSEL, XW_UNFAV, XW_UNMARK };
static int xw_is_archive(const char *name);
static const char *const XW_ACT_NAMES[] = { "Copier", "Couper", "Coller ici", "Copier vers…", "Déplacer vers…", "Analyser", "Supprimer",
                                            "Fouiller dans ce dossier…", "Reprendre la fouille", "Copier le jeu du disque (ps5-app-dumper)", "Analyser le disque brut",
                                            "Lancer ce payload (chargeur ELF, port 9021)", "Comparer avec le presse-papiers",
                                            "Renommer", "Nouveau dossier", "Changer les droits…", "Remonter ce disque en écriture",
                                            "Éditer le texte", "Extraire ici (dans un sous-dossier)",
                                            "Épingler ce dossier aux favoris", "Épingler aux favoris", "Retirer des favoris", "Tout décocher" };
static int xw_acts[16];
static char xw_act_buf[16][320];
static const char *xw_act_label(int i) { return xw_act_buf[i]; }
/* menu du lecteur de disques (△ sur sa tuile ou dans le volet de gauche) */
static void xw_open_disc_actions(void) {
  xw_nacts = 0;
  xw_acts[xw_nacts++] = XW_DISCISO;
  xw_acts[xw_nacts++] = XW_DISCAN;
  xw_acts[xw_nacts++] = XW_FOUILLE;
  for (int i = 0; i < xw_nacts; i++) snprintf(xw_act_buf[i], sizeof xw_act_buf[0], "%s", tr(XW_ACT_NAMES[xw_acts[i]]));
  snprintf(XS.src, sizeof XS.src, "%s", "/mnt/disc");
  XS.act_sel = 0;
  XS.view = XV_ACTIONS;
}
/* le disque qui contient p est-il en lecture seule ? Le bootstrap donne les points de montage
   (l'application elle-meme ne peut pas interroger le systeme de fichiers). Inconnu : oui. */
static int xw_readonly(const char *p) {
  char *txt = NULL;
  size_t len = 0;
  if (dx_net_query("?mnt", &txt, &len) || !txt) return 1;
  int ro = 1;
  size_t best = 0;
  for (char *l = strtok(txt, "\n"); l; l = strtok(NULL, "\n")) {
    char *f[6] = { 0 };
    int k = 0;
    for (char *q = l; k < 6 && q; k++) { f[k] = q; q = strchr(q, '\t'); if (q) *q++ = 0; }
    if (k < 6) continue;
    size_t ml = strlen(f[1]);
    int under = ml == 1 ? 1 : !strncmp(p, f[1], ml) && (p[ml] == '/' || !p[ml]);
    if (under && ml >= best) { best = ml; ro = strstr(f[5], "seule") != NULL; }
  }
  free(txt);
  return ro;
}
static void xw_open_fav_actions(void) {          /* menu d'un favori (ecran Ce PC) */
  xw_nacts = 0;
  xw_acts[xw_nacts++] = XW_UNFAV;
  xw_acts[xw_nacts++] = XW_FOUILLE;
  for (int i = 0; i < xw_nacts; i++) snprintf(xw_act_buf[i], sizeof xw_act_buf[0], "%s", tr(XW_ACT_NAMES[xw_acts[i]]));
  XS.act_sel = 0;
  XS.view = XV_ACTIONS;
}
static void xw_open_actions(int has_item) {
  xw_nacts = 0;
  int nm = xm_count();
  if (nm) {                                      /* plusieurs elements coches */
    static const int A[] = { XW_COPY, XW_CUT, XW_PASTE, XW_COPYTO, XW_MOVETO, XW_DELETE, XW_UNMARK };
    char cnt[64];
    snprintf(cnt, sizeof cnt, tr("%d éléments"), nm);
    for (size_t k = 0; k < sizeof A / sizeof *A; k++) {
      if (A[k] == XW_PASTE && !xw_clip[0]) continue;
      int i = xw_nacts++;
      xw_acts[i] = A[k];
      if (A[k] == XW_UNMARK || A[k] == XW_PASTE) snprintf(xw_act_buf[i], sizeof xw_act_buf[0], "%s", tr(XW_ACT_NAMES[A[k]]));
      else snprintf(xw_act_buf[i], sizeof xw_act_buf[0], "%s  ·  %s", tr(XW_ACT_NAMES[A[k]]), cnt);
    }
    if (XS.nit && XS.sel < XS.nit) snprintf(XS.src, sizeof XS.src, "%s/%s", XS.path, XM.name[0]);
    XS.act_sel = 0;
    XS.view = XV_ACTIONS;
    return;
  }
  if (has_item) { xw_acts[xw_nacts++] = XW_COPY; xw_acts[xw_nacts++] = XW_CUT; }
  if (xw_clip[0]) xw_acts[xw_nacts++] = XW_PASTE;
  int file = has_item && XS.sel < XS.nit && !XS.it[XS.sel].dir;
  if (file) {                                    /* un programme : on peut le lancer */
    const char *nm = XS.it[XS.sel].name, *dot = strrchr(nm, '.');
    if (dot && (!strcasecmp(dot, ".elf") || !strcasecmp(dot, ".bin") || !strcasecmp(dot, ".self"))) xw_acts[xw_nacts++] = XW_RUNELF;
  }
  if (file && xw_clip[0] && strcmp(xw_clip, XS.src)) xw_acts[xw_nacts++] = XW_COMPARE;
  if (file && xw_is_archive(XS.it[XS.sel].name)) xw_acts[xw_nacts++] = XW_EXTRACT;
  int textlike = 0;                              /* editer le texte : petits fichiers qui ne sont pas des medias */
  if (file) {
    const char *nm = XS.it[XS.sel].name, *dot = strrchr(nm, '.');
    int prog = dot && (!strcasecmp(dot, ".elf") || !strcasecmp(dot, ".bin") || !strcasecmp(dot, ".self") || !strcasecmp(dot, ".prx") ||
                       !strcasecmp(dot, ".sprx") || !strcasecmp(dot, ".pkg") || !strcasecmp(dot, ".iso") || !strcasecmp(dot, ".exfat"));
    textlike = XS.it[XS.sel].size >= 0 && XS.it[XS.sel].size <= 6LL * 1024 * 1024 && !prog &&
               !xi_is_image(nm) && !xau_is_audio(nm) && !xw_is_archive(nm);
  }
  if (has_item) { xw_acts[xw_nacts++] = XW_RENAME; if (textlike) xw_acts[xw_nacts++] = XW_EDITTEXT; xw_acts[xw_nacts++] = XW_COPYTO; xw_acts[xw_nacts++] = XW_MOVETO; xw_acts[xw_nacts++] = XW_ANALYZE; xw_acts[xw_nacts++] = XW_CHMOD; xw_acts[xw_nacts++] = XW_DELETE; }
  xw_acts[xw_nacts++] = XW_NEWFOLDER;
  if (xw_readonly(XS.path[0] ? XS.path : "/")) xw_acts[xw_nacts++] = XW_REMOUNT;   /* seulement si le disque est en lecture seule */
  xw_acts[xw_nacts++] = XW_FOUILLE;
  if (xq_has_results()) xw_acts[xw_nacts++] = XW_RESUME;
  if (has_item && XS.sel < XS.nit && XS.it[XS.sel].dir) xw_acts[xw_nacts++] = XW_FAVSEL;   /* epingler le dossier choisi */
  if (XS.path[0]) xw_acts[xw_nacts++] = XW_FAVHERE;                                      /* ou celui ou l'on est */
  for (int i = 0; i < xw_nacts; i++) {
    if (xw_acts[i] == XW_FAVSEL) {
      const char *b = strrchr(XS.src, '/') ? strrchr(XS.src, '/') + 1 : XS.src;
      snprintf(xw_act_buf[i], sizeof xw_act_buf[0], tr(xfav_find(XS.src) >= 0 ? "Retirer « %s » des favoris" : "Épingler « %s » aux favoris"), b);
    } else if (xw_acts[i] == XW_FAVHERE) {
      snprintf(xw_act_buf[i], sizeof xw_act_buf[0], "%s", tr(xfav_find(XS.path) >= 0 ? "Retirer ce dossier des favoris" : "Épingler ce dossier aux favoris"));
    } else if (xw_acts[i] == XW_PASTE) {
      const char *b = strrchr(xw_clip, '/') ? strrchr(xw_clip, '/') + 1 : xw_clip;
      snprintf(xw_act_buf[i], sizeof xw_act_buf[0], "%s  ·  %s", tr("Coller ici"), b);
    } else snprintf(xw_act_buf[i], sizeof xw_act_buf[0], "%s", tr(XW_ACT_NAMES[xw_acts[i]]));
  }
  XS.act_sel = 0;
  XS.view = XV_ACTIONS;
}
static int xw_is_archive(const char *name) {
  static const char *const E[] = { ".zip", ".7z", ".rar", ".tar", ".gz", ".tgz", ".bz2", ".tbz", ".tbz2",
                                   ".xz", ".txz", ".zst", ".tzst", ".lz", ".lzma", ".cab", ".cpio", ".ar", ".a" };
  const char *dot = strrchr(name, '.');
  if (!dot) return 0;
  for (size_t i = 0; i < sizeof E / sizeof *E; i++) if (!strcasecmp(dot, E[i])) return 1;
  /* .tar.gz, .tar.bz2, .tar.xz */
  size_t l = strlen(name);
  if (l > 7 && (!strcasecmp(name + l - 7, ".tar.gz") || !strcasecmp(name + l - 7, ".tar.xz"))) return 1;
  if (l > 8 && !strcasecmp(name + l - 8, ".tar.bz2")) return 1;
  return 0;
}
static void xw_extract(void) {
  char parent[1100], stem[256];
  snprintf(parent, sizeof parent, "%s", XS.src);
  char *sl = strrchr(parent, '/');
  const char *base = sl ? sl + 1 : parent;
  snprintf(stem, sizeof stem, "%s", base);
  if (sl && sl != parent) *sl = 0; else strcpy(parent, "");
  char *dot = strrchr(stem, '.');                 /* .tar.gz -> on enleve les deux */
  size_t sl2 = strlen(stem);
  if (sl2 > 7 && !strcasecmp(stem + sl2 - 7, ".tar.gz")) stem[sl2 - 7] = 0;
  else if (dot && dot != stem) *dot = 0;
  snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s/%s", parent, stem);
  xpl_job("extract");
}
/* nom libre dans le dossier ouvert : « nom », sinon « nom - Copie », « nom - Copie (2) »... */
static void xw_free_name(const char *base, char *name, size_t nn) {
  char full[1400], dst[1300];
  snprintf(name, nn, "%s", base);
  const char *dot = strrchr(base, '.');
  int stem = dot && dot != base ? (int)(dot - base) : (int)strlen(base);
  struct stat st;
  for (int k = 1; k < 200; k++) {
    snprintf(dst, sizeof dst, "%s/%s", XS.path, name);
    xpl_full(full, sizeof full, dst);
    if (lstat(full, &st)) break;
    if (k == 1) snprintf(name, nn, "%.*s - %s%s", stem, base, tr("Copie"), dot && dot != base ? dot : "");
    else snprintf(name, nn, "%.*s - %s (%d)%s", stem, base, tr("Copie"), k, dot && dot != base ? dot : "");
  }
}
/* file d'operations : XJQ.src / XJQ.nn remplis ; une seule confirmation pour tout */
static void xjq_start(const char *op, const char *dst, int n) {
  if (n <= 0) { XS.view = XV_LIST; return; }
  XJQ.n = n; XJQ.i = 0; XJQ.active = 1; XJQ.shown = 1;
  snprintf(XJQ.op, sizeof XJQ.op, "%s", op);
  snprintf(XJQ.dst, sizeof XJQ.dst, "%s", dst);
  snprintf(XS.src, sizeof XS.src, "%s", XJQ.src[0]);
  snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s", dst);
  snprintf(xw_newname, sizeof xw_newname, "%s", XJQ.nn[0]);
  plat_log("xplorer : %s de %d elements", op, n);
  XJQ.starting = 1;
  xpl_job(op);
  XJQ.starting = 0;
  if (XS.view != XV_PROGRESS && XS.view != XV_CONFIRM) XJQ.active = XJQ.shown = 0;   /* refuse (message affiche) */
}
static int xm_to_batch(void) {                   /* elements coches -> file */
  if (xm_alloc()) return 0;
  int n = xm_count();
  for (int i = 0; i < n; i++) { snprintf(XJQ.src[i], sizeof XJQ.src[0], "%s/%s", XS.path, XM.name[i]); XJQ.nn[i][0] = 0; }
  return n;
}
static void xw_paste(void) {
  if (XCB.n > 1) {                               /* plusieurs elements */
    int n = 0;
    for (int i = 0; i < XCB.n; i++) {
      const char *b = strrchr(XCB.path[i], '/') ? strrchr(XCB.path[i], '/') + 1 : XCB.path[i];
      char parent[1024];
      snprintf(parent, sizeof parent, "%.*s", (int)(b - XCB.path[i] - 1 > 0 ? b - XCB.path[i] - 1 : 0), XCB.path[i]);
      if (XCB.cut && !strcmp(parent, XS.path)) continue;   /* deja dans ce dossier */
      char name[256];
      xw_free_name(b, name, sizeof name);
      snprintf(XJQ.src[n], sizeof XJQ.src[0], "%s", XCB.path[i]);
      snprintf(XJQ.nn[n], sizeof XJQ.nn[0], "%s", strcmp(name, b) ? name : "");
      n++;
    }
    if (!n) { toast(tr("Il est déjà dans ce dossier")); XS.view = XV_LIST; return; }
    xjq_start(XCB.cut ? "move" : "copy", XS.path[0] ? XS.path : "/", n);
    return;
  }
  const char *base = strrchr(xw_clip, '/') ? strrchr(xw_clip, '/') + 1 : xw_clip;
  char parent[1024];
  snprintf(parent, sizeof parent, "%.*s", (int)(base - xw_clip - 1 > 0 ? base - xw_clip - 1 : 0), xw_clip);
  if (xw_clip_cut && !strcmp(parent, XS.path)) { toast(tr("Il est déjà dans ce dossier")); XS.view = XV_LIST; return; }
  char name[256], full[1400], dst[1300];
  snprintf(name, sizeof name, "%s", base);
  const char *dot = strrchr(base, '.');
  int stem = dot && dot != base ? (int)(dot - base) : (int)strlen(base);
  struct stat st;
  for (int k = 1; k < 200; k++) {                /* deja la : « nom - Copie », « nom - Copie (2) »... */
    snprintf(dst, sizeof dst, "%s/%s", XS.path, name);
    xpl_full(full, sizeof full, dst);
    if (lstat(full, &st)) break;
    if (k == 1) snprintf(name, sizeof name, "%.*s - %s%s", stem, base, tr("Copie"), dot && dot != base ? dot : "");
    else snprintf(name, sizeof name, "%.*s - %s (%d)%s", stem, base, tr("Copie"), k, dot && dot != base ? dot : "");
  }
  snprintf(XS.src, sizeof XS.src, "%s", xw_clip);
  snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s", XS.path[0] ? XS.path : "/");
  snprintf(xw_newname, sizeof xw_newname, "%s", strcmp(name, base) ? name : "");
  xpl_job(xw_clip_cut ? "move" : "copy");
  if (xw_clip_cut && XS.view == XV_PROGRESS) xw_clip[0] = 0;   /* couper : une seule fois (pas si on a annule) */
}
/* « rwxr-xr-x » -> « 755 » pour pre-remplir le clavier des droits */
static void xw_perm_octal(const char *perm, char *out, size_t n) {
  int v = 0;
  if (perm && strlen(perm) >= 10)
    for (int g = 0; g < 3; g++) {
      int d = 0;
      for (int b = 0; b < 3; b++) if (perm[1 + g * 3 + b] != '-') d |= 4 >> b;
      v = v * 8 + d;
    }
  snprintf(out, n, "%o", v ? v : 0644);
}
/* fin du clavier pour renommer / nouveau dossier / droits */
static void xw_kb_done(int ok, const char *q) {
  if (!ok || !q[0]) { XS.view = XV_LIST; return; }
  if (S.kb_action == ACT_CHMOD) {
    for (const char *c = q; *c; c++) if (*c < '0' || *c > '7') { toast(tr("Droits en octal (ex : 755, 644)")); XS.view = XV_LIST; return; }
    snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s", q);
    xpl_job("chmod");
    return;
  }
  if (strchr(q, '/')) { toast(tr("Le nom ne peut pas contenir « / »")); XS.view = XV_LIST; return; }
  if (!strcmp(q, ".") || !strcmp(q, "..")) { XS.view = XV_LIST; return; }
  if (S.kb_action == ACT_NEWFOLDER) {
    snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s", XS.path[0] ? XS.path : "/");
    snprintf(xw_newname, sizeof xw_newname, "%s", q);
    xpl_job("mkdir");
    return;
  }
  /* renommer : 4e ligne = chemin complet voulu (meme nom : rien a faire) */
  { const char *old = strrchr(XS.src, '/') ? strrchr(XS.src, '/') + 1 : XS.src; if (!strcmp(old, q)) { XS.view = XV_LIST; return; } }
  char parent[1100];
  snprintf(parent, sizeof parent, "%s", XS.src);
  char *sl = strrchr(parent, '/');
  if (sl && sl != parent) *sl = 0; else strcpy(parent, "");
  snprintf(xw_newname, sizeof xw_newname, "%s/%s", parent, q);
  xpl_job("rename");
}
static void xw_action(void) {
  int a = xw_acts[XS.act_sel];
  switch (a) {
  case XW_COPY: case XW_CUT: {
    if (xm_count() && !xm_alloc()) {             /* plusieurs elements */
      XCB.n = xm_count();
      XCB.cut = a == XW_CUT;
      for (int i = 0; i < XCB.n; i++) snprintf(XCB.path[i], sizeof XCB.path[0], "%s/%s", XS.path, XM.name[i]);
      snprintf(xw_clip, sizeof xw_clip, "%s", XCB.path[0]);
      xw_clip_cut = XCB.cut;
      char m[200];
      snprintf(m, sizeof m, tr(a == XW_CUT ? "Coupé : %d éléments" : "Copié : %d éléments"), XCB.n);
      toast(m);
      xm_clear();
      XS.view = XV_LIST;
      break;
    }
    XCB.n = 0;
    snprintf(xw_clip, sizeof xw_clip, "%s", XS.src);
    xw_clip_cut = a == XW_CUT;
    char m[400];
    snprintf(m, sizeof m, "%s : %s", tr(a == XW_CUT ? "Coupé" : "Copié"), strrchr(XS.src, '/') + 1);
    toast(m);
    XS.view = XV_LIST;
    break;
  }
  case XW_PASTE: xw_paste(); break;
  case XW_COPYTO: case XW_MOVETO: xw_move = a == XW_MOVETO; xpl_open_dest(); break;
  case XW_ANALYZE:
    if (XS.nit && XS.it[XS.sel].dir) xa_open_dir(XS.src);
    else xpl_open_file();
    break;
  case XW_DELETE:
    if (xm_count()) { xjq_start("delete", "", xm_to_batch()); break; }
    XS.dst_dir[0] = 0; xw_newname[0] = 0; xpl_job("delete"); break;
  case XW_UNMARK: xm_clear(); XS.view = XV_LIST; break;
  case XW_FOUILLE: xq_open(XS.focus ? XS.path : XS.fav_on ? XFAV.path[XS.fav_sel] : XS.st[XS.st_sel].path); break;
  case XW_FAVSEL: xfav_toggle(XS.src); XS.view = XV_LIST; break;
  case XW_FAVHERE: xfav_toggle(XS.path); XS.view = XV_LIST; break;
  case XW_UNFAV: if (XS.fav_sel < XFAV.n) xfav_toggle(XFAV.path[XS.fav_sel]); XS.view = XV_LIST; break;
  case XW_DISCISO:                               /* copie du jeu : ps5-app-dumper (dossier de jeu PS5 sur cle USB) */
    XS.src[0] = 0; XS.dst_dir[0] = 0; xw_newname[0] = 0;
    xpl_job("dumper");
    break;
  case XW_DISCAN: xpl_open_path("/dev/cd0"); break;
  case XW_RUNELF: XS.dst_dir[0] = 0; xpl_job("elf"); break;
  case XW_COMPARE: xc_start(); break;
  case XW_RESUME: xq_resume(); break;
  case XW_RENAME: {
    const char *nm = strrchr(XS.src, '/') ? strrchr(XS.src, '/') + 1 : XS.src;
    open_keyboard(tr("Nouveau nom"), nm, ACT_RENAME);
    break;
  }
  case XW_NEWFOLDER: open_keyboard(tr("Nom du nouveau dossier"), "", ACT_NEWFOLDER); break;
  case XW_CHMOD: {
    char oct[8] = "644";
    if (XS.nit && XS.sel < XS.nit) xw_perm_octal(XS.it[XS.sel].perm, oct, sizeof oct);
    open_keyboard(tr("Droits en octal (ex : 755, 644)"), oct, ACT_CHMOD);
    break;
  }
  case XW_REMOUNT:
    snprintf(XS.src, sizeof XS.src, "%s", XS.path[0] ? XS.path : "/");
    XS.dst_dir[0] = 0;
    xpl_job("mount");
    break;
  case XW_EDITTEXT: {
    const char *e = xe_open(XS.src) ? xe_error() : NULL;
    if (e) { toast(tr(e[0] ? e : "Lecture impossible")); XS.view = XV_LIST; }
    else XS.view = XV_EDIT;
    break;
  }
  case XW_EXTRACT: xw_extract(); break;
  }
}

/* ---- SHA-256 par morceaux (fichiers de toute taille) ---- */
typedef struct { uint32_t h[8]; uint64_t len; unsigned char buf[64]; int n; } XSha;
static const uint32_t XSHA_K[64] = {
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
  0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
  0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
  0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
#define XROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void xsha_block(XSha *s, const unsigned char *p) {
  uint32_t w[64], a[8];
  for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = XROR(w[i - 15], 7) ^ XROR(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = XROR(w[i - 2], 17) ^ XROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  for (int i = 0; i < 8; i++) a[i] = s->h[i];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = XROR(a[4], 6) ^ XROR(a[4], 11) ^ XROR(a[4], 25), ch = (a[4] & a[5]) ^ (~a[4] & a[6]);
    uint32_t t1 = a[7] + S1 + ch + XSHA_K[i] + w[i];
    uint32_t S0 = XROR(a[0], 2) ^ XROR(a[0], 13) ^ XROR(a[0], 22), mj = (a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]);
    uint32_t t2 = S0 + mj;
    a[7] = a[6]; a[6] = a[5]; a[5] = a[4]; a[4] = a[3] + t1; a[3] = a[2]; a[2] = a[1]; a[1] = a[0]; a[0] = t1 + t2;
  }
  for (int i = 0; i < 8; i++) s->h[i] += a[i];
}
static void xsha_init(XSha *s) {
  static const uint32_t H0[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
  memcpy(s->h, H0, sizeof H0);
  s->len = 0; s->n = 0;
}
static void xsha_add(XSha *s, const unsigned char *p, size_t n) {
  s->len += n;
  while (n) {
    if (!s->n && n >= 64) { xsha_block(s, p); p += 64; n -= 64; continue; }
    size_t k = 64 - s->n < n ? 64 - (size_t)s->n : n;
    memcpy(s->buf + s->n, p, k); s->n += (int)k; p += k; n -= k;
    if (s->n == 64) { xsha_block(s, s->buf); s->n = 0; }
  }
}
static void xsha_hex(XSha *s, char out[65]) {
  uint64_t bits = s->len * 8;
  unsigned char pad = 0x80, z = 0, lb[8];
  xsha_add(s, &pad, 1);
  while (s->n != 56) xsha_add(s, &z, 1);
  for (int i = 0; i < 8; i++) lb[i] = (unsigned char)(bits >> (56 - 8 * i));
  xsha_add(s, lb, 8);
  for (int i = 0; i < 8; i++) snprintf(out + i * 8, 9, "%08x", s->h[i]);
}

/* ---- recherche ---- */
enum { FQ_NAME, FQ_TEXT, FQ_HEX, FQ_PROG, FQ_PKG, FQ_GAME, FQ_KEYS, FQ_IMG, FQ_ARCH, FQ_BIG, FQ_RECENT, FQ_DUP, FQ_COUNT };
static const char *const FQ_LABELS[FQ_COUNT] = {
  "Par nom…", "Par contenu (texte écrit à l'intérieur)…", "Par octets (hexadécimal : 89 50 4E 47)…", "Programmes et payloads (ELF, SELF)", "Paquets d'installation (PKG)",
  "Jeux et applications (leur vrai nom)", "Secrets : clés, mots de passe, jetons", "Images", "Archives et données compressées",
  "Les plus gros fichiers", "Modifiés ces dernières 48 heures", "Doublons (fichiers identiques)" };
#define XQ_MAX 20000
#define XQ_BIG 300
typedef struct { char path[600], what[200]; long long size; time_t mtime; int dir; } XQRes;
static struct {
  int crit, sel, top, open, from_file;
  char root[1024], needle[128];
  SDL_mutex *mx;
  SDL_atomic_t running, cancel;
  XQRes *res;
  int nres;
  long long files, dirs, bytes, errors;
  char cur[600];
  Uint32 t0, t1;
  int truncated;
} XQ;

static int xq_find_ci(const unsigned char *b, long n, const char *nd, int nl, int utf16) {
  if (nl <= 0) return -1;
  int step = utf16 ? 2 : 1;
  long span = (long)nl * step;
  unsigned char c0 = (unsigned char)tolower((unsigned char)nd[0]);
  for (long i = 0; i + span <= n; i++) {
    if ((unsigned char)tolower(b[i]) != c0) continue;
    int k = 0;
    for (; k < nl; k++) {
      if ((unsigned char)tolower(b[i + (long)k * step]) != (unsigned char)tolower((unsigned char)nd[k])) break;
      if (utf16 && b[i + (long)k * step + 1] != 0) break;
    }
    if (k == nl) return (int)i;
  }
  return -1;
}
static void xq_push(const char *path, long long size, time_t mt, int dir, const char *fmt, ...) {
  SDL_LockMutex(XQ.mx);
  if (XQ.nres < XQ_MAX) {
    XQRes *r = &XQ.res[XQ.nres++];
    snprintf(r->path, sizeof r->path, "%s", path);
    r->size = size; r->mtime = mt; r->dir = dir;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->what, sizeof r->what, fmt, ap);
    va_end(ap);
  } else XQ.truncated = 1;
  SDL_UnlockMutex(XQ.mx);
}
static void xq_push_big(const char *path, long long size, time_t mt) {   /* les XQ_BIG plus gros, tries */
  SDL_LockMutex(XQ.mx);
  int n = XQ.nres;
  if (n < XQ_BIG || size > XQ.res[n - 1].size) {
    int i = n < XQ_BIG ? n : n - 1;
    while (i > 0 && XQ.res[i - 1].size < size) { XQ.res[i] = XQ.res[i - 1]; i--; }
    snprintf(XQ.res[i].path, sizeof XQ.res[i].path, "%s", path);
    XQ.res[i].size = size; XQ.res[i].mtime = mt; XQ.res[i].dir = 0; XQ.res[i].what[0] = 0;
    if (n < XQ_BIG) XQ.nres++;
  }
  SDL_UnlockMutex(XQ.mx);
}
/* extrait autour d'une trouvaille : quelques mots lisibles */
static void xq_snip(const unsigned char *b, long n, long at, int utf16, char *o, size_t on) {
  long s = at - 30 * (utf16 ? 2 : 1), e = at + 60 * (utf16 ? 2 : 1);
  if (s < 0) s = 0;
  if (e > n) e = n;
  size_t k = 0;
  for (long i = s; i < e && k < on - 1; i += utf16 ? 2 : 1) {
    unsigned char c = b[i];
    char ch = c > 32 && c < 127 ? (char)c : ' ';
    if (ch == ' ' && (!k || o[k - 1] == ' ')) continue;
    o[k++] = ch;
  }
  o[k] = 0;
}
static int xq_sfo_get(const unsigned char *b, long n, const char *want, char *o, size_t on) {   /* une cle d'un param.sfo */
  if (n < 20 || memcmp(b, "\0PSF", 4)) return -1;
  uint32_t kt = xa32(b + 8, 0), dt = xa32(b + 12, 0), cnt = xa32(b + 16, 0);
  for (uint32_t i = 0; i < cnt && i < 200; i++) {
    long e = 20 + (long)i * 16;
    if (e + 16 > n) break;
    uint16_t ko = xa16(b + e, 0);
    uint32_t len = xa32(b + e + 4, 0), off = xa32(b + e + 12, 0);
    if (kt + ko >= n || dt + off >= n) continue;
    if (strncmp((const char *)b + kt + ko, want, n - kt - ko)) continue;
    long m = (long)len < (long)on - 1 ? (long)len : (long)on - 1;
    if (dt + off + m > n) m = n - dt - off;
    xa_cstr(b + dt + off, m, o, on);
    return 0;
  }
  return -1;
}

static unsigned char *xq_buf;                    /* lecture des fichiers (fil de recherche) */
#define XQ_CHUNK (1 << 20)
typedef struct { long long size; uint32_t off; } XQDup;
static XQDup *xq_dups;
static char *xq_pool;
static int xq_ndup, xq_capdup;
static size_t xq_poolsz, xq_poolcap;

static void xq_file(const char *full, const char *rel, struct stat *st) {
  const char *name = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
  if (XQ.crit != FQ_NAME && XQ.crit != FQ_BIG && XQ.crit != FQ_RECENT && XQ.crit != FQ_DUP) {
    snprintf(XQ.cur, sizeof XQ.cur, "%s", rel);  /* fichier en cours (affichage seulement : sans verrou) */
  }
  long long size = st->st_size;
  switch (XQ.crit) {
  case FQ_NAME:
    if (xa_has(name, XQ.needle)) xq_push(rel, size, st->st_mtime, 0, "%s", tr("nom"));
    return;
  case FQ_BIG: xq_push_big(rel, size, st->st_mtime); return;
  case FQ_RECENT: if (st->st_mtime > time(NULL) - 48 * 3600) xq_push(rel, size, st->st_mtime, 0, "%s", ""); return;
  case FQ_DUP:
    if (size < 4096 || xq_ndup >= 400000) return;
    if (xq_ndup == xq_capdup) { xq_capdup = xq_capdup ? xq_capdup * 2 : 8192; xq_dups = realloc(xq_dups, xq_capdup * sizeof *xq_dups); }
    size_t l = strlen(rel) + 1;
    if (xq_poolsz + l > xq_poolcap) { xq_poolcap = xq_poolcap ? xq_poolcap * 2 : (1 << 20); xq_pool = realloc(xq_pool, xq_poolcap); }
    if (!xq_dups || !xq_pool) return;
    memcpy(xq_pool + xq_poolsz, rel, l);
    xq_dups[xq_ndup].size = size; xq_dups[xq_ndup].off = (uint32_t)xq_poolsz;
    xq_poolsz += l; xq_ndup++;
    return;
  case FQ_GAME: {
    if (strcasecmp(name, "param.sfo") && strcasecmp(name, "param.json")) return;
    char game[600];
    snprintf(game, sizeof game, "%s", rel);
    char *sl = strrchr(game, '/');
    if (sl) *sl = 0;
    if (strlen(game) > 8 && !strcmp(game + strlen(game) - 8, "/sce_sys")) game[strlen(game) - 8] = 0;
    if (!strcasecmp(name, "param.json")) {
      json_error_t err;
      json_t *j = json_load_file(full, 0, &err);
      if (!j) return;
      json_t *lp = json_object_get(j, "localizedParameters");
      const char *dl = json_string_value(json_object_get(lp, "defaultLanguage"));
      const char *nm = dl ? json_string_value(json_object_get(json_object_get(lp, dl), "titleName")) : NULL;
      const char *id = json_string_value(json_object_get(j, "titleId"));
      const char *ver = json_string_value(json_object_get(j, "contentVersion"));
      if (id) xq_push(game, -1, st->st_mtime, 1, "PS5  ·  « %s »  %s%s%s", nm ? nm : "?", id, ver ? "  v" : "", ver ? ver : "");
      json_decref(j);
    } else {
      FILE *f = fopen(full, "rb");
      if (!f) return;
      long n = (long)fread(xq_buf, 1, 64 * 1024, f);
      fclose(f);
      char t[200] = "?", id[32] = "", cat[16] = "", v[32] = "";
      xq_sfo_get(xq_buf, n, "TITLE", t, sizeof t);
      xq_sfo_get(xq_buf, n, "TITLE_ID", id, sizeof id);
      xq_sfo_get(xq_buf, n, "CATEGORY", cat, sizeof cat);
      if (xq_sfo_get(xq_buf, n, "APP_VER", v, sizeof v)) xq_sfo_get(xq_buf, n, "VERSION", v, sizeof v);
      if (id[0]) xq_push(game, -1, st->st_mtime, 1, "PS4  ·  « %s »  %s  %s  v%s", t, id, tr(xa_cat_name(cat)), v);
    }
    return;
  }
  default: break;
  }
  /* les autres criteres lisent le fichier */
  int fd = xopen(full);
  if (fd < 0) { XQ.errors++; return; }
  if (XQ.crit == FQ_PROG || XQ.crit == FQ_PKG || XQ.crit == FQ_IMG || XQ.crit == FQ_ARCH) {
    long n = xread(fd, xq_buf, 0x8010);
    xclose(fd);
    if (n <= 0) return;
    XQ.bytes += n;
    const char *k = xa_kind(xq_buf, n);
    if (!k) return;
    int ok = XQ.crit == FQ_PROG ? (strstr(k, "ELF") || strstr(k, "SELF") || strstr(k, "Windows"))
           : XQ.crit == FQ_PKG ? strstr(k, "PKG") != NULL
           : XQ.crit == FQ_IMG ? (!strncmp(k, "Image", 5) || !strncmp(k, "Texture", 7))
           : (strstr(k, "Archive") || strstr(k, "compress") || strstr(k, "Données"));
    if (!ok) return;
    char extra[120] = "";
    if (!strcmp(k, "Programme ELF") && n >= 64) {
      uint16_t ty = xa16(xq_buf + 16, 0), mach = xa16(xq_buf + 18, 0);
      int payload = mach == 62 && (ty == 2 || ty == 3) && (xq_buf[7] == 9 || xq_buf[7] == 0);
      snprintf(extra, sizeof extra, "  ·  %s", tr(ty >= 0xfe00 ? "programme Sony déchiffré" : payload ? "payload possible" : "programme"));
    }
    if (strstr(k, "PKG PS4") && n >= 0x80) { char cid[40]; xa_cstr(xq_buf + 0x40, 36, cid, sizeof cid); snprintf(extra, sizeof extra, "  ·  %s", cid); }
    if (!strcmp(k, "Image PNG") && n >= 24) snprintf(extra, sizeof extra, "  ·  %u × %u", xa32(xq_buf + 16, 1), xa32(xq_buf + 20, 1));
    xq_push(rel, size, st->st_mtime, 0, "%s%s", tr(k), extra);
    return;
  }
  /* contenu : texte cherche, octets, ou secrets */
  static const char *const KEYS[] = { "-----BEGIN", "PRIVATE KEY", "password", "passwd", "secret", "api_key", "apikey", "token", "authorization:" };
  if (XQ.crit == FQ_KEYS && size > 32LL * 1024 * 1024) { xclose(fd); return; }
  unsigned char hexpat[80]; int hexlen = 0;
  if (XQ.crit == FQ_HEX) {
    for (const char *c = XQ.needle; *c && hexlen < (int)sizeof hexpat;) {
      while (*c == ' ') c++;
      if (!c[0] || !c[1]) break;
      unsigned v;
      if (sscanf(c, "%2x", &v) != 1) { hexlen = 0; break; }
      hexpat[hexlen++] = (unsigned char)v;
      c += 2;
    }
    if (hexlen == 0) { xclose(fd); return; }
  }
  int nl = (int)strlen(XQ.needle), keep = 256;
  long have = 0;
  long long base = 0;
  for (;;) {
    if (SDL_AtomicGet(&XQ.cancel)) break;
    long r = xread(fd, xq_buf + have, XQ_CHUNK - have);
    if (r <= 0) break;
    XQ.bytes += r;
    long n = have + r;
    if (XQ.crit == FQ_HEX) {
      for (long i = 0; i + hexlen <= n; i++)
        if (xq_buf[i] == hexpat[0] && !memcmp(xq_buf + i, hexpat, hexlen)) {
          char sn[120]; int o = 0;
          for (int k = 0; k < hexlen && o < (int)sizeof sn - 4; k++) o += snprintf(sn + o, sizeof sn - o, "%02X ", xq_buf[i + k]);
          xq_push(rel, size, st->st_mtime, 0, "0x%llx  ·  %s", (unsigned long long)(base + i), sn);
          xclose(fd);
          return;
        }
    } else if (XQ.crit == FQ_TEXT) {
      for (int u = 0; u < 2; u++) {
        int at = xq_find_ci(xq_buf, n, XQ.needle, nl, u);
        if (at >= 0) {
          char sn[120];
          xq_snip(xq_buf, n, at, u, sn, sizeof sn);
          xq_push(rel, size, st->st_mtime, 0, "0x%llx%s  ·  %s", (unsigned long long)(base + at), u ? " (UTF-16)" : "", sn);
          xclose(fd);
          return;
        }
      }
    } else {
      if (base == 0 && !xa_is_text(xq_buf, n < 4096 ? n : 4096)) { xclose(fd); return; }   /* secrets : fichiers de texte seulement */
      for (size_t k = 0; k < sizeof KEYS / sizeof KEYS[0]; k++) {
        int at = xq_find_ci(xq_buf, n, KEYS[k], (int)strlen(KEYS[k]), 0);
        if (at < 0) continue;
        char sn[120];
        xq_snip(xq_buf, n, at, 0, sn, sizeof sn);
        xq_push(rel, size, st->st_mtime, 0, "« %s »  0x%llx  ·  %s", KEYS[k], (unsigned long long)(base + at), sn);
        xclose(fd);
        return;
      }
    }
    if (n > keep) { memmove(xq_buf, xq_buf + n - keep, keep); base += n - keep; have = keep; }
    else have = n;
  }
  xclose(fd);
}
static void xq_walk(const char *full, const char *rel, int depth) {
  if (depth > 256 || SDL_AtomicGet(&XQ.cancel)) return;
  snprintf(XQ.cur, sizeof XQ.cur, "%s", rel[0] ? rel : "/");
  DIR *d = opendir(full);
  if (!d) { XQ.errors++; return; }
  struct dirent *e;
  while ((e = readdir(d)) && !SDL_AtomicGet(&XQ.cancel)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char p[1400], r[700];
    snprintf(p, sizeof p, "%s/%s", full, e->d_name);
    snprintf(r, sizeof r, "%s/%s", rel, e->d_name);
    struct stat st;
    if (xlstat(p, &st)) { XQ.errors++; continue; }
    if (S_ISLNK(st.st_mode)) {                   /* lien : jamais suivi (boucles), mais trouve par son nom */
      XQ.files++;
      if (XQ.crit == FQ_NAME && xa_has(e->d_name, XQ.needle)) xq_push(r, -1, st.st_mtime, 0, "%s", tr("lien"));
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      if (!strcmp(r, "/dev") || !strcmp(r, "/proc") || !strcmp(r, "/sys")) continue;
      XQ.dirs++;
      if (XQ.crit == FQ_NAME && xa_has(e->d_name, XQ.needle)) xq_push(r, -1, st.st_mtime, 1, "%s", tr("dossier"));
      xq_walk(p, r, depth + 1);
      continue;
    }
    if (!S_ISREG(st.st_mode)) continue;
    XQ.files++;
    xq_file(p, r, &st);
  }
  closedir(d);
}
static int xq_dup_cmp(const void *a, const void *b) {
  const XQDup *x = a, *y = b;
  return x->size < y->size ? 1 : x->size > y->size ? -1 : 0;
}
static void xq_dup_hash(const char *rel, char out[65]) {      /* debut (1 Mo) + fin (64 Ko) */
  char full[1200];
  xpl_full(full, sizeof full, rel);
  out[0] = 0;
  int fd = xopen(full);
  if (fd < 0) return;
  XSha s;
  xsha_init(&s);
  long r = xread(fd, xq_buf, XQ_CHUNK);
  if (r > 0) { xsha_add(&s, xq_buf, (size_t)r); XQ.bytes += r; }
  off_t end = xlseek(fd, 0, SEEK_END);
  if (end > XQ_CHUNK + 65536) {
    xlseek(fd, end - 65536, SEEK_SET);
    r = xread(fd, xq_buf, 65536);
    if (r > 0) xsha_add(&s, xq_buf, (size_t)r);
  }
  xclose(fd);
  xsha_hex(&s, out);
}
static int xq_thread(void *u) {
  (void)u;
  if (!xq_buf) xq_buf = malloc(XQ_CHUNK + 64);
  char full[1200];
  xpl_full(full, sizeof full, XQ.root);
  xq_ndup = 0; xq_poolsz = 0;
  if (xq_buf) xq_walk(full, XQ.root[0] && strcmp(XQ.root, "/") ? XQ.root : "", 0);
  if (XQ.crit == FQ_DUP && xq_ndup > 1 && !SDL_AtomicGet(&XQ.cancel)) {
    snprintf(XQ.cur, sizeof XQ.cur, "%s", tr("comparaison des fichiers de même taille…"));
    qsort(xq_dups, xq_ndup, sizeof *xq_dups, xq_dup_cmp);
    int group = 0;
    static char hs[64][65];
    for (int i = 0; i < xq_ndup && !SDL_AtomicGet(&XQ.cancel);) {
      int j = i;
      while (j < xq_ndup && xq_dups[j].size == xq_dups[i].size) j++;
      if (j - i >= 2 && j - i <= 64) {
        for (int k = i; k < j; k++) xq_dup_hash(xq_pool + xq_dups[k].off, hs[k - i]);
        int used[64] = { 0 };
        for (int a = i; a < j; a++) {
          if (used[a - i] || !hs[a - i][0]) continue;
          int cnt = 1;
          for (int b = a + 1; b < j; b++) if (!used[b - i] && !strcmp(hs[a - i], hs[b - i])) cnt++;
          if (cnt < 2) continue;
          group++;
          char sz[32];
          xpl_size_str(xq_dups[a].size * (cnt - 1), sz, sizeof sz);
          for (int b = a; b < j; b++)
            if (!used[b - i] && !strcmp(hs[a - i], hs[b - i])) {
              used[b - i] = 1;
              xq_push(xq_pool + xq_dups[b].off, xq_dups[b].size, 0, 0, tr("groupe %d  ·  %d copies identiques  ·  %s de place perdue"), group, cnt, sz);
            }
        }
      }
      i = j;
    }
  }
  if (XQ.crit == FQ_RECENT) {                    /* les plus recents d'abord */
    SDL_LockMutex(XQ.mx);
    for (int a = 1; a < XQ.nres; a++) {
      XQRes t = XQ.res[a];
      int b = a;
      while (b > 0 && XQ.res[b - 1].mtime < t.mtime) { XQ.res[b] = XQ.res[b - 1]; b--; }
      XQ.res[b] = t;
    }
    SDL_UnlockMutex(XQ.mx);
  }
  XQ.t1 = SDL_GetTicks();
  plat_log("xplorer : fouille %d dans %s : %d resultats, %lld fichiers, %lld dossiers, %lld octets lus, %u ms%s",
           XQ.crit, XQ.root[0] ? XQ.root : "/", XQ.nres, XQ.files, XQ.dirs, XQ.bytes, XQ.t1 - XQ.t0, SDL_AtomicGet(&XQ.cancel) ? " (annulee)" : "");
  SDL_AtomicSet(&XQ.running, 0);
  return 0;
}
static void xq_start(void) {
  if (SDL_AtomicGet(&XQ.running)) { toast(tr("Une fouille est déjà en cours")); return; }
  if (!XQ.mx) XQ.mx = SDL_CreateMutex();
  if (!XQ.res) XQ.res = calloc(XQ_MAX, sizeof *XQ.res);
  if (!XQ.mx || !XQ.res) { toast(tr("Mémoire insuffisante")); return; }
  XQ.nres = 0; XQ.files = XQ.dirs = XQ.bytes = XQ.errors = 0; XQ.sel = XQ.top = 0; XQ.truncated = 0;
  XQ.cur[0] = 0;
  XQ.t0 = SDL_GetTicks(); XQ.t1 = 0;
  SDL_AtomicSet(&XQ.cancel, 0);
  SDL_AtomicSet(&XQ.running, 1);
  SDL_Thread *th = SDL_CreateThread(xq_thread, "fouille", NULL);
  if (th) SDL_DetachThread(th); else { SDL_AtomicSet(&XQ.running, 0); toast(tr("Impossible de lancer la fouille")); return; }
  XQ.open = 2;
  XS.view = XV_FOUILLE;
  plat_log("xplorer : fouille %d « %s » dans %s", XQ.crit, XQ.needle, XQ.root[0] ? XQ.root : "/");
}
/* ouverture : choix du critere pour le dossier donne */
static void xq_open(const char *root) {
  snprintf(XQ.root, sizeof XQ.root, "%s", root);
  XQ.open = 1;
  XQ.crit = XQ.crit >= 0 && XQ.crit < FQ_COUNT ? XQ.crit : 0;
  XS.view = XV_FOUILLE;
}
static const char *xq_crit_label(int i) { return tr(FQ_LABELS[i]); }
static void xq_kb_done(int ok, const char *s) {
  if (!ok || !*s) { XS.view = XV_FOUILLE; XQ.open = 1; return; }
  snprintf(XQ.needle, sizeof XQ.needle, "%s", s);
  XS.view = XV_FOUILLE;
  xq_start();
}
static void xq_goto(const XQRes *r) {             /* □ : ouvrir le dossier qui le contient, dessus */
  char parent[1024];
  snprintf(parent, sizeof parent, "%s", r->path);
  char *sl = strrchr(parent, '/');
  const char *name = sl ? sl + 1 : r->path;
  char nm[256];
  snprintf(nm, sizeof nm, "%s", name);
  if (sl) *sl = 0;
  snprintf(XS.path, sizeof XS.path, "%s", parent);
  int si = xpl_storage_of(XS.path);
  XS.st_sel = si >= 0 ? si : 0;
  XS.focus = 1;
  XS.sel = XS.top = 0;
  xpl_list();
  for (int i = 0; i < XS.nit; i++) if (!strcmp(XS.it[i].name, nm)) XS.sel = i;
  XS.view = XV_LIST;
}
static void xq_input(int in) {
  if (XQ.open == 1) {                            /* choix du critere */
    if (in == IN_UP || in == IN_DOWN) { XQ.crit = (XQ.crit + (in == IN_UP ? -1 : 1) + FQ_COUNT) % FQ_COUNT; sfx(SFX_MOVE); return; }
    if (in == IN_BACK) { XS.view = XV_LIST; XQ.open = XQ.nres ? 2 : 0; sfx(SFX_BACK); return; }
    if (in != IN_OK) return;
    sfx(SFX_OK);
    if (XQ.crit == FQ_NAME || XQ.crit == FQ_TEXT || XQ.crit == FQ_HEX) open_keyboard(XQ.crit == FQ_NAME ? "Nom à chercher" : XQ.crit == FQ_HEX ? "Octets en hexadécimal (ex : 89 50 4E 47)" : "Texte à chercher", XQ.needle, ACT_XFOUILLE);
    else { XQ.needle[0] = 0; xq_start(); }
    return;
  }
  int running = SDL_AtomicGet(&XQ.running), page = 10;
  switch (in) {
  case IN_UP: if (XQ.sel > 0) { XQ.sel--; sfx(SFX_MOVE); } break;
  case IN_DOWN: if (XQ.sel < XQ.nres - 1) { XQ.sel++; sfx(SFX_MOVE); } break;
  case IN_L2: XQ.sel = XQ.sel > page ? XQ.sel - page : 0; break;
  case IN_R2: XQ.sel = XQ.sel + page < XQ.nres ? XQ.sel + page : XQ.nres - 1; if (XQ.sel < 0) XQ.sel = 0; break;
  case IN_BACK:
    if (running) { SDL_AtomicSet(&XQ.cancel, 1); toast(tr("Fouille arrêtée")); }
    else XS.view = XV_LIST;
    sfx(SFX_BACK);
    break;
  case IN_MENU: if (!running) { XQ.open = 1; sfx(SFX_OK); } break;   /* nouvelle fouille */
  case IN_OK: case IN_MOVE:
    if (XQ.sel >= XQ.nres) break;
    {
      XQRes r;
      SDL_LockMutex(XQ.mx);
      r = XQ.res[XQ.sel];
      SDL_UnlockMutex(XQ.mx);
      sfx(SFX_OK);
      if (in == IN_MOVE) { xq_goto(&r); break; }
      XQ.from_file = 1;
      if (r.dir) xa_open_dir(r.path);
      else if (xi_is_image(r.path)) { XQ.from_file = 0; xi_open(r.path, XV_FOUILLE); }
      else if (xau_is_audio(r.path)) { XQ.from_file = 0; xau_open(r.path, XV_FOUILLE); }
      else xpl_open_path(r.path);
    }
    break;
  }
}
static void xq_draw(void) {
  if (XQ.open == 1) {
    char t[300];
    snprintf(t, sizeof t, tr("Fouiller dans « %s »"), XQ.root[0] ? XQ.root : "/");
    draw_list_panel(t, FQ_COUNT, xq_crit_label, XQ.crit);
    return;
  }
  int pw = W - 160, ph = H - 110, px = 80, py = 55;
  glass_panel(px, py, pw, ph);
  int running = SDL_AtomicGet(&XQ.running);
  char title[400];
  if (XQ.needle[0]) snprintf(title, sizeof title, "%s  « %s »", tr(FQ_LABELS[XQ.crit]), XQ.needle);
  else snprintf(title, sizeof title, "%s", tr(FQ_LABELS[XQ.crit]));
  for (char *q = title; *q; q++) if (!strncmp(q, "…", strlen("…"))) { memmove(q, q + strlen("…"), strlen(q + strlen("…")) + 1); break; }
  outline_round(px + 34, py + 30, 22, 22, 11, 3, XW_ACC, 255);
  for (int k = 0; k < 9; k++) xw_rect(px + 52 + k, py + 50 + k, 4, 3, XW_ACC, 255);
  draw_text(S.f30, title, px + 80, py + 22, 0xffffff, 0, pw - 160);
  char where[1100];
  snprintf(where, sizeof where, "%s  %s", tr("dans"), XQ.root[0] ? XQ.root : "/");
  draw_text(S.f22, where, px + 80, py + 64, 0x9d9d9d, 0, pw - 160);
  /* etat */
  char bytes[32], st[400];
  xpl_size_str(XQ.bytes, bytes, sizeof bytes);
  Uint32 el = (running ? SDL_GetTicks() : XQ.t1) - XQ.t0;
  if (running) {
    static const char *const SPIN[4] = { "◐", "◓", "◑", "◒" };
    snprintf(st, sizeof st, tr("%s  Fouille en cours  ·  %lld fichiers, %lld dossiers  ·  %s lus  ·  %u s"), SPIN[(SDL_GetTicks() / 150) % 4],
             XQ.files, XQ.dirs, bytes, el / 1000);
  } else snprintf(st, sizeof st, tr("Terminé en %u s  ·  %d résultats  ·  %lld fichiers et %lld dossiers fouillés  ·  %s lus%s"), el / 1000,
                  XQ.nres, XQ.files, XQ.dirs, bytes, SDL_AtomicGet(&XQ.cancel) ? tr("  ·  arrêtée") : "");
  fill_round(px + 30, py + 104, pw - 60, 56, 8, XW_ACC, running ? 40 : 26);
  fill_round(px + 30, py + 114, 5, 36, 2, XW_ACC, 255);
  draw_text(S.f22, st, px + 54, py + 118, 0xffffff, 0, pw - 110);
  if (running) {
    char cur[700];
    snprintf(cur, sizeof cur, "%s", XQ.cur);
    cur[sizeof cur - 1] = 0;
    draw_text(S.f22, cur, px + 54, py + 166, 0x8a8a8a, 0, pw - 110);
  } else if (XQ.truncated) draw_text(S.f22, tr("Liste pleine : seuls les 20000 premiers résultats sont gardés"), px + 54, py + 166, 0xffb340, 0, pw - 110);
  /* resultats */
  int ly = py + 204, rh = 64, ch = py + ph - 64 - ly, vis = ch / rh;
  fill_round(px + 30, ly - 6, pw - 60, ch + 8, 8, C_WIN, 255);
  static XQRes rows[32];
  if (vis > 32) vis = 32;
  SDL_LockMutex(XQ.mx);                          /* copie des lignes visibles : le verrou n'est garde qu'un instant */
  int n = XQ.nres;
  if (XQ.sel >= n) XQ.sel = n ? n - 1 : 0;
  if (XQ.sel < XQ.top) XQ.top = XQ.sel;
  if (XQ.sel >= XQ.top + vis) XQ.top = XQ.sel - vis + 1;
  for (int i = XQ.top; i < n && i < XQ.top + vis; i++) rows[i - XQ.top] = XQ.res[i];
  SDL_UnlockMutex(XQ.mx);
  if (!n) draw_text(S.f22, tr(running ? "Rien pour l'instant…" : "Aucun résultat"), px + pw / 2, ly + 30, 0x9d9d9d, 1, 0);
  for (int i = XQ.top; i < n && i < XQ.top + vis; i++) {
    const XQRes *r = &rows[i - XQ.top];
    int y = ly + (i - XQ.top) * rh, on = i == XQ.sel;
    if (on) fill_round(px + 38, y, pw - 76, rh - 6, 6, XW_ACC, 52);
    const char *nm = strrchr(r->path, '/') ? strrchr(r->path, '/') + 1 : r->path;
    if (r->dir) xw_folder(px + 54, y + 12, 34);
    else { XItem f; memset(&f, 0, sizeof f); snprintf(f.name, sizeof f.name, "%s", nm); xw_item_icon(&f, px + 54, y + 12, 34); }
    char sz[32] = "";
    if (r->size >= 0) xpl_size_str(r->size, sz, sizeof sz);
    if (XQ.crit == FQ_RECENT && r->mtime) {
      char d[32];
      strftime(d, sizeof d, "%d/%m %H:%M", localtime(&r->mtime));
      size_t l = strlen(sz);
      snprintf(sz + l, sizeof sz - l, "%s%s", l ? "  ·  " : "", d);
    }
    int sw = sz[0] ? draw_text(S.f22, sz, px + pw - 60, y + 4, 0x9d9d9d, 2, 0) : 0;
    draw_text(S.f22, nm[0] ? nm : "/", px + 104, y + 4, 0xffffff, 0, pw - 200 - sw);
    char line[900];
    snprintf(line, sizeof line, "%s%s%s", r->what, r->what[0] ? "    " : "", r->path);
    int ww = r->what[0] ? draw_text(S.f22, r->what, px + 104, y + 32, XW_ACC, 0, (pw - 200) * 3 / 5) : 0;
    draw_text(S.f22, r->path, px + 104 + ww + (ww ? 24 : 0), y + 32, 0x7a7a7a, 0, pw - 200 - ww);
  }
  if (n > vis) {
    char pg[64];
    snprintf(pg, sizeof pg, "%d / %d", XQ.sel + 1, n);
    draw_text(S.f22, pg, px + pw - 40, py + ph - 48, 0x9d9d9d, 2, 0);
  }
  draw_text(S.f22, tr(running ? "▲▼  Choisir      ✕  Analyser      □  Aller au dossier      ○  Arrêter la fouille"
                              : "▲▼  Choisir      ✕  Analyser      □  Aller au dossier      △  Nouvelle fouille      ○  Fermer"),
            px + 40, py + ph - 48, 0x9d9d9d, 0, pw - 300);
}

/* ---- analyse du fichier entier (fil a part) ---- */
#define XB_N 120                                 /* cases de la carte du desordre */
#define XB_HID 48
static struct {
  SDL_atomic_t running, cancel, done;
  char path[1200], full[1200];
  long long size, pos;
  float ent[XB_N];
  char sha[65];
  unsigned long crc;
  long long nstr, zeros;
  int nhid;
  long long hoff[XB_HID];
  const char *hkind[XB_HID];
  char status[300];
  int extract;
  char outdir[700];
  int nout;
} XB;
static int xb_sig(const unsigned char *b, long n, const char **kind) {     /* signature connue a cet endroit */
  static const struct { const char *sig; int len; const char *m; } HS2[] = {
    { "\x7f" "ELF", 4, "Programme ELF" }, { "\x89" "PNG\r\n\x1a\n", 8, "Image PNG" }, { "\xff\xd8\xff\xe0", 4, "Image JPEG" },
    { "\xff\xd8\xff\xe1", 4, "Image JPEG" }, { "PK\3\4", 4, "Archive ZIP" }, { "\x1f\x8b\x08", 3, "Données gzip" },
    { "\0PSF", 4, "Fiche param.sfo" }, { "\x4f\x15\x3d\x1d", 4, "SELF PS4" }, { "\x54\x14\xf5\xee", 4, "SELF PS5" },
    { "\x7f" "CNT", 4, "Paquet PS4" }, { "SQLite format 3", 15, "Base SQLite" }, { "-----BEGIN", 10, "Clé ou certificat (PEM)" },
    { "OggS", 4, "Son Ogg" }, { "7z\xbc\xaf\x27\x1c", 6, "Archive 7-Zip" }, { "Rar!", 4, "Archive RAR" }, { "%PDF", 4, "Document PDF" },
    { "GNF ", 4, "Texture GNF" }, { "DDS ", 4, "Texture DDS" },
  };
  for (size_t k = 0; k < sizeof HS2 / sizeof HS2[0]; k++)
    if (n >= HS2[k].len && b[0] == (unsigned char)HS2[k].sig[0] && !memcmp(b, HS2[k].sig, HS2[k].len)) { *kind = HS2[k].m; return HS2[k].len; }
  return 0;
}
/* longueur d'un morceau cache (fin connue pour PNG et JPEG, sinon jusqu'au suivant ou 64 Mo) */
static long long xb_carve_len(int fd, long long off, const char *kind, long long next) {
  long long lim = next > off ? next - off : XB.size - off;
  if (lim > 64LL * 1024 * 1024) lim = 64LL * 1024 * 1024;
  int png = !strcmp(kind, "Image PNG"), jpg = !strcmp(kind, "Image JPEG");
  if (!png && !jpg) return lim;
  long long p = off;
  while (p < off + lim) {
    if (SDL_AtomicGet(&XB.cancel)) break;
    if (xlseek(fd, p, SEEK_SET) < 0) break;
    long r = xread(fd, xq_buf, XQ_CHUNK);
    if (r <= 0) break;
    for (long i = 0; i + 8 <= r; i++) {
      if (png && !memcmp(xq_buf + i, "IEND", 4)) return p + i + 8 - off;
      if (jpg && xq_buf[i] == 0xff && xq_buf[i + 1] == 0xd9 && p + i > off + 4) return p + i + 2 - off;
    }
    p += r > 8 ? r - 8 : r;
  }
  return lim;
}
static int xb_thread(void *u) {
  (void)u;
  if (!xq_buf) xq_buf = malloc(XQ_CHUNK + 64);
  int fd = xq_buf ? xopen(XB.full) : -1;
  if (fd < 0) { snprintf(XB.status, sizeof XB.status, "%s : %s", tr("Lecture impossible"), strerror(errno)); goto out; }
  XSha s;
  xsha_init(&s);
  long long blk = XB.size / XB_N + 1, cnt[256], inblk = 0;
  int bi = 0;
  memset(cnt, 0, sizeof cnt);
  int inrun = 0;
  long long run = 0;
  unsigned char tail[16];
  int tl = 0;
  XB.pos = 0;
  for (;;) {
    if (SDL_AtomicGet(&XB.cancel)) break;
    long r = xread(fd, xq_buf + tl, XQ_CHUNK);
    if (r <= 0) break;
    if (tl) memcpy(xq_buf, tail, tl);
    xsha_add(&s, xq_buf + tl, (size_t)r);
    XB.crc = crc32(XB.crc, xq_buf + tl, (uInt)r);
    long n = tl + r;
    for (long i = tl; i < n; i++) {                /* desordre par case, chaines, octets nuls */
      unsigned char c = xq_buf[i];
      cnt[c]++; inblk++;
      if (!c) XB.zeros++;
      if (c >= 32 && c < 127) { if (++run == 5) XB.nstr++; } else run = 0;
      if (inblk >= blk && bi < XB_N) {
        double h = 0;
        for (int k = 0; k < 256; k++) if (cnt[k]) { double p = (double)cnt[k] / inblk; h -= p * log(p) / log(2.0); }
        XB.ent[bi++] = (float)h;
        memset(cnt, 0, sizeof cnt); inblk = 0;
      }
    }
    for (long i = 0; i < n - 16 && XB.nhid < XB_HID; i++) {   /* signatures, partout */
      long long at = XB.pos - tl + i;
      if (at == 0) continue;
      const char *k;
      int l = xb_sig(xq_buf + i, n - i, &k);
      if (l) { XB.hoff[XB.nhid] = at; XB.hkind[XB.nhid] = k; XB.nhid++; i += l - 1; }
    }
    tl = n >= 16 ? 16 : (int)n;
    memcpy(tail, xq_buf + n - tl, tl);
    XB.pos += r;
    (void)inrun;
  }
  if (inblk && bi < XB_N) {
    double h = 0;
    for (int k = 0; k < 256; k++) if (cnt[k]) { double p = (double)cnt[k] / inblk; h -= p * log(p) / log(2.0); }
    XB.ent[bi++] = (float)h;
  }
  if (!SDL_AtomicGet(&XB.cancel)) xsha_hex(&s, XB.sha);
  /* extraction : morceaux caches et contenu decode, dans /data/xplorer/extraits/<nom>/ */
  if (XB.extract && !SDL_AtomicGet(&XB.cancel)) {
    const char *base = strrchr(XB.path, '/') ? strrchr(XB.path, '/') + 1 : XB.path;
    char d1[PATH_LEN];
    data_path(d1, sizeof d1, "extraits");
    mkdir(d1, 0777);
    snprintf(XB.outdir, sizeof XB.outdir, "%s/%s", d1, base);
    mkdir(XB.outdir, 0777);
    for (int h = 0; h < XB.nhid && !SDL_AtomicGet(&XB.cancel); h++) {
      long long next = h + 1 < XB.nhid ? XB.hoff[h + 1] : XB.size;
      long long len = xb_carve_len(fd, XB.hoff[h], XB.hkind[h], next);
      const char *ext = strstr(XB.hkind[h], "PNG") ? "png" : strstr(XB.hkind[h], "JPEG") ? "jpg" : strstr(XB.hkind[h], "ZIP") ? "zip"
                      : strstr(XB.hkind[h], "gzip") ? "gz" : strstr(XB.hkind[h], "ELF") ? "elf" : strstr(XB.hkind[h], "sfo") ? "sfo"
                      : strstr(XB.hkind[h], "SELF") ? "self" : strstr(XB.hkind[h], "PEM") ? "pem" : "bin";
      char op[900];
      snprintf(op, sizeof op, "%s/0x%llx.%s", XB.outdir, (unsigned long long)XB.hoff[h], ext);
      int out = open(op, O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (out < 0) continue;
      long long done = 0;
      xlseek(fd, XB.hoff[h], SEEK_SET);
      while (done < len) {
        long want = len - done < XQ_CHUNK ? (long)(len - done) : XQ_CHUNK;
        long r = xread(fd, xq_buf, want);
        if (r <= 0 || write(out, xq_buf, r) != r) break;
        done += r;
      }
      close(out);
      XB.nout++;
    }
    if (XA.declen > 0) {                           /* contenu decode */
      char op[900];
      snprintf(op, sizeof op, "%s/decode.%s", XB.outdir, xa_is_text(XA.dec, XA.declen) ? "txt" : "bin");
      int out = open(op, O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (out >= 0) { if (write(out, XA.dec, XA.declen) == XA.declen) XB.nout++; close(out); }
    }
  }
  xclose(fd);
  if (SDL_AtomicGet(&XB.cancel)) snprintf(XB.status, sizeof XB.status, "%s", tr("Analyse complète arrêtée"));
  else XB.status[0] = 0;
out:
  plat_log("xplorer : analyse complete de %s : %lld octets, %d signatures, %d extraits", XB.path, XB.pos, XB.nhid, XB.nout);
  SDL_AtomicSet(&XB.done, 1);
  SDL_AtomicSet(&XB.running, 0);
  return 0;
}
static void xb_start(int extract) {
  if (SDL_AtomicGet(&XB.running) || XA.isdir || XF.isdev) return;
  memset(XB.ent, 0, sizeof XB.ent);
  XB.nhid = 0; XB.nstr = XB.zeros = 0; XB.sha[0] = 0; XB.crc = crc32(0L, Z_NULL, 0); XB.pos = 0; XB.status[0] = 0; XB.nout = 0; XB.outdir[0] = 0;
  XB.extract = extract;
  snprintf(XB.path, sizeof XB.path, "%s", XF.path);
  xpl_full(XB.full, sizeof XB.full, XF.path);
  struct stat st;
  XB.size = xstat(XB.full, &st) ? 0 : st.st_size;
  SDL_AtomicSet(&XB.cancel, 0);
  SDL_AtomicSet(&XB.done, 0);
  SDL_AtomicSet(&XB.running, 1);
  SDL_Thread *th = SDL_CreateThread(xb_thread, "analyse", NULL);
  if (th) SDL_DetachThread(th); else SDL_AtomicSet(&XB.running, 0);
  XA.tab = XT_MAP;
}
/* resultat ajoute a l'onglet Analyse une fois fini */
static void xb_merge(void) {
  if (!SDL_AtomicGet(&XB.done) || strcmp(XB.path, XF.path)) return;
  SDL_AtomicSet(&XB.done, 0);
  if (XB.status[0]) { toast(XB.status); return; }
  xa_sep("Analyse complète (fichier entier)");
  char s[64];
  xa_size(XB.pos, s, sizeof s);
  xa_add("Lu", "%s", s);
  xa_add("SHA-256", "%s", XB.sha);
  xa_add("CRC32", "%08lx", XB.crc);
  xa_add("Chaînes", "%lld %s", XB.nstr, tr("chaînes lisibles dans tout le fichier"));
  if (XB.pos) xa_add("Octets nuls", "%lld%%", XB.zeros * 100 / XB.pos);
  int hi = 0, lo = 0, nb = 0;
  for (int i = 0; i < XB_N; i++) if (XB.ent[i] > 0 || i == 0) { nb++; if (XB.ent[i] > 7.6f) hi++; else if (XB.ent[i] < 5.0f) lo++; }
  if (nb) xa_add("Carte", tr("%d%% chiffré ou compressé  ·  %d%% lisible ou structuré  (onglet Carte)"), hi * 100 / nb, lo * 100 / nb);
  if (XB.nhid) {
    xa_sep("Tout ce qui est caché dedans");
    for (int h = 0; h < XB.nhid; h++) xa_add("", "%s  ·  %s 0x%llx", tr(XB.hkind[h]), tr("à l'octet"), (unsigned long long)XB.hoff[h]);
  }
  if (XB.nout) {
    xa_sep("Extraits");
    xa_add("Dossier", "%s", XB.outdir);
    xa_add("Fichiers", "%d", XB.nout);
    char m[200];
    snprintf(m, sizeof m, tr("%d éléments extraits dans %s"), XB.nout, "extraits");
    toast(m);
  } else toast(tr("Analyse complète terminée"));
}
static int xa_file_close(void) {
  if (SDL_AtomicGet(&XB.running)) SDL_AtomicSet(&XB.cancel, 1);
  xc_cancel();
  XFOL.on = 0;
  if (SDL_AtomicGet(&xd_running)) SDL_AtomicSet(&xd_cancel, 1);
  int v = XQ.from_file ? XV_FOUILLE : XV_LIST;
  XQ.from_file = 0;
  return v;
}
static int xa_full_ok(void) { return !XF.isdev && !XA.isdir; }
static int xb_busy(void) { return SDL_AtomicGet(&XB.running); }
static int xq_has_results(void) { return XQ.nres > 0 || SDL_AtomicGet(&XQ.running); }
static void xq_resume(void) { XQ.open = 2; XS.view = XV_FOUILLE; }
/* ===== comparaison de deux fichiers (presse-papiers = A, fichier choisi = B) ===== */
#define XC_RUNS 400
static struct {
  SDL_atomic_t running, done, cancel;
  char a[1100], b[1100], ha[65], hb[65];
  long long sa, sb, ndiff, pos, total, more;
  int nruns, err;
  struct { long long off; int len; unsigned char va[8], vb[8]; } run[XC_RUNS];
} XC;
static int xc_thread(void *u) {
  (void)u;
  char fa[1200], fb[1200];
  xpl_full(fa, sizeof fa, XC.a);
  xpl_full(fb, sizeof fb, XC.b);
  int da = xopen(fa), db = xopen(fb);
  unsigned char *ba = malloc(1 << 20), *bb = malloc(1 << 20);
  XSha sa, sb;
  xsha_init(&sa); xsha_init(&sb);
  if (da < 0 || db < 0 || !ba || !bb) XC.err = 1;
  long long off = 0;
  int open_run = 0;
  while (!XC.err && !SDL_AtomicGet(&XC.cancel)) {
    long ra = xread(da, ba, 1 << 20), rb = xread(db, bb, 1 << 20);
    if (ra < 0) ra = 0;
    if (rb < 0) rb = 0;
    if (!ra && !rb) break;
    if (ra) xsha_add(&sa, ba, (size_t)ra);
    if (rb) xsha_add(&sb, bb, (size_t)rb);
    long m = ra < rb ? ra : rb;
    for (long i = 0; i < m; i++) {
      if (ba[i] == bb[i]) { open_run = 0; continue; }
      XC.ndiff++;
      if (open_run && XC.nruns && XC.run[XC.nruns - 1].off + XC.run[XC.nruns - 1].len == off + i) {
        int l = XC.run[XC.nruns - 1].len;
        if (l < 8) { XC.run[XC.nruns - 1].va[l] = ba[i]; XC.run[XC.nruns - 1].vb[l] = bb[i]; }
        XC.run[XC.nruns - 1].len++;
      } else if (XC.nruns < XC_RUNS) {
        XC.run[XC.nruns].off = off + i; XC.run[XC.nruns].len = 1;
        XC.run[XC.nruns].va[0] = ba[i]; XC.run[XC.nruns].vb[0] = bb[i];
        XC.nruns++;
        open_run = 1;
      } else { XC.more++; open_run = 0; }
    }
    off += m > 0 ? m : (ra > rb ? ra : rb);
    XC.pos = off;
    if (ra != rb) {                              /* un fichier est plus court : on finit l'empreinte de l'autre */
      int dl = ra > rb ? da : db;
      unsigned char *bl = ra > rb ? ba : bb;
      XSha *sl = ra > rb ? &sa : &sb;
      for (long r; (r = xread(dl, bl, 1 << 20)) > 0;) xsha_add(sl, bl, (size_t)r);
      break;
    }
  }
  if (da >= 0) xclose(da);
  if (db >= 0) xclose(db);
  free(ba); free(bb);
  if (!XC.err) { xsha_hex(&sa, XC.ha); xsha_hex(&sb, XC.hb); }
  SDL_AtomicSet(&XC.done, 1);
  SDL_AtomicSet(&XC.running, 0);
  return 0;
}
static void xc_cancel(void) { if (SDL_AtomicGet(&XC.running)) SDL_AtomicSet(&XC.cancel, 1); }
static void xc_start(void) {
  if (SDL_AtomicGet(&XC.running)) { toast(tr("Une comparaison est déjà en cours")); return; }
  snprintf(XC.a, sizeof XC.a, "%s", xw_clip);
  snprintf(XC.b, sizeof XC.b, "%s", XS.src);
  char fa[1200], fb[1200];
  struct stat st;
  xpl_full(fa, sizeof fa, XC.a);
  xpl_full(fb, sizeof fb, XC.b);
  XC.sa = xstat(fa, &st) ? -1 : st.st_size;
  XC.sb = xstat(fb, &st) ? -1 : st.st_size;
  XC.total = XC.sa > XC.sb ? XC.sa : XC.sb;
  XC.ndiff = XC.pos = XC.more = 0; XC.nruns = 0; XC.err = 0; XC.ha[0] = XC.hb[0] = 0;
  xa_reset();
  XA.isdir = 1;                                  /* un seul onglet : le resultat */
  XF.len = 0; XF.isdev = 0;
  for (int i = 0; i < 6; i++) XF.info[i][0] = 0;
  snprintf(XF.path, sizeof XF.path, "%s", XC.b);
  snprintf(XA.head, sizeof XA.head, "%s", tr("Comparaison en cours…"));
  SDL_AtomicSet(&XC.cancel, 0);
  SDL_AtomicSet(&XC.done, 0);
  SDL_AtomicSet(&XC.running, 1);
  SDL_Thread *th = SDL_CreateThread(xc_thread, "comparaison", NULL);
  if (th) SDL_DetachThread(th); else { SDL_AtomicSet(&XC.running, 0); SDL_AtomicSet(&XC.done, 1); XC.err = 1; }
  XS.view = XV_FILE;
}
static void xc_merge(void) {
  if (SDL_AtomicGet(&XC.running)) {
    int pc = XC.total > 0 ? (int)(XC.pos * 100 / XC.total) : 0;
    snprintf(XA.head, sizeof XA.head, tr("Comparaison en cours…  %d%%  ·  %lld octets différents"), pc, XC.ndiff);
    return;
  }
  if (!SDL_AtomicGet(&XC.done)) return;
  SDL_AtomicSet(&XC.done, 0);
  XA.n = 0;
  char s1[64], s2[64];
  xa_size(XC.sa, s1, sizeof s1);
  xa_size(XC.sb, s2, sizeof s2);
  xa_sep("Comparaison");
  xa_add("A (presse-papiers)", "%s  ·  %s", XC.a, s1);
  xa_add("B", "%s  ·  %s", XC.b, s2);
  if (XC.err) { snprintf(XA.head, sizeof XA.head, "%s", tr("Comparaison impossible : un des fichiers ne se lit pas")); return; }
  xa_add("SHA-256 de A", "%s", XC.ha);
  xa_add("SHA-256 de B", "%s", XC.hb);
  if (!XC.ndiff && XC.sa == XC.sb) snprintf(XA.head, sizeof XA.head, "%s", tr("Fichiers identiques, octet pour octet"));
  else {
    snprintf(XA.head, sizeof XA.head, tr("%lld octets différents en %d zones%s  ·  première différence à 0x%llx"), XC.ndiff, XC.nruns + (int)XC.more,
             XC.sa != XC.sb ? tr(", tailles différentes") : "", XC.nruns ? XC.run[0].off : (XC.sa < XC.sb ? XC.sa : XC.sb));
    xa_sep("Différences (A → B)");
    for (int i = 0; i < XC.nruns; i++) {
      char va[40] = "", vb[40] = "";
      int sh = XC.run[i].len < 8 ? XC.run[i].len : 8;
      for (int k = 0; k < sh; k++) {
        snprintf(va + strlen(va), sizeof va - strlen(va), "%02x ", XC.run[i].va[k]);
        snprintf(vb + strlen(vb), sizeof vb - strlen(vb), "%02x ", XC.run[i].vb[k]);
      }
      char k2[56];
      snprintf(k2, sizeof k2, "0x%08llx", XC.run[i].off);
      xa_add(k2, "%d %s  ·  A : %s%s →  B : %s%s", XC.run[i].len, tr("octets"), va, XC.run[i].len > 8 ? "… " : "", vb, XC.run[i].len > 8 ? "…" : "");
    }
    if (XC.more) xa_add("", tr("… et %lld autres zones"), XC.more);
    if (XC.sa != XC.sb) xa_add("Fin", tr("le plus long a %lld octets de plus"), XC.sa > XC.sb ? XC.sa - XC.sb : XC.sb - XC.sa);
  }
  plat_log("xplorer : comparaison %s / %s : %lld octets differents", XC.a, XC.b, XC.ndiff);
}
/* ===== infos systeme : firmware, version, montages, processus (lus par le bootstrap) ===== */
static void xs_open_sys(void) {
  xa_reset();
  XA.isdir = 1;
  XF.len = 0; XF.isdev = 0;
  for (int i = 0; i < 6; i++) XF.info[i][0] = 0;
  snprintf(XF.path, sizeof XF.path, "%s", tr("Système"));
  char *txt;
  size_t len;
  char fw[32] = "?";
  int nmnt = 0, nps = 0;
  xa_sep("Console");
  if (!dx_net_query("?sys", &txt, &len)) {
    for (char *l = strtok(txt, "\n"); l; l = strtok(NULL, "\n")) {
      char *t = strchr(l, '\t');
      if (!t) continue;
      *t++ = 0;
      if (!strcmp(l, "firmware")) { snprintf(fw, sizeof fw, "%s", t); xa_add("Firmware", "%s", t); }
      else if (!strcmp(l, "version")) xa_add("Version du système", "%s", t);
      else if (!strcmp(l, "demarre")) {
        time_t bt = (time_t)strtoll(t, NULL, 10);
        if (bt > 0) {
          char d[40];
          strftime(d, sizeof d, "%d/%m/%Y %H:%M", localtime(&bt));
          long up = (long)(time(NULL) - bt);
          xa_add("Allumée", tr("le %s  ·  depuis %ld h %02ld min"), d, up / 3600, up / 60 % 60);
        }
      }
    }
    free(txt);
  } else xa_add("", "%s", tr("bootstrap injoignable"));
  {
    char ip[64]; long long mb; int tc;
    plat_sysinfo(ip, sizeof ip, &mb, &tc);
    if (ip[0]) xa_add("Adresse IP", "%s", ip);
  }
  if (!dx_net_query("?mnt", &txt, &len)) {
    int start = XA.n;
    xa_sep("Points de montage");
    for (char *l = strtok(txt, "\n"); l; l = strtok(NULL, "\n")) {
      char *f[6] = { 0 };
      int k = 0;
      for (char *q = l; k < 6 && q; k++) { f[k] = q; q = strchr(q, '\t'); if (q) *q++ = 0; }
      if (k < 6) continue;
      char t1[32], t2[32];
      xpl_size_str(strtoll(f[3], NULL, 10), t1, sizeof t1);
      xpl_size_str(strtoll(f[4], NULL, 10), t2, sizeof t2);
      char key[56];
      snprintf(key, sizeof key, "%s", f[1]);
      xa_add("", "%s  ·  %s  ·  %s  ·  %s / %s %s  ·  %s", key, f[2], f[0], t2, t1, tr("libres"), tr(f[5]));
      nmnt++;
    }
    free(txt);
    (void)start;
  }
  if (!dx_net_query("?ps", &txt, &len)) {
    xa_sep("Processus");
    for (char *l = strtok(txt, "\n"); l; l = strtok(NULL, "\n")) {
      char *t = strchr(l, '\t');
      if (!t) continue;
      *t++ = 0;
      xa_add("", "%6s   %s", l, t);
      nps++;
    }
    free(txt);
  }
  snprintf(XA.head, sizeof XA.head, tr("PS5  ·  firmware %s  ·  %d points de montage  ·  %d processus"), fw, nmnt, nps);
  plat_log("xplorer : infos systeme (firmware %s, %d montages, %d processus)", fw, nmnt, nps);
  XS.view = XV_FILE;
}
/* ===== peripheriques USB branches (smartphone, PS Portal, manette, cle...) : lus par le bootstrap ===== */
static const char *xs_usb_kind(unsigned vid, const char *prod, const char *cls, const char *drv, unsigned dcls, unsigned nports, unsigned addr) {
  char p[160];
  size_t k = 0;
  for (; prod[k] && k < sizeof p - 1; k++) p[k] = (char)tolower((unsigned char)prod[k]);
  p[k] = 0;
  int has[256] = { 0 };                          /* classes presentes (appareil + interfaces) */
  has[dcls & 255] = 1;
  for (const char *c = cls; *c;) { has[atoi(c) & 255] = 1; c = strchr(c, ','); if (!c) break; c++; }
  if (dcls == 9 || has[9]) return addr <= 1 ? "Contrôleur USB de la console (interne)" : "Concentrateur USB (hub)";
  if (vid == 0x054c) {                           /* Sony */
    if (strstr(p, "portal")) return "PlayStation Portal";
    if (strstr(p, "dualsense") || strstr(p, "wireless controller") || strstr(p, "controller")) return "Manette PlayStation";
    if (strstr(p, "camera")) return "Caméra PlayStation";
    if (strstr(p, "headset") || strstr(p, "pulse")) return "Casque PlayStation";
  }
  if (vid == 0x05ac && (strstr(p, "iphone") || strstr(p, "ipad") || strstr(p, "ipod"))) return "Smartphone ou tablette Apple";
  if (has[224] && !has[6] && !has[8]) return "Module sans fil interne (Wi-Fi, Bluetooth)";
  /* fabricants de telephones (pas de puces : MediaTek ou Qualcomm equipent aussi la console) */
  static const unsigned PHONES[] = { 0x04e8, 0x18d1, 0x2717, 0x12d1, 0x2a70, 0x22b8, 0x1004, 0x0fce, 0x0bb4, 0x2d95, 0x19d2, 0x1949, 0x2ae5 };
  int phone_vendor = 0;
  for (size_t i = 0; i < sizeof PHONES / sizeof *PHONES; i++) if (vid == PHONES[i]) phone_vendor = 1;
  if (has[6] || strstr(p, "mtp") || strstr(p, "android") || strstr(p, "phone") || (phone_vendor && !has[8])) return "Smartphone ou tablette";
  if (has[8] || strstr(drv, "umass")) return "Stockage (clé, disque)";
  if (strstr(drv, "ukbd")) return "Clavier";
  if (strstr(drv, "ums")) return "Souris";
  if (has[3]) return "Manette, clavier ou souris (HID)";
  if (has[1]) return "Audio (casque, micro, carte son)";
  if (has[14]) return "Caméra / vidéo";
  if (has[224]) return "Radio (Bluetooth, sans fil)";
  if (has[2] || has[10]) return "Réseau ou modem";
  if (has[7]) return "Imprimante";
  if (has[255]) return "Appareil propriétaire du fabricant";
  return "Périphérique USB";
}
static void xs_open_usb(void) {
  xa_reset();
  XA.isdir = 1;
  XF.len = 0; XF.isdev = 0;
  for (int i = 0; i < 6; i++) XF.info[i][0] = 0;
  snprintf(XF.path, sizeof XF.path, "%s", tr("Périphériques USB"));
  char *txt;
  size_t len;
  int n = 0, ext = 0;
  static const char *const SPEED[] = { "variable", "1,5 Mbit/s (USB 1)", "12 Mbit/s (USB 1)", "480 Mbit/s (USB 2)", "5 Gbit/s (USB 3)", "10 Gbit/s (USB 3)" };
  if (dx_net_query("?usb", &txt, &len)) {
    xa_sep("Périphériques USB");
    xa_add("", "%s", tr("bootstrap injoignable"));
  } else {
    for (char *l = strtok(txt, "\n"); l; l = strtok(NULL, "\n")) {
      char *f[14] = { 0 };
      int k = 0;
      for (char *q = l; k < 14 && q; k++) { f[k] = q; q = strchr(q, '\t'); if (q) *q++ = 0; }
      if (k < 14) continue;
      unsigned vid = (unsigned)strtoul(f[3], NULL, 16), pid = (unsigned)strtoul(f[4], NULL, 16);
      unsigned dcls = (unsigned)atoi(f[7]), speed = (unsigned)atoi(f[10]), power = (unsigned)atoi(f[11]), nports = (unsigned)atoi(f[12]);
      unsigned addr = (unsigned)atoi(f[2]);
      const char *kind = xs_usb_kind(vid, f[6], f[9], f[13], dcls, nports, addr);
      int internal = strstr(kind, "interne") != NULL;
      char title[300];
      snprintf(title, sizeof title, "%s%s%s", f[6][0] ? f[6] : tr(kind), f[6][0] && f[5][0] ? "  ·  " : "", f[6][0] ? f[5] : "");
      xa_sep(title);
      xa_add("Type", "%s", tr(kind));
      if (f[5][0]) xa_add("Fabricant", "%s", f[5]);
      xa_add("Identifiants", "%04x:%04x  ·  %s %s, %s %s", vid, pid, tr("bus"), f[1], tr("adresse"), f[2]);
      xa_add("Vitesse", "%s", speed < sizeof SPEED / sizeof *SPEED ? tr(SPEED[speed]) : "?");
      if (power) xa_add("Alimentation", "%u mA", power);
      else xa_add("Alimentation", "%s", tr("sa propre alimentation"));
      if (nports) xa_add("Ports", "%u", nports);
      xa_add("Pilote", "%s", f[13][0] ? f[13] : tr("aucun (la console ne l'utilise pas)"));
      xa_add("Nœud", "/dev/%s", f[0]);
      plat_log("xplorer : usb %s %04x:%04x « %s » « %s » classes %u/%s pilote %s -> %s", f[0], vid, pid, f[5], f[6], dcls, f[9], f[13][0] ? f[13] : "-", kind);
      n++;
      ext += !internal;
    }
    free(txt);
    if (!n) { xa_sep("Périphériques USB"); xa_add("", "%s", tr("Aucun périphérique USB")); }
  }
  snprintf(XA.head, sizeof XA.head, tr("%d périphériques USB  ·  %d branchés sur les ports (les autres sont internes)"), n, ext);
  plat_log("xplorer : peripheriques USB (%d, dont %d branches)", n, ext);
  XS.view = XV_FILE;
}
static void xb_draw_map(int x, int y, int w, int h) {
  if (!XB.pos && !SDL_AtomicGet(&XB.running)) {
    draw_text(S.f22, tr("△ lance l'analyse du fichier entier : elle trace ici la carte de son contenu"), x + 10, y + 10, 0x9d9d9d, 0, w - 20);
    return;
  }
  int bh = h - 150;
  for (int i = 0; i < XB_N; i++) {
    float e = XB.ent[i];
    if (e <= 0) continue;
    int hh = (int)(bh * e / 8.0f), x0 = x + i * w / XB_N, x1 = x + (i + 1) * w / XB_N;
    uint32_t c = e > 7.6f ? 0xd94b6a : e > 6.0f ? 0xe0a030 : e > 4.0f ? 0x4cc2ff : 0x3fbf6f;
    xw_rect(x0, y + bh - hh, x1 - x0 - 1, hh, c, 255);
  }
  for (int h2 = 0; h2 < XB.nhid; h2++) {             /* reperes des contenus caches */
    int mx = XB.size ? x + (int)((double)XB.hoff[h2] / XB.size * w) : x;
    xw_rect(mx, y, 2, bh, 0xffffff, 160);
  }
  xw_rect(x, y + bh, w, 1, 0xffffff, 60);
  static const struct { uint32_t c; const char *t; } L[4] = { { 0x3fbf6f, "répétitif / vide" }, { 0x4cc2ff, "texte, tables" },
                                                              { 0xe0a030, "code, images, sons" }, { 0xd94b6a, "chiffré ou compressé" } };
  int lx = x;
  for (int i = 0; i < 4; i++) {
    fill_round(lx, y + bh + 22, 18, 18, 4, L[i].c, 255);
    lx += 28 + draw_text(S.f22, tr(L[i].t), lx + 28, y + bh + 18, 0xc8c8c8, 0, 0) + 30;
  }
  char st[300];
  if (SDL_AtomicGet(&XB.running)) {
    int pc = XB.size ? (int)(XB.pos * 100 / XB.size) : 0;
    snprintf(st, sizeof st, tr("Lecture du fichier entier… %d%%  ·  %d contenus cachés trouvés  ·  ○ arrête"), pc, XB.nhid);
  } else snprintf(st, sizeof st, tr("Début à gauche, fin à droite  ·  traits blancs : contenus cachés (%d)"), XB.nhid);
  draw_text(S.f22, st, x, y + bh + 56, 0xffffff, 0, w);
}

#include "ximg.c"
#include "xtext.c"

#include "xaudio.c"
#include "xstream.c"

/* capture d'ecran : deposer le fichier cache/capture ; l'image suivante est enregistree en PNG
   1920x1080 dans captures/ecran-<heure>.png (verification une fois par seconde seulement) */
static int xshot_now;                           /* demande du scenario d'essai (CAPTURE) */
static void xshot_check(void) {
  static Uint32 t;
  if (!xshot_now) {
    if (SDL_GetTicks() - t < 1000) return;
    t = SDL_GetTicks();
    char trig[PATH_LEN];
    data_path(trig, sizeof trig, "cache/capture");
    struct stat st;
    if (stat(trig, &st)) return;
    remove(trig);
  }
  xshot_now = 0;
  int ow = 0, oh = 0;
  SDL_GetRendererOutputSize(S.r, &ow, &oh);
  if (ow <= 0 || oh <= 0) return;
  unsigned char *px = malloc((size_t)ow * oh * 3);
  if (!px) return;
  if (SDL_RenderReadPixels(S.r, NULL, SDL_PIXELFORMAT_RGB24, px, ow * 3)) { free(px); return; }
  int dw = ow > 1920 ? 1920 : ow, dh = (int)((long long)dw * oh / ow);
  SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, dw, dh, 24, SDL_PIXELFORMAT_RGB24);
  if (sf) {
    unsigned char *d = sf->pixels;
    for (int y = 0; y < dh; y++) {                /* moyenne de blocs */
      int y0 = y * oh / dh, y1 = (y + 1) * oh / dh;
      if (y1 <= y0) y1 = y0 + 1;
      for (int x = 0; x < dw; x++) {
        int x0 = x * ow / dw, x1 = (x + 1) * ow / dw;
        if (x1 <= x0) x1 = x0 + 1;
        unsigned r = 0, g = 0, b = 0, n = 0;
        for (int sy = y0; sy < y1; sy++)
          for (int sx = x0; sx < x1; sx++) { const unsigned char *p = px + ((size_t)sy * ow + sx) * 3; r += p[0]; g += p[1]; b += p[2]; n++; }
        unsigned char *o = d + (size_t)y * sf->pitch + (size_t)x * 3;
        o[0] = (unsigned char)(r / n); o[1] = (unsigned char)(g / n); o[2] = (unsigned char)(b / n);
      }
    }
    char dir[PATH_LEN], out[PATH_LEN], name[64];
    data_path(dir, sizeof dir, "captures");
    mkdir(dir, 0777);
    snprintf(name, sizeof name, "captures/ecran-%ld.png", (long)time(NULL));
    data_path(out, sizeof out, name);
    int rc = IMG_SavePNG(sf, out);
    plat_log("capture d'ecran : %s (%s)", out, rc ? SDL_GetError() : "ok");
    SDL_FreeSurface(sf);
  }
  free(px);
}

/* retour apres une operation ou une confirmation refusee (ok : 1 fini, 0 erreur, -1 non lancee) */
static void xw_back_to(int back, int ok, const char *op) {
  XS.view = back;
  if (ok == -1) XJQ.active = XJQ.shown = 0;       /* confirmation refusee : la file est abandonnee */
  if (back == XV_FILE && op && !strcmp(op, "patch")) {   /* le fichier relu tel qu'il est sur le disque */
    char p[1100];
    snprintf(p, sizeof p, "%s", XF.path);
    xpl_open_path(p);
    XA.tab = XT_HEX;
    if (ok != 1) toast(tr("Modifications annulées"));
  } else if (back == XV_EDIT) {
    XE.dirty = ok == 1 ? 0 : 1;
    XE.back = 0;
  }
}

static void draw_xplorer(void) {
  WHERE("dessin : xplorer");
  xpl_init();
  xpl_du_tick();
  draw_xpl_win();                                /* fenetre facon Explorateur de Windows */
  /* fenetres */
  if (XS.view == XV_ACTIONS) {
    char t[300];
    snprintf(t, sizeof t, "%s", !XS.focus ? (XS.fav_on && XS.fav_sel < XFAV.n ? xfav_name(XS.fav_sel) : tr("Lecteur de disques"))
                                : XS.nit && strrchr(XS.src, '/') ? strrchr(XS.src, '/') + 1 : tr("Ce dossier"));
    if (XS.focus && xm_count()) snprintf(t, sizeof t, tr("%d éléments sélectionnés"), xm_count());
    draw_list_panel(t, xw_nacts, xw_act_label, XS.act_sel);
  } else if (XS.view == XV_DEST) {
    draw_list_panel(tr(xw_move ? "Déplacer vers…" : "Copier vers…"), XS.ndest, xw_dest_label, XS.dest_sel);
  } else if (XS.view == XV_CONFIRM) {
    char t[1600], w[400];
    const char *op = XS.conf_op, *nm = strrchr(XS.src, '/') ? strrchr(XS.src, '/') + 1 : XS.src;
    char many[64];
    if (XJQ.active && XJQ.n > 1) { snprintf(many, sizeof many, tr("%d éléments"), XJQ.n); nm = many; }
    if (!strcmp(op, "delete")) snprintf(t, sizeof t, tr("Supprimer « %s » ?"), nm);
    else if (!strcmp(op, "move")) snprintf(t, sizeof t, tr("Déplacer « %s » vers %s ?"), nm, XS.dst_dir[0] ? XS.dst_dir : "/");
    else if (!strcmp(op, "copy")) snprintf(t, sizeof t, tr("Copier « %s » vers %s ?"), nm, XS.dst_dir[0] ? XS.dst_dir : "/");
    else if (!strcmp(op, "rename")) snprintf(t, sizeof t, tr("Renommer « %s » ?"), nm);
    else if (!strcmp(op, "chmod")) snprintf(t, sizeof t, tr("Changer les droits de « %s » (%s) ?"), nm, XS.dst_dir);
    else if (!strcmp(op, "mount")) snprintf(t, sizeof t, tr("Remonter %s en écriture ?"), XS.src[0] ? XS.src : "/");
    else if (!strcmp(op, "write")) snprintf(t, sizeof t, tr("Enregistrer « %s » ?"), nm);
    else if (!strcmp(op, "patch")) snprintf(t, sizeof t, tr("Écrire les octets modifiés dans « %s » ?"), nm);
    else if (!strcmp(op, "extract")) snprintf(t, sizeof t, tr("Extraire « %s » dans %s ?"), nm, XS.dst_dir);
    else if (!strcmp(op, "mkdir")) snprintf(t, sizeof t, tr("Créer le dossier « %s » ?"), xw_newname);
    else snprintf(t, sizeof t, "%s ?", nm);
    w[0] = 0;
    if (XS.conf_level == 2)
      snprintf(w, sizeof w, "⚠  %s  ·  %s", tr(XS.conf_why), tr(XS.conf_step ? "Dernière confirmation" : "À ne faire que si tu sais exactement ce que tu fais"));
    else if (XS.conf_level == 1) snprintf(w, sizeof w, "⚠  %s", tr(XS.conf_why));
    g_warn = w; g_warn_col = XS.conf_level == 2 ? 0xff4d6a : 0xffb340;
    draw_list_panel(t, 2, xpl_conf_label, XS.conf_sel);
    g_warn = NULL;
  } else if (XS.view == XV_PROGRESS) draw_xpl_progress();
  else if (XS.view == XV_FILE) draw_xpl_file();
  else if (XS.view == XV_FOUILLE) xq_draw();
  else if (XS.view == XV_IMAGE) xi_draw();
  else if (XS.view == XV_EDIT) xe_draw();
  else if (XS.view == XV_AUDIO) xau_draw();
}

static void handle_inner(int in);

/* Chaque appui : sortie de l'intro / de l'economiseur, puis son selon ce qui a change */
static void handle(int in) {
  S.last_input = SDL_GetTicks();
  if (!S.boot_done) { S.boot_done = 1; return; }
  int mode = S.mode;
  handle_inner(in);
  if (S.mode != mode) sfx(in == IN_BACK ? SFX_BACK : SFX_OK);
}

static void handle_inner(int in) {
  if (S.mode == MODE_KEYBOARD) {                 /* clavier a l'ecran */
    switch (in) {
    case IN_UP: move_cursor(0, -1); sfx(SFX_MOVE); break;
    case IN_DOWN: move_cursor(0, 1); sfx(SFX_MOVE); break;
    case IN_LEFT: move_cursor(-1, 0); sfx(SFX_MOVE); break;
    case IN_RIGHT: move_cursor(1, 0); sfx(SFX_MOVE); break;
    case IN_BACK: keyboard_done(0); break;
    case IN_MOVE: kb_backspace(); break;
    case IN_MENU: kb_type(" "); break;
    case IN_START: keyboard_done(1); break;
    case IN_OK:
      if (S.kb_row == KB_SPECIAL_ROW) {
        if (S.kb_col == 0) S.kb_shift = !S.kb_shift;
        else if (S.kb_col == 1) kb_type(" ");
        else if (S.kb_col == 2) kb_backspace();
        else keyboard_done(1);
      } else {
        char ch[8];
        utf8_at(KB_ROWS[S.kb_shift][S.kb_row], S.kb_col, ch);
        kb_type(ch);
        if (S.kb_shift && strlen(S.kb_buf) == strlen(ch)) S.kb_shift = 0;
      }
      sfx(SFX_OK);
      break;
    }
    return;
  }
  if (S.mode == MODE_CONTEXT) {                  /* menu OPTIONS */
    if (in == IN_UP || in == IN_DOWN) { move_cursor(0, in == IN_UP ? -1 : 1); sfx(SFX_MOVE); }
    else if (in == IN_OK) {
      int a = S.choices[S.csel].action;
      S.ctx_warn[0] = 0;
      if (a == 1) { S.mode = MODE_BROWSE; xs_open_sys(); }
      else if (a == 4) { S.mode = MODE_BROWSE; xs_open_usb(); }
      else if (a == 5) {                         /* diffuser l'ecran sur le reseau (casque, telephone, PC) */
        S.mode = MODE_BROWSE;
        if (xstream_toggle()) { char m[128]; snprintf(m, sizeof m, "%s  %s", tr("Diffusion active — ouvre dans le navigateur :"), xstream_url()); toast(m); }
        else toast(tr("Diffusion de l'écran coupée"));
        sfx(SFX_OK);
      }
      else if (a == 3) { S.mode = MODE_BROWSE; xw_theme_set(!g_mac); sfx(SFX_OK); }
      else if (a == 2) {                         /* desinstaller : confirmation, « Non » par defaut */
        S.nchoices = 0; S.csel = 0;
        snprintf(S.ctx_title, sizeof S.ctx_title, "%s", tr("Désinstaller XPLORER + ?"));
        snprintf(S.ctx_warn, sizeof S.ctx_warn, "⚠  %s", tr("La tuile est retirée ; tes sauvegardes, captures et extraits sont gardés"));
        add_choice(tr("Non, garder XPLORER +"), 10);
        add_choice(tr("Oui, désinstaller et redémarrer la console"), 11);
        add_choice(tr("Oui, désinstaller sans redémarrer"), 12);
        sfx(SFX_OK);
      } else if (a == 10) { S.mode = MODE_BROWSE; sfx(SFX_BACK); }
      else if (a == 11 || a == 12) {
        S.mode = MODE_BROWSE;
        XS.src[0] = 0; xw_newname[0] = 0;
        snprintf(XS.dst_dir, sizeof XS.dst_dir, "%s", a == 11 ? "reboot" : "");
        plat_log("xplorer : desinstallation confirmee (%s)", a == 11 ? "avec redemarrage" : "sans redemarrage");
        XS.prog_back = XV_LIST;
        xpl_job_now("uninstall");                /* le bootstrap ferme la tuile puis desinstalle */
      } else S.running = 0;
    } else if (in == IN_BACK || in == IN_START || in == IN_MENU) { S.mode = MODE_BROWSE; S.ctx_warn[0] = 0; }
    return;
  }
  if (in == IN_START) {
    S.nchoices = 0; S.csel = 0;
    S.ctx_warn[0] = 0;
    snprintf(S.ctx_title, sizeof S.ctx_title, "%s", tr("XPLORER +"));
    add_choice(tr("Infos système : firmware, montages, processus"), 1);
    add_choice(tr("Périphériques USB branchés (smartphone, PS Portal…)"), 4);
    add_choice(tr(xstream_is_on() ? "Diffuser l'écran (casque, téléphone)  ·  couper" : "Diffuser l'écran sur le réseau (casque, téléphone)"), 5);
    add_choice(tr(g_mac ? "Thème : Mac  ·  passer au thème Windows" : "Thème : Windows  ·  passer au thème Mac"), 3);
    add_choice(tr("Quitter vers l'accueil PS5"), 0);
    add_choice(tr("Désinstaller XPLORER +…"), 2);
    S.mode = MODE_CONTEXT;
    return;
  }
  xpl_input(in);
}

static int key_to_input(SDL_Keycode k) {
  switch (k) {
  case SDLK_UP: return IN_UP;
  case SDLK_DOWN: return IN_DOWN;
  case SDLK_LEFT: return IN_LEFT;
  case SDLK_RIGHT: return IN_RIGHT;
  case SDLK_RETURN: case SDLK_KP_ENTER: return IN_OK;
  case SDLK_ESCAPE: case SDLK_BACKSPACE: return IN_BACK;
  case SDLK_TAB: return IN_MENU;
  case SDLK_SPACE: return IN_MOVE;
  case SDLK_PAGEUP: return IN_L1;
  case SDLK_PAGEDOWN: return IN_R1;
  case SDLK_v: case SDLK_F2: return IN_VIEW;
  case SDLK_HOME: return IN_L2;
  case SDLK_END: return IN_R2;
  case SDLK_f: case SDLK_F3: return IN_SEARCH;
  }
  return -1;
}

static int button_to_input(int b) {
  switch (b) {
  case SDL_CONTROLLER_BUTTON_DPAD_UP: return IN_UP;
  case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return IN_DOWN;
  case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return IN_LEFT;
  case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return IN_RIGHT;
  case SDL_CONTROLLER_BUTTON_A: return IN_OK;
  case SDL_CONTROLLER_BUTTON_B: return IN_BACK;
  case SDL_CONTROLLER_BUTTON_Y: return IN_MENU;
  case SDL_CONTROLLER_BUTTON_X: return IN_MOVE;
  case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return IN_L1;
  case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return IN_R1;
  case SDL_CONTROLLER_BUTTON_START: return IN_START;
  case SDL_CONTROLLER_BUTTON_LEFTSTICK: case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return IN_SEARCH;
  case SDL_CONTROLLER_BUTTON_TOUCHPAD: case SDL_CONTROLLER_BUTTON_BACK: return IN_VIEW;
  }
  return -1;
}

static struct { int input; Uint32 next; } held = { -1, 0 };

static void poll(void) {
  SDL_Event ev;
  while (SDL_PollEvent(&ev)) {
    switch (ev.type) {
    case SDL_QUIT: S.running = 0; break;
    case SDL_TEXTINPUT: if (S.mode == MODE_KEYBOARD) kb_type(ev.text.text); break;
    case SDL_KEYDOWN: {
      SDL_Keycode k = ev.key.keysym.sym;
      if (S.mode == MODE_KEYBOARD) {
        if (k == SDLK_BACKSPACE) kb_backspace();
        else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) keyboard_done(1);
        else if (k == SDLK_ESCAPE) keyboard_done(0);
        else if (k == SDLK_UP || k == SDLK_DOWN || k == SDLK_LEFT || k == SDLK_RIGHT) handle(key_to_input(k));
        break;
      }
      int in = key_to_input(k);
      if (in >= 0) handle(in);
      break;
    }
    case SDL_CONTROLLERDEVICEADDED: {
      SDL_GameController *c = SDL_GameControllerOpen(ev.cdevice.which);
      for (int i = 0; i < 4 && c; i++) if (!S.pads[i] || S.pads[i] == c) { S.pads[i] = c; break; }
      break;
    }
    case SDL_CONTROLLERBUTTONDOWN: {
      int in = button_to_input(ev.cbutton.button);
      if (in >= 0) {
        handle(in);
        if (in <= IN_RIGHT) { held.input = in; held.next = SDL_GetTicks() + 380; }
      }
      break;
    }
    case SDL_CONTROLLERBUTTONUP:
      if (button_to_input(ev.cbutton.button) == held.input) held.input = -1;
      break;
    case SDL_CONTROLLERAXISMOTION: {
      /* une direction par axe : un axe au repos n'annule pas le mouvement de l'autre
         (certaines versions de SDL envoient les deux axes en continu) */
      static int axis_dir[2] = { -1, -1 };
      int v = ev.caxis.value, dir = -1;
      if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX || ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
        int ax = ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY;
        int lo = axis_dir[ax] >= 0 ? 12000 : 16000;   /* hysteresis : pas de clignotement au seuil */
        dir = !ax ? (v < -lo ? IN_LEFT : v > lo ? IN_RIGHT : -1) : (v < -lo ? IN_UP : v > lo ? IN_DOWN : -1);
        if (dir == axis_dir[ax]) break;               /* rien de nouveau sur cet axe */
        if (axis_dir[ax] >= 0 && held.input == axis_dir[ax]) held.input = -1;   /* axe relache ou inverse */
        axis_dir[ax] = dir;
        if (dir >= 0) { handle(dir); held.input = dir; held.next = SDL_GetTicks() + 380; }
        break;
      }
      else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
        static int down[2];                      /* L2 / R2 : gachettes, un appui = un saut */
        int k = ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
        if (v > 20000 && !down[k]) { down[k] = 1; handle(k ? IN_R2 : IN_L2); }
        else if (v < 8000) down[k] = 0;
        break;
      }
      break;
    }
    }
  }
  if (held.input >= 0 && SDL_GetTicks() >= held.next) {
    handle(held.input);
    held.next = SDL_GetTicks() + 90;
  }
}

/* ------------------------------------------------------------------ */
/* Affichage : ouvert au demarrage, rouvert au retour du premier plan  */
/* ------------------------------------------------------------------ */
static int video_open(void) {
  /* application native : dessin par la carte graphique (OpenGL) */
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
  /* moteur impose : SDL coupe alors le regroupement des dessins ; on le remet (chaque
     envoi au GPU coute cher sur PS5, le regroupement en fait beaucoup moins) */
  SDL_SetHint(SDL_HINT_RENDER_BATCHING, "1");
  /* fenetre a la taille de l'ecran (4K) ; le dessin reste en 1920x1080, agrandi par le GPU */
  SDL_DisplayMode dm;
  int ww = W, wh = H;
  if (!SDL_GetDesktopDisplayMode(0, &dm) && dm.w >= W) { ww = dm.w; wh = dm.h; }
  S.win = SDL_CreateWindow("XPLORER +", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, ww, wh, SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN);
  if (!S.win) { plat_log("SDL_CreateWindow : %s", SDL_GetError()); return 1; }
  static int first = 1;
  if (first) { plat_after_window(); first = 0; }
  S.r = SDL_CreateRenderer(S.win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_TARGETTEXTURE);
  if (!S.r) S.r = SDL_CreateRenderer(S.win, -1, SDL_RENDERER_SOFTWARE | SDL_RENDERER_TARGETTEXTURE);
  if (!S.r) S.r = SDL_CreateRenderer(S.win, -1, SDL_RENDERER_SOFTWARE);
  if (!S.r) { plat_log("SDL_CreateRenderer : %s", SDL_GetError()); return 1; }
  {
    SDL_RendererInfo info;
    SDL_GetRendererInfo(S.r, &info);
    plat_log("rendu : %s (flags %x)", info.name, info.flags);
    S.lite = (info.flags & SDL_RENDERER_SOFTWARE) != 0;
    if (S.lite) plat_log("mode leger active (dessin sans carte graphique)");
    int ow = W, oh = H;
    SDL_GetRendererOutputSize(S.r, &ow, &oh);
    hidpi = !S.lite && ow >= W * 3 / 2;
    plat_log("ecran : %dx%d%s", ow, oh, hidpi ? " (textes en double resolution)" : "");
  }
  SDL_RenderSetLogicalSize(S.r, W, H);
  SDL_SetRenderDrawBlendMode(S.r, SDL_BLENDMODE_BLEND);
  S.glow = make_glow();
  S.shade_left = make_shade(1);
  S.shade_bottom = make_shade(0);
  return 0;
}

int main(int argc, char **argv) {
  (void)argc; (void)argv;
  /* application ouverte par le bootstrap : il lui donne les droits complets juste apres le
     demarrage (sortie du bac a sable). Sans lui (tuile ouverte seule), l'acces reste limite. */
  plat_log("attente des droits (pid %d)", (int)getpid());   /* signal lu par le bootstrap */
  struct stat est;
  int elevated = 0;
  for (int i = 0; i < 150 && !elevated; i++) {
    elevated = geteuid() == 0 || !stat("/user/app", &est);   /* hors du bac a sable */
    if (!elevated) SDL_Delay(100);
  }
  if (plat_init()) return 1;
  if (!elevated) plat_log("interface sans droits complets (bootstrap absent ?)");
  i18n_init(plat_sys_lang());                    /* langue de la console */
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
  SDL_SetMainReady();
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS)) {
    plat_log("SDL_Init : %s", SDL_GetError());
    return 1;
  }
  TTF_Init();
  IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG);
  if (video_open()) return 1;

#define FONT(var, data, size) do { var = TTF_OpenFontRW(SDL_RWFromConstMem(data, data##_len), 1, size);     if (hidpi) for (int fi = 0; fi < 8; fi++) if (!HIFONT[fi].lo) {       HIFONT[fi].lo = var; HIFONT[fi].hi = TTF_OpenFontRW(SDL_RWFromConstMem(data, data##_len), 1, (size) * 2); break; } } while (0)
  FONT(S.f22, font_regular, 22);
  FONT(S.f26, font_regular, 26);
  FONT(S.f30, font_bold, 30);
  FONT(S.f36, font_bold, 36);
  FONT(S.f48, font_bold, 56);
  FONT(S.f84, font_bold, 88);
  FONT(S.fbig, font_bold, 120);

  {
    char dir[PATH_LEN];
    static const char *const SUBS[] = { "fonds", "cache", "extraits" };
    for (int i = 0; i < 3; i++) { data_path(dir, sizeof dir, SUBS[i]); mkdir(dir, 0755); }
  }
  xw_theme_load();
  xw_look(&S.cur);                               /* couleurs du theme, fond d'ecran de l'explorateur */
  S.th = &S.cur;

  for (int i = 0; i < SDL_NumJoysticks(); i++) if (SDL_IsGameController(i)) SDL_GameControllerOpen(i);
  SDL_StopTextInput();

  /* Essai sur la console : un scenario depose dans cache/essai.txt est joue une fois
     (touches separees par des virgules, TXT:texte, PAUSE:n images, MESURE:nom), puis supprime.
     Les mesures (images/s, pire image) vont dans le journal. */
  char *steps = NULL, *cursor = NULL;
  int test_mode = 0;
  {
    char tp[PATH_LEN];
    data_path(tp, sizeof tp, "cache/essai.txt");
    FILE *tf = fopen(tp, "r");
    if (tf) {
      static char tbuf[8192];
      size_t tn = fread(tbuf, 1, sizeof tbuf - 1, tf);
      fclose(tf);
      remove(tp);
      tbuf[tn] = 0;
      for (char *q = tbuf; *q; q++) if (*q == '\n' || *q == '\r' || *q == ' ') *q = ',';
      steps = strdup(tbuf); cursor = steps; test_mode = 1;
      plat_log("essai : scenario lance");
    }
  }
  Uint64 m_t0 = 0; double m_worst = 0; int m_frames = 0, pause_left = 0;

  S.running = 1;
  S.boot_t0 = S.last_input = SDL_GetTicks();
  S.boot_done = steps != NULL;                   /* pas d'intro pendant un essai */
  Uint64 last = SDL_GetPerformanceCounter();
  { SDL_Thread *wd = SDL_CreateThread(watchdog, "surveillance", NULL); if (wd) SDL_DetachThread(wd); }
  while (S.running) {
    loop_ticks++;
    WHERE("evenements systeme");
    Uint64 now = SDL_GetPerformanceCounter();
    S.dt = (float)(now - last) / SDL_GetPerformanceFrequency();
    if (S.dt > 0.1f) S.dt = 0.1f;
    last = now;
    /* ecran du systeme par-dessus (profil, parametres, accueil) */
    int overlaid = 0;
    plat_poll_system(&overlaid);
    static int in_bg;
    if (overlaid == 1) {                         /* en arriere-plan : rien a dessiner */
      if (!in_bg) { plat_log("arriere-plan : dessin suspendu"); in_bg = 1; }
      SDL_Delay(50); SDL_Event ev; while (SDL_PollEvent(&ev)) {}
      continue;
    }
    if (in_bg) { plat_log("retour au premier plan : dessin repris"); in_bg = 0; }
    if (!S.r) {
      plat_log("retour au premier plan : affichage repris");
      if (video_open()) { plat_log("reprise de l'affichage impossible"); break; }
    }
    if (overlaid == 2) SDL_Delay(30);            /* menu PS ouvert */
    WHERE("manette (poll)");
    poll();
    if (test_mode) {                             /* mesures de l'essai : duree de chaque image */
      static Uint64 prev;
      Uint64 nowc = SDL_GetPerformanceCounter();
      if (prev) { double ms = (nowc - prev) * 1000.0 / SDL_GetPerformanceFrequency(); if (ms > m_worst) m_worst = ms; }
      prev = nowc;
      if (!m_t0) m_t0 = nowc;
      m_frames++;
    }
    if (pause_left > 0) pause_left--;
    else if (steps && S.frame % 6 == 5) {
      char *tok = cursor ? strsep(&cursor, ",") : NULL;
      while (tok && !*tok && cursor) tok = strsep(&cursor, ",");
      if (tok && !strncmp(tok, "PAUSE:", 6)) pause_left = atoi(tok + 6);
      else if (tok && !strncmp(tok, "MESURE:", 7)) {
        double sec = (SDL_GetPerformanceCounter() - m_t0) / (double)SDL_GetPerformanceFrequency();
        plat_log("mesure %s : %.1f images/s, pire image %.1f ms (%d images)", tok + 7, sec > 0 ? m_frames / sec : 0, m_worst, m_frames);
        m_t0 = SDL_GetPerformanceCounter(); m_worst = 0; m_frames = 0;
      } else if (tok && !strcmp(tok, "CAPTURE")) xshot_now = 1;
      else if (tok && !strncmp(tok, "GO:", 3)) {  /* aller dans un dossier (« + » pour une espace) */
        snprintf(XS.path, sizeof XS.path, "%s", tok + 3);
        for (char *q = XS.path; *q; q++) if (*q == '+') *q = ' ';
        if (!strcmp(XS.path, "/")) XS.path[0] = 0;
        size_t best = 0;                          /* stockage le plus precis qui contient ce chemin */
        for (int i = 0; i < XS.nst; i++) {
          size_t l = strlen(XS.st[i].path);
          if (!strncmp(XS.path, XS.st[i].path, l) && (l >= best || (!l && !best))) { XS.st_sel = i; best = l; }
        }
        XS.focus = 1; XS.sel = XS.top = 0; XS.view = XV_LIST; S.mode = MODE_BROWSE;
        xpl_list();
      } else if (tok && !strncmp(tok, "SEL:", 4)) {   /* choisir un element de la liste par son nom */
        for (int i = 0; i < XS.nit; i++) if (!strcmp(XS.it[i].name, tok + 4)) XS.sel = i;
      } else if (tok) {
        static const char *names[IN_COUNT] = { "U", "D", "L", "R", "OK", "BACK", "MENU", "MOVE", "L1", "R1", "START", "VIEW",
                                               "L2", "R2", "SEARCH" };
        if (!strncmp(tok, "TXT:", 4)) kb_type(tok + 4);
        else for (int i = 0; i < IN_COUNT; i++) if (!strcmp(tok, names[i])) handle(i);
      } else {
        plat_log("essai : termine");
        free(steps); steps = NULL; cursor = NULL; test_mode = 0;
      }
    }
    draw();
    S.frame++;
    if (S.frame == 30) {                         /* le bootstrap sait que le dessin marche */
      char p[PATH_LEN];
      data_path(p, sizeof p, "cache/gpu_ok");
      FILE *f = fopen(p, "w");
      if (f) fclose(f);
    }
    static Uint32 t0 = 0;                        /* fluidite (images par seconde) dans le journal */
    if (!t0) t0 = SDL_GetTicks();
    if (S.frame % 600 == 0) {
      Uint32 t1 = SDL_GetTicks();
      plat_log("fluidite : %.1f images/s", 600000.0 / (t1 - t0 + 1));
      t0 = t1;
    }
  }
  free(steps);
  plat_quit();
  fflush(NULL);                                  /* sortie directe : le systeme libere tout */
  _exit(0);
}
