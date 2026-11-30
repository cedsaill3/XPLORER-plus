/* XPLORER + - (c) 2026 cedsaill */
/* ===== lecteur audio : MP3, OGG, Opus, FLAC, WAV, modules (MOD/XM/IT/S3M) =====
   Le fichier est lu en entier (meme protege, via le bootstrap) puis joue par SDL_mixer.
   Enchaine les pistes du dossier ; le tampon reste en memoire tant que la piste joue. */
#define XAU_MAXFILE (128LL * 1024 * 1024)
static const char *const XAU_EXT[] = { ".mp3", ".ogg", ".oga", ".opus", ".flac", ".wav", ".aiff", ".aif",
                                       ".mod", ".xm", ".it", ".s3m", ".mptm", ".mid", ".midi" };
static struct {
  char path[1100], name[256], dir[1100];
  Mix_Music *mus;
  SDL_RWops *rw;
  void *buf;
  int idx, n, back, vol;
  double dur;
  char err[200];
  Uint32 ended_t;
} XAU;

static int xau_is_audio(const char *name) {
  const char *e = strrchr(name, '.');
  if (!e) return 0;
  for (size_t i = 0; i < sizeof XAU_EXT / sizeof *XAU_EXT; i++) if (!strcasecmp(e, XAU_EXT[i])) return 1;
  return 0;
}

static void xau_unload(void) {
  if (XAU.mus) { Mix_HaltMusic(); Mix_FreeMusic(XAU.mus); XAU.mus = NULL; }
  if (XAU.rw) { SDL_RWclose(XAU.rw); XAU.rw = NULL; }
  free(XAU.buf); XAU.buf = NULL;
}

static int xau_load(const char *path) {
  xau_unload();
  snprintf(XAU.path, sizeof XAU.path, "%s", path);
  const char *b = strrchr(path, '/');
  snprintf(XAU.name, sizeof XAU.name, "%s", b ? b + 1 : path);
  XAU.err[0] = 0; XAU.dur = 0; XAU.ended_t = 0;
  char full[1200];
  xpl_full(full, sizeof full, path);
  struct stat st;
  if (xstat(full, &st) || !S_ISREG(st.st_mode)) { snprintf(XAU.err, sizeof XAU.err, "%s", "Lecture impossible"); return -1; }
  if (st.st_size <= 0 || st.st_size > XAU_MAXFILE) { snprintf(XAU.err, sizeof XAU.err, "%s", "Fichier audio trop gros"); return -1; }
  long n = (long)st.st_size, len = 0;
  XAU.buf = malloc((size_t)n);
  int fd = XAU.buf ? xopen(full) : -1;
  if (fd >= 0) { for (long r; len < n && (r = xread(fd, (char *)XAU.buf + len, n - len)) > 0;) len += r; xclose(fd); }
  if (fd < 0 || len <= 0) { xau_unload(); snprintf(XAU.err, sizeof XAU.err, "%s", "Lecture impossible"); return -1; }
  if (!audio_ready()) { xau_unload(); snprintf(XAU.err, sizeof XAU.err, "%s", "Son indisponible sur la console"); return -1; }
  XAU.rw = SDL_RWFromConstMem(XAU.buf, (int)len);
  XAU.mus = XAU.rw ? Mix_LoadMUS_RW(XAU.rw, 0) : NULL;
  if (!XAU.mus) { snprintf(XAU.err, sizeof XAU.err, "%s", "Format audio non pris en charge ou fichier abîmé"); xau_unload(); return -1; }
  XAU.dur = Mix_MusicDuration(XAU.mus);
  Mix_VolumeMusic(XAU.vol * MIX_MAX_VOLUME / 100);
  if (Mix_PlayMusic(XAU.mus, 0)) { snprintf(XAU.err, sizeof XAU.err, "%s", "Lecture impossible"); xau_unload(); return -1; }
  plat_log("xplorer : audio %s (%.0f s)", XAU.name, XAU.dur);
  return 0;
}

static void xau_locate(void) {
  XAU.idx = -1; XAU.n = 0;
  if (strcmp(XAU.dir, XS.path)) return;
  for (int i = 0; i < XS.nit; i++) {
    if (XS.it[i].dir || !xau_is_audio(XS.it[i].name)) continue;
    if (!strcmp(XS.it[i].name, XAU.name)) XAU.idx = XAU.n;
    XAU.n++;
  }
}

static void xau_open(const char *path, int back) {
  if (!XAU.vol) XAU.vol = 80;
  XAU.back = back;
  snprintf(XAU.dir, sizeof XAU.dir, "%s", path);
  char *sl = strrchr(XAU.dir, '/');
  if (sl) *sl = 0;
  xau_load(path);
  xau_locate();
  XS.view = XV_AUDIO;
}

static void xau_step(int d) {                    /* piste suivante / precedente du dossier */
  if (XAU.n < 1) return;
  int want = XAU.idx < 0 ? 0 : (XAU.idx + d + XAU.n) % XAU.n, k = 0;
  for (int i = 0; i < XS.nit; i++) {
    if (XS.it[i].dir || !xau_is_audio(XS.it[i].name)) continue;
    if (k++ == want) {
      char p[1100];
      snprintf(p, sizeof p, "%s/%s", XAU.dir, XS.it[i].name);
      xau_load(p);
      XAU.idx = want; XS.sel = i;
      sfx(SFX_MOVE);
      return;
    }
  }
}

static void xau_close(void) {
  xau_unload();
  XS.view = XAU.back;
}

