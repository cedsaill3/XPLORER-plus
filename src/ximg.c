/* XPLORER + - (c) 2026 cedsaill */
/* ===== visionneuse d'images : zoom, deplacement, rotation, images voisines du dossier =====
   Le fichier est lu en entier (meme les fichiers proteges, par le bootstrap) puis decode dans
   un fil a part ; l'interface reste fluide pendant le decodage des grandes images. */
#define XI_MAXFILE (96L * 1024 * 1024)
static const char *const XI_EXT[] = { ".png", ".jpg", ".jpeg", ".jpe", ".jfif", ".webp", ".bmp", ".gif", ".tga",
                                      ".qoi", ".pcx", ".pnm", ".ppm", ".pgm", ".pbm", ".xpm", ".lbm", ".iff", ".tif", ".tiff", ".svg" };
static struct {
  char path[1100], name[256], dir[1100];
  SDL_Texture *tex;
  int iw, ih, ow, oh;                            /* taille affichee (reduite si trop grande) et d'origine */
  long long fsize;
  float zoom, px, py;                            /* zoom (0 : ajuste a l'ecran) et centre vu, en pixels de l'image */
  int rot;                                       /* quart de tour : 0..3 */
  int back;                                      /* vue a retrouver en fermant */
  int idx, n;                                    /* place dans le dossier (images seulement) */
  int info;                                      /* bandeau d'informations visible */
  char err[200];
  SDL_Thread *th;
  SDL_atomic_t done, gen;
  SDL_Surface *surf;
  int maxw, maxh;
  Uint32 t0;
  SDL_Texture *up;                               /* envoi a la carte graphique par bandes (pas de saccade) */
  int uprow;
} XI;

static int xi_is_image(const char *name) {
  const char *e = strrchr(name, '.');
  if (!e) return 0;
  for (size_t i = 0; i < sizeof XI_EXT / sizeof *XI_EXT; i++)
    if (!strcasecmp(e, XI_EXT[i])) return 1;
  return 0;
}

static int xi_thread(void *u) {
  int gen = (int)(intptr_t)u;
  char path[1100];
  snprintf(path, sizeof path, "%s", XI.path);
  char full[1200];
  xpl_full(full, sizeof full, path);
  SDL_Surface *s = NULL;
  struct stat st;
  int ow = 0, oh = 0;
  char err[200] = "";
  if (xstat(full, &st) || !S_ISREG(st.st_mode)) snprintf(err, sizeof err, "%s", "Lecture impossible");
  else if (st.st_size > XI_MAXFILE) snprintf(err, sizeof err, "%s", "Image trop grande (plus de 96 Mo)");
  else {
    long n = (long)st.st_size, len = 0;
    unsigned char *buf = malloc((size_t)n + 1);
    int fd = buf ? xopen(full) : -1;
    if (fd >= 0) {
      for (long r; len < n && (r = xread(fd, buf + len, n - len)) > 0;) len += r;
      xclose(fd);
    }
    if (fd < 0 || len <= 0) snprintf(err, sizeof err, "%s", "Lecture impossible");
    else {
      SDL_RWops *rw = SDL_RWFromConstMem(buf, (int)len);
      SDL_Surface *raw = rw ? IMG_Load_RW(rw, 1) : NULL;
      if (!raw) snprintf(err, sizeof err, "%s", "Format d'image non pris en charge ou fichier abîmé");
      else {
        ow = raw->w; oh = raw->h;
        s = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_ABGR8888, 0);
        SDL_FreeSurface(raw);
        if (s && (s->w > XI.maxw || s->h > XI.maxh)) {   /* plus grande que ce que le GPU accepte : reduite */
          double k = fmin((double)XI.maxw / s->w, (double)XI.maxh / s->h);
          SDL_Surface *d = SDL_CreateRGBSurfaceWithFormat(0, (int)(s->w * k), (int)(s->h * k), 32, SDL_PIXELFORMAT_ABGR8888);
          if (d) { SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_NONE); SDL_BlitScaled(s, NULL, d, NULL); }
          SDL_FreeSurface(s);
          s = d;
        }
        if (!s) snprintf(err, sizeof err, "%s", "Mémoire insuffisante");
      }
    }
    free(buf);
  }
  if (SDL_AtomicGet(&XI.gen) != gen) { if (s) SDL_FreeSurface(s); return 0; }   /* une autre image a ete demandee */
  XI.surf = s;
  XI.ow = ow; XI.oh = oh;
  XI.fsize = st.st_size;
  snprintf(XI.err, sizeof XI.err, "%s", err);
  SDL_AtomicSet(&XI.done, 1);
  return 0;
}

