/* XPLORER + - (c) 2026 cedsaill */
/* ===== editeur de texte : modifie un fichier ligne par ligne au clavier =====
   Les fichiers proteges sont lus par le bootstrap ; l'enregistrement passe aussi par lui
   (droits root), l'original etant garde en .orig la premiere fois. */
#define XE_MAXLINES 60000
#define XE_MAXBYTES (6 * 1024 * 1024)
#define XE_LINEMAX 1000                           /* longueur editable d'une ligne (clavier) */
static struct {
  char path[1100];
  char **line;                                    /* tableau de lignes (sans le saut de ligne) */
  int n, cap, sel, top, dirty, crlf, back, lastnl;   /* lastnl : le fichier finissait par un saut de ligne */
  char err[200];
} XE;

static const char *xe_error(void) { return XE.err; }
static void xe_free(void) {
  if (XE.line) { for (int i = 0; i < XE.n; i++) free(XE.line[i]); free(XE.line); XE.line = NULL; }
  XE.n = XE.cap = XE.sel = XE.top = XE.dirty = XE.crlf = XE.lastnl = 0;
}
static int xe_grow(int need) {
  if (need <= XE.cap) return 0;
  int c = XE.cap ? XE.cap * 2 : 256;
  while (c < need) c *= 2;
  char **nl = realloc(XE.line, (size_t)c * sizeof *nl);
  if (!nl) return -1;
  XE.line = nl; XE.cap = c;
  return 0;
}
static int xe_add(const char *s, int len) {       /* ajoute une ligne (copie) */
  if (XE.n >= XE_MAXLINES || xe_grow(XE.n + 1)) return -1;
  char *d = malloc((size_t)len + 1);
  if (!d) return -1;
  memcpy(d, s, (size_t)len); d[len] = 0;
  XE.line[XE.n++] = d;
  return 0;
}

static int xe_open(const char *path) {
  xe_free();
  snprintf(XE.path, sizeof XE.path, "%s", path);
  XE.err[0] = 0; XE.back = 0;
  char full[1200];
  xpl_full(full, sizeof full, path);
  struct stat st;
  if (xstat(full, &st) || !S_ISREG(st.st_mode)) { snprintf(XE.err, sizeof XE.err, "%s", "Lecture impossible"); return -1; }
  if (st.st_size > XE_MAXBYTES) { snprintf(XE.err, sizeof XE.err, "%s", "Fichier trop grand pour l'éditeur (plus de 6 Mo)"); return -1; }
  long n = (long)st.st_size;
  char *buf = malloc((size_t)n + 1);
  int fd = buf ? xopen(full) : -1;
  long len = 0;
  if (fd >= 0) { for (long r; len < n && (r = xread(fd, buf + len, n - len)) > 0;) len += r; xclose(fd); }
  if (fd < 0) { free(buf); snprintf(XE.err, sizeof XE.err, "%s", "Lecture impossible"); return -1; }
  buf[len] = 0;
  XE.lastnl = len > 0 && buf[len - 1] == '\n';
  for (long i = 0; i < len; i++) if (!buf[i]) { free(buf); snprintf(XE.err, sizeof XE.err, "%s", "Ce n'est pas un fichier texte (octets nuls)"); return -1; }
  /* decoupage en lignes, \r\n reconnu */
  long start = 0;
  for (long i = 0; i <= len; i++) {
    if (i == len || buf[i] == '\n') {
      long e = i;
      if (e > start && buf[e - 1] == '\r') { XE.crlf = 1; e--; }
      if (i == len && e == start && len > 0 && buf[len - 1] == '\n') break;   /* saut final : pas de ligne vide en trop */
      if (xe_add(buf + start, (int)(e - start))) { free(buf); xe_free(); snprintf(XE.err, sizeof XE.err, "%s", "Fichier trop grand pour l'éditeur"); return -1; }
      start = i + 1;
    }
  }
  free(buf);
  if (XE.n == 0) xe_add("", 0);
  XE.sel = XE.top = 0;
  plat_log("xplorer : edition texte %s (%d lignes%s)", path, XE.n, XE.crlf ? ", CRLF" : "");
  return 0;
}

static void xe_set_line(int i, const char *s) {   /* remplace une ligne */
  if (i < 0 || i >= XE.n || !strcmp(XE.line[i], s)) return;   /* rien de change */
  char *d = strdup(s);
  if (!d) return;
  free(XE.line[i]); XE.line[i] = d; XE.dirty = 1; XE.back = 0;
}
static void xe_insert_after(int i) {              /* ligne vide apres i */
  if (XE.n >= XE_MAXLINES || xe_grow(XE.n + 1)) { toast(tr("Trop de lignes")); return; }
  char *d = strdup("");
  if (!d) return;
  for (int k = XE.n; k > i + 1; k--) XE.line[k] = XE.line[k - 1];
  XE.line[i + 1] = d;
  XE.n++; XE.dirty = 1; XE.back = 0;
}
static void xe_delete(int i) {
  if (XE.n <= 1) { xe_set_line(i, ""); return; }
  free(XE.line[i]);
  for (int k = i; k < XE.n - 1; k++) XE.line[k] = XE.line[k + 1];
  XE.n--; XE.dirty = 1; XE.back = 0;
  if (XE.sel >= XE.n) XE.sel = XE.n - 1;
}