static void xau_seek(double d) {
  if (!XAU.mus) return;
  double pos = Mix_GetMusicPosition(XAU.mus) + d;
  if (pos < 0) pos = 0;
  if (XAU.dur > 0 && pos > XAU.dur - 1) pos = XAU.dur - 1;
  Mix_SetMusicPosition(pos);
}
static void xau_vol(int d) {
  XAU.vol += d;
  if (XAU.vol < 0) XAU.vol = 0;
  if (XAU.vol > 100) XAU.vol = 100;
  Mix_VolumeMusic(XAU.vol * MIX_MAX_VOLUME / 100);
}

static void xau_input(int in) {
  switch (in) {
  case IN_BACK: xau_close(); sfx(SFX_BACK); return;
  case IN_OK: if (XAU.mus) { if (Mix_PausedMusic()) Mix_ResumeMusic(); else if (Mix_PlayingMusic()) Mix_PauseMusic(); else Mix_PlayMusic(XAU.mus, 0); sfx(SFX_OK); } break;
  case IN_LEFT: xau_seek(-10); break;
  case IN_RIGHT: xau_seek(10); break;
  case IN_L1: xau_step(-1); break;
  case IN_R1: xau_step(1); break;
  case IN_L2: xau_vol(-5); break;
  case IN_R2: xau_vol(5); break;
  case IN_DOWN: xau_vol(-5); break;
  case IN_UP: xau_vol(5); break;
  }
}

static void xau_fmt_time(double s, char *out, size_t n) {
  if (s < 0) s = 0;
  int t = (int)(s + 0.5);
  snprintf(out, n, "%d:%02d", t / 60, t % 60);
}

static void xau_draw(void) {
  /* fin de piste : on enchaine */
  if (XAU.mus && !Mix_PlayingMusic() && !Mix_PausedMusic()) {
    if (!XAU.ended_t) XAU.ended_t = SDL_GetTicks();
    else if (SDL_GetTicks() - XAU.ended_t > 400) { XAU.ended_t = 0; if (XAU.n > 1) xau_step(1); }
  } else XAU.ended_t = 0;

  set_color(C_BLACK, 252);
  SDL_Rect full = { 0, 0, W, H };
  SDL_RenderFillRect(S.r, &full);
  if (!S.lite) glow(W / 2, H / 2 - 40, 520, S.th->accent, 60);
  int cx = W / 2;

  if (XAU.err[0] && !XAU.mus) {
    draw_text(S.f30, XAU.name, cx, H / 2 - 90, 0xffffff, 1, W - 200);
    draw_text(S.f26, tr(XAU.err), cx, H / 2 - 30, 0xff7a7a, 1, W - 200);
    draw_text(S.f22, tr("L1 R1  Piste suivante / précédente      ○  Fermer"), cx, H / 2 + 40, 0x9d9d9d, 1, 0);
    return;
  }
  /* pochette symbolique : une note dans un disque */
  int R = 150, cy = H / 2 - 150;
  for (int i = 0; i < 3; i++) outline_round(cx - R + i, cy - R + i, 2 * (R - i), 2 * (R - i), R, 2, S.th->accent, 60);
  fill_round(cx - R, cy - R, 2 * R, 2 * R, R, C_WIN, 220);
  int playing = XAU.mus && Mix_PlayingMusic() && !Mix_PausedMusic();
  if (playing) {                                 /* egaliseur simple anime */
    for (int b = 0; b < 7; b++) {
      int h = 24 + (int)(60 * (0.5 + 0.5 * sin(SDL_GetTicks() / 180.0 + b)));
      fill_round(cx - 90 + b * 28, cy + 40 - h, 18, h, 6, S.th->accent, 255);
    }
  } else if (Mix_PausedMusic()) {                /* pause : deux barres */
    fill_round(cx - 28, cy - 50, 20, 100, 5, XW_LIME, 255);
    fill_round(cx + 8, cy - 50, 20, 100, 5, XW_LIME, 255);
  } else {
    draw_text(S.f84, "♪", cx, cy - 72, XW_LIME, 1, 0);
  }

  draw_text(S.f36, XAU.name, cx, cy + R + 30, 0xffffff, 1, W - 160);
  if (XAU.n > 1 && XAU.idx >= 0) {
    char pos[40];
    snprintf(pos, sizeof pos, "%d / %d", XAU.idx + 1, XAU.n);
    draw_text(S.f22, pos, cx, cy + R + 86, XW_ACC, 1, 0);
  }

  double cur = XAU.mus ? Mix_GetMusicPosition(XAU.mus) : 0;
  double dur = XAU.dur;
  int bx = cx - 420, bw = 840, by = cy + R + 140;
  fill_round(bx, by, bw, 10, 5, C_TRACK, 255);
  if (dur > 0) fill_round(bx, by, (int)(bw * (cur / dur < 1 ? cur / dur : 1)), 10, 5, S.th->accent, 255);
  char tc[16], td[16];
  xau_fmt_time(cur, tc, sizeof tc);
  draw_text(S.f22, tc, bx, by + 20, 0xc8c8c8, 0, 0);
  if (dur > 0) { xau_fmt_time(dur, td, sizeof td); draw_text(S.f22, td, bx + bw, by + 20, 0xc8c8c8, 2, 0); }

  char vol[40];
  snprintf(vol, sizeof vol, "%s %d%%", tr("Volume"), XAU.vol);
  draw_text(S.f22, vol, cx, by + 60, 0x9d9d9d, 1, 0);

  fill_round(cx - (W / 2 - 60), H - 70, W - 120, 48, 12, C_PANE, 230);
  draw_text(S.f22, tr("✕  Lecture / pause      ◀ ▶  Avancer      L1 R1  Piste      L2 R2  Volume      ○  Fermer"),
            cx, H - 58, 0xc8c8c8, 1, W - 140);
}