static void xi_load(const char *path) {
  if (XI.th) { SDL_WaitThread(XI.th, NULL); XI.th = NULL; }
  if (XI.surf) { SDL_FreeSurface(XI.surf); XI.surf = NULL; }
  if (XI.tex) { SDL_DestroyTexture(XI.tex); XI.tex = NULL; }
  if (XI.up) { SDL_DestroyTexture(XI.up); XI.up = NULL; }
  snprintf(XI.path, sizeof XI.path, "%s", path);
  const char *b = strrchr(path, '/');
  snprintf(XI.name, sizeof XI.name, "%s", b ? b + 1 : path);
  XI.err[0] = 0;
  XI.zoom = 0; XI.rot = 0; XI.iw = XI.ih = XI.ow = XI.oh = 0;
  XI.t0 = SDL_GetTicks();
  if (!XI.maxw) {
    SDL_RendererInfo ri;
    XI.maxw = XI.maxh = 8192;
    if (!SDL_GetRendererInfo(S.r, &ri) && ri.max_texture_width > 0) { XI.maxw = ri.max_texture_width; XI.maxh = ri.max_texture_height; }
  }
  SDL_AtomicSet(&XI.done, 0);
  int gen = SDL_AtomicIncRef(&XI.gen) + 1;
  XI.th = SDL_CreateThread(xi_thread, "image", (void *)(intptr_t)gen);
}

/* place parmi les images du dossier affiche (pour ◀ ▶) */
static void xi_locate(void) {
  XI.idx = -1; XI.n = 0;
  if (strcmp(XI.dir, XS.path)) return;
  for (int i = 0; i < XS.nit; i++) {
    if (XS.it[i].dir || !xi_is_image(XS.it[i].name)) continue;
    if (!strcmp(XS.it[i].name, XI.name)) XI.idx = XI.n;
    XI.n++;
  }
}

static void xi_open(const char *path, int back) {
  XI.back = back;
  XI.info = 1;
  snprintf(XI.dir, sizeof XI.dir, "%s", path);
  char *sl = strrchr(XI.dir, '/');
  if (sl) *sl = 0;
  xi_load(path);
  xi_locate();
  XS.view = XV_IMAGE;
  plat_log("xplorer : image %s", path);
}

static void xi_step(int d) {                     /* image suivante ou precedente du dossier */
  if (XI.n < 2 || XI.idx < 0) return;
  int want = (XI.idx + d + XI.n) % XI.n, k = 0;
  for (int i = 0; i < XS.nit; i++) {
    if (XS.it[i].dir || !xi_is_image(XS.it[i].name)) continue;
    if (k++ == want) {
      char p[1100];
      snprintf(p, sizeof p, "%s/%s", XI.dir, XS.it[i].name);
      xi_load(p);
      XI.idx = want;
      XS.sel = i;                                /* la liste suit la visionneuse */
      sfx(SFX_MOVE);
      return;
    }
  }
}

static void xi_close(void) {
  SDL_AtomicIncRef(&XI.gen);
  if (XI.th) { SDL_WaitThread(XI.th, NULL); XI.th = NULL; }
  if (XI.surf) { SDL_FreeSurface(XI.surf); XI.surf = NULL; }
  if (XI.tex) { SDL_DestroyTexture(XI.tex); XI.tex = NULL; }
  if (XI.up) { SDL_DestroyTexture(XI.up); XI.up = NULL; }
  XS.view = XI.back;
}

static float xi_fit(void) {                      /* zoom qui fait tenir l'image a l'ecran */
  int w = XI.rot & 1 ? XI.ih : XI.iw, h = XI.rot & 1 ? XI.iw : XI.ih;
  if (w <= 0 || h <= 0) return 1;
  float k = fminf((W - 80.0f) / w, (H - 80.0f) / h);
  return k > 1 && w > 64 && h > 64 ? 1 : k;      /* les petites images ne sont pas agrandies (sauf icones) */
}
static float xi_scale(void) { return XI.zoom > 0 ? XI.zoom : xi_fit(); }

static void xi_zoom(float f) {
  float z = xi_scale() * f;
  float zmin = fminf(xi_fit(), 1.0f) * 0.5f;
  if (z < zmin) z = zmin;
  if (z > 64) z = 64;
  if (XI.zoom == 0) { XI.px = XI.iw / 2.0f; XI.py = XI.ih / 2.0f; }
  XI.zoom = z;
}