static void xe_save(void) {
  char cp[PATH_LEN];
  data_path(cp, sizeof cp, "cache/xtext");
  FILE *f = fopen(cp, "wb");
  if (!f) { toast(tr("Enregistrement impossible")); return; }
  for (int i = 0; i < XE.n; i++) {
    fputs(XE.line[i], f);
    if (i < XE.n - 1 || XE.lastnl) { if (XE.crlf) fputc('\r', f); fputc('\n', f); }   /* saut final comme l'original */
  }
  fclose(f);
  snprintf(XS.src, sizeof XS.src, "%s", XE.path);
  XS.dst_dir[0] = 0; xw_newname[0] = 0;
  xpl_job("write");                               /* le bootstrap ecrit (droits root) ; « modifie » s'efface s'il reussit */
}

static void xe_kb_done(int ok, const char *q) {
  if (ok) xe_set_line(XE.sel, q);
}

static void xe_edit_current(void) {
  if (XE.sel < 0 || XE.sel >= XE.n) return;
  if (strlen(XE.line[XE.sel]) > XE_LINEMAX) { toast(tr("Ligne trop longue pour être éditée ici")); return; }
  open_keyboard(tr("Modifier la ligne"), XE.line[XE.sel], ACT_EDITLINE);
  S.kb_max = XE_LINEMAX;
}

static void xe_input(int in) {
  int page = 16;
  switch (in) {
  case IN_UP: if (XE.sel > 0) { XE.sel--; sfx(SFX_MOVE); } break;
  case IN_DOWN: if (XE.sel < XE.n - 1) { XE.sel++; sfx(SFX_MOVE); } break;
  case IN_L2: XE.sel = XE.sel > page ? XE.sel - page : 0; sfx(SFX_MOVE); break;
  case IN_R2: XE.sel = XE.sel + page < XE.n ? XE.sel + page : XE.n - 1; sfx(SFX_MOVE); break;
  case IN_OK: xe_edit_current(); sfx(SFX_OK); break;
  case IN_MENU: xe_insert_after(XE.sel); XE.sel++; sfx(SFX_OK); xe_edit_current(); break;   /* △ : nouvelle ligne */
  case IN_MOVE: xe_delete(XE.sel); sfx(SFX_OK); break;                                        /* □ : supprimer la ligne */
  case IN_R1: if (XE.dirty) { xe_save(); } else toast(tr("Rien à enregistrer")); break;      /* R1 : enregistrer */
  case IN_BACK:
    if (XE.dirty && XE.back != -1) { XE.back = -1; toast(tr("Modifié : R1 pour enregistrer, ○ à nouveau pour quitter sans enregistrer")); sfx(SFX_BACK); break; }
    xe_free(); XS.view = XV_LIST; sfx(SFX_BACK);
    break;
  }
}

static void xe_draw(void) {
  set_color(C_DEEP, 252);
  SDL_Rect full = { 0, 0, W, H };
  SDL_RenderFillRect(S.r, &full);
  int px = 60, py = 30, pw = W - 120, ph = H - 60;
  fill_round(px, py, pw, ph, 14, C_WIN, 245);
  outline_round(px, py, pw, ph, 14, 1, XW_ACC, 60);
  /* bandeau : chemin et nombre de lignes */
  const char *nm = strrchr(XE.path, '/') ? strrchr(XE.path, '/') + 1 : XE.path;
  char head[400];
  snprintf(head, sizeof head, "%s%s", nm, XE.dirty ? "  ●" : "");
  draw_text(S.f30, head, px + 40, py + 26, XE.dirty ? XW_LIME : 0xffffff, 0, pw - 400);
  char info[80];
  snprintf(info, sizeof info, "%d %s%s", XE.n, XE.n > 1 ? tr("lignes") : tr("ligne"), XE.crlf ? "  ·  CRLF" : "");
  draw_text(S.f22, info, px + pw - 40, py + 32, 0x9d9d9d, 2, 0);
  /* lignes */
  int lh = 40, y0 = py + 86, vis = (ph - 150) / lh;
  if (XE.sel < XE.top) XE.top = XE.sel;
  if (XE.sel >= XE.top + vis) XE.top = XE.sel - vis + 1;
  if (XE.top < 0) XE.top = 0;
  int numw = 90;
  for (int i = XE.top; i < XE.n && i - XE.top < vis; i++) {
    int y = y0 + (i - XE.top) * lh;
    if (i == XE.sel) {
      fill_round(px + 20, y - 4, pw - 40, lh - 4, 6, 0xffffff, 20);
      fill_round(px + 22, y + 4, 5, lh - 16, 2, XW_ACC, 255);
    }
    char ln[16];
    snprintf(ln, sizeof ln, "%d", i + 1);
    draw_text(S.f22, ln, px + 40 + numw - 14, y + 4, 0x6a6a6a, 2, 0);
    const char *t = XE.line[i];
    if (t[0]) draw_text(S.f22, t, px + 40 + numw, y + 4, i == XE.sel ? 0xffffff : 0xc8c8c8, 0, pw - 80 - numw);
    else if (i == XE.sel) draw_text(S.f22, tr("(ligne vide)"), px + 40 + numw, y + 4, 0x6a6a6a, 0, 0);
  }
  fill_round(px + 20, py + ph - 56, pw - 40, 44, 10, C_PANE, 230);
  draw_text(S.f22, tr("▲▼  Ligne      ✕  Modifier      △  Nouvelle ligne      □  Supprimer      R1  Enregistrer      ○  Quitter"),
            px + pw / 2, py + ph - 46, 0xc8c8c8, 1, pw - 80);
}