static void xi_input(int in) {
  int zoomed = XI.zoom > 0 && XI.zoom > xi_fit() * 1.001f;
  float step = 120 / xi_scale();
  float dx = 0, dy = 0;
  switch (in) {
  case IN_BACK: xi_close(); sfx(SFX_BACK); return;
  case IN_R2: xi_zoom(1.25f); break;
  case IN_L2: xi_zoom(0.8f); break;
  case IN_MENU:                                  /* △ : ajuste a l'ecran <-> taille reelle */
    if (XI.zoom == 0) { XI.px = XI.iw / 2.0f; XI.py = XI.ih / 2.0f; XI.zoom = (float)XI.iw / (XI.ow > 0 ? XI.ow : XI.iw); }
    else XI.zoom = 0;
    sfx(SFX_OK);
    break;
  case IN_MOVE: XI.rot = (XI.rot + 1) & 3; sfx(SFX_OK); break;   /* □ : quart de tour */
  case IN_VIEW: XI.info = !XI.info; break;
  case IN_OK: {                                  /* ✕ : analyse du fichier (hexa, empreintes...) */
    char p[1100];
    snprintf(p, sizeof p, "%s", XI.path);
    int back = XI.back;
    xi_close();
    XQ.from_file = back == XV_FOUILLE;
    xpl_open_path(p);
    sfx(SFX_OK);
    return;
  }
  case IN_L1: xi_step(-1); return;
  case IN_R1: xi_step(1); return;
  case IN_LEFT: if (zoomed) dx = -step; else xi_step(-1); break;
  case IN_RIGHT: if (zoomed) dx = step; else xi_step(1); break;
  case IN_UP: if (zoomed) dy = -step; break;
  case IN_DOWN: if (zoomed) dy = step; break;
  }
  if (dx || dy) {                                /* deplacement dans le sens de l'ecran, image tournee ou non */
    float ex = dx, ey = dy;
    for (int r = 0; r < XI.rot; r++) { float t = ex; ex = ey; ey = -t; }
    XI.px += ex; XI.py += ey;
  }
  if (XI.px < 0) XI.px = 0;
  if (XI.py < 0) XI.py = 0;
  if (XI.px > XI.iw) XI.px = (float)XI.iw;
  if (XI.py > XI.ih) XI.py = (float)XI.ih;
}

static void xi_draw(void) {
  if (SDL_AtomicGet(&XI.done)) {
    SDL_AtomicSet(&XI.done, 0);
    if (XI.th) { SDL_WaitThread(XI.th, NULL); XI.th = NULL; }
    if (XI.surf) {
      XI.up = SDL_CreateTexture(S.r, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, XI.surf->w, XI.surf->h);
      XI.uprow = 0;
      if (!XI.up) {
        snprintf(XI.err, sizeof XI.err, "%s", "Mémoire graphique insuffisante");
        SDL_FreeSurface(XI.surf);
        XI.surf = NULL;
      }
    } else plat_log("xplorer : image %s : %s", XI.name, XI.err);
  }
  if (XI.up && XI.surf) {                        /* environ 8 Mo par image affichee */
    int rows = 2 * 1024 * 1024 / (XI.surf->w > 0 ? XI.surf->w : 1);
    if (rows < 1) rows = 1;
    if (XI.uprow + rows > XI.surf->h) rows = XI.surf->h - XI.uprow;
    SDL_Rect band = { 0, XI.uprow, XI.surf->w, rows };
    SDL_UpdateTexture(XI.up, &band, (Uint8 *)XI.surf->pixels + (size_t)XI.uprow * XI.surf->pitch, XI.surf->pitch);
    XI.uprow += rows;
    if (XI.uprow >= XI.surf->h) {
      XI.tex = XI.up;
      XI.up = NULL;
      XI.iw = XI.surf->w; XI.ih = XI.surf->h;
      SDL_FreeSurface(XI.surf);
      XI.surf = NULL;
      SDL_SetTextureBlendMode(XI.tex, SDL_BLENDMODE_BLEND);
      plat_log("xplorer : image %s, %dx%d, %ld ms", XI.name, XI.ow, XI.oh, (long)(SDL_GetTicks() - XI.t0));
    }
  }
  set_color(C_BLACK, 250);
  SDL_Rect full = { 0, 0, W, H };
  SDL_RenderFillRect(S.r, &full);
  if (XI.tex) {
    float k = xi_scale();
    if (XI.zoom == 0) { XI.px = XI.iw / 2.0f; XI.py = XI.ih / 2.0f; }
    /* damier sous les images transparentes */
    float dw = XI.iw * k, dh = XI.ih * k;
    float cx = W / 2.0f + (XI.iw / 2.0f - XI.px) * k, cy = H / 2.0f + (XI.ih / 2.0f - XI.py) * k;
    {
      float bw = XI.rot & 1 ? dh : dw, bh = XI.rot & 1 ? dw : dh;
      /* centre de l'image a l'ecran, tourne autour du centre de l'ecran */
      float ox = cx - W / 2.0f, oy = cy - H / 2.0f;
      for (int r = 0; r < XI.rot; r++) { float t = ox; ox = -oy; oy = t; }
      int x0 = (int)(W / 2.0f + ox - bw / 2), y0 = (int)(H / 2.0f + oy - bh / 2);
      int x1 = x0 + (int)bw, y1 = y0 + (int)bh;
      int cx0 = x0 < 0 ? 0 : x0, cy0 = y0 < 0 ? 0 : y0, cx1 = x1 > W ? W : x1, cy1 = y1 > H ? H : y1;
      for (int yy = cy0 - ((cy0 - y0) % 24); yy < cy1; yy += 24)
        for (int xx = cx0 - ((cx0 - x0) % 24); xx < cx1; xx += 24) {
          int a = xx < cx0 ? cx0 : xx, b = yy < cy0 ? cy0 : yy;
          int e = xx + 24 > cx1 ? cx1 : xx + 24, f = yy + 24 > cy1 ? cy1 : yy + 24;
          set_color((((xx - x0) / 24 + (yy - y0) / 24) & 1) ? 0x2a2f2b : 0x1c201d, 255);
          SDL_Rect q = { a, b, e - a, f - b };
          if (q.w > 0 && q.h > 0) SDL_RenderFillRect(S.r, &q);
        }
      SDL_SetTextureScaleMode(XI.tex, k >= 3 ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);   /* gros zoom : pixels nets */
      SDL_FRect dst = { W / 2.0f + ox - dw / 2, H / 2.0f + oy - dh / 2, dw, dh };
      SDL_RenderCopyExF(S.r, XI.tex, NULL, &dst, XI.rot * 90.0, NULL, SDL_FLIP_NONE);
    }
  } else if (XI.err[0]) {
    draw_text(S.f26, XI.err, W / 2, H / 2 - 40, 0xff7a7a, 1, W - 200);
    draw_text(S.f22, "✕  Analyser le fichier      ○  Fermer", W / 2, H / 2 + 10, 0x9d9d9d, 1, 0);
  } else {
    int t = (int)((SDL_GetTicks() / 120) % 8);
    for (int i = 0; i < 8; i++) {
      double a = i * M_PI / 4;
      fill_round(W / 2 + (int)(cos(a) * 34) - 6, H / 2 + (int)(sin(a) * 34) - 6, 12, 12, 6, XW_ACC, i == t ? 255 : 70);
    }
    draw_text(S.f22, "Chargement de l'image…", W / 2, H / 2 + 60, 0x9d9d9d, 1, 0);
  }
  if (XI.info) {                                 /* bandeau du haut : nom, taille, zoom, place */
    fill_round(24, 20, W - 48, 64, 12, C_PANE, 225);
    outline_round(24, 20, W - 48, 64, 12, 1, XW_ACC, 70);
    char sz[32], line[400], pos[40] = "";
    xpl_size_str(XI.fsize, sz, sizeof sz);
    if (XI.n > 1 && XI.idx >= 0) snprintf(pos, sizeof pos, "%d / %d", XI.idx + 1, XI.n);
    int z = XI.tex ? (int)lroundf(xi_scale() * 100.0f * (XI.ow > 0 ? (float)XI.iw / XI.ow : 1.0f)) : 0;
    if (XI.ow > 0) snprintf(line, sizeof line, "%d × %d  ·  %s  ·  %d %%%s", XI.ow, XI.oh, sz, z, XI.rot ? (XI.rot == 1 ? "  ·  90°" : XI.rot == 2 ? "  ·  180°" : "  ·  270°") : "");
    else snprintf(line, sizeof line, "%s", sz);
    int nw = draw_text(S.f22, XI.name, 50, 38, 0xffffff, 0, W / 2);
    draw_text(S.f22, line, 50 + nw + 30, 38, XW_ACC, 0, W / 2 - 100);
    if (pos[0]) draw_text(S.f22, pos, W - 50, 38, XW_LIME, 2, 0);
    fill_round(24, H - 74, W - 48, 54, 12, C_PANE, 225);
    draw_text(S.f22, XI.n > 1 ? "◀ ▶  Images      L2 R2  Zoom      △  Ajuster / taille réelle      □  Pivoter      ✕  Analyser      ○  Fermer"
                              : "L2 R2  Zoom      ▲▼◀▶  Déplacer      △  Ajuster / taille réelle      □  Pivoter      ✕  Analyser      ○  Fermer",
              W / 2, H - 62, 0xc8c8c8, 1, W - 100);
  }
}
