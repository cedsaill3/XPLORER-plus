/* XPLORER + - (c) 2026 cedsaill */
/* Telephones et tablettes en mode « transfert de fichiers » (MTP / PTP).
   La console n'a aucun pilote pour eux : le bootstrap leur parle lui-meme par USB, par les
   fichiers des points d'echange (/dev/usb/bus.adresse.point), avec des delais : sur PS5, un
   transfert direct (USB_FS) peut ne jamais se terminer et bloquer le port. Lecture et ecriture.
   Chemins virtuels : /mtp (stockages du telephone), /mtp/<stockage>/dossier/fichier.
   La connexion reste ouverte tant que le telephone est branche.
   Inclus dans bootstrap.c. */

#define MTP_ROOT "/mtp"
#define MT_RBCAP (1 << 20)
#define MT_RXMAX (512 * 1024)                     /* lecture : 512 Ko au plus a la fois */
#define MT_OUTCHUNK (16 * 1024)                    /* envoi par morceaux de 16 Ko : 512 Ko ne partent jamais sur PS5 */
#define MT_NDC   48

typedef struct { uint32_t h; uint8_t dir; long long size, mtime; char name[256]; } MtpObj;
typedef struct { uint32_t sid, parent; int n; MtpObj *o; time_t at; } MtpDir;
static struct {
  pthread_mutex_t mx;
  int ok, fin, fout, dbg, patience, parked;
  time_t used;
  unsigned bus, addr;
  uint32_t tid;
  unsigned char *rb;
  size_t rpos, rlen;
  int ns;
  uint32_t sid[8];
  char sname[8][64];
  long long sfree[8], stotal[8];
  MtpDir dc[MT_NDC];
  char model[160];
} MT = { .mx = PTHREAD_MUTEX_INITIALIZER, .fin = -1, .fout = -1 };

static long long mt_size(int si, const MtpObj *o, int *files);
static int mt_is(const char *p) { return !strncmp(p, MTP_ROOT, 4) && (p[4] == '/' || !p[4]); }


/* texte UTF-16 (petit-boutiste) -> UTF-8 */
static void mt_utf8(const unsigned char *s, unsigned nch, char *dst, size_t cap) {
  size_t o = 0;
  for (unsigned i = 0; i < nch; i++) {
    unsigned ch = s[2 * i] | s[2 * i + 1] << 8;
    if (ch >= 0xd800 && ch < 0xdc00 && i + 1 < nch) {
      unsigned lo = s[2 * i + 2] | s[2 * i + 3] << 8;
      if (lo >= 0xdc00 && lo < 0xe000) { ch = 0x10000 + ((ch - 0xd800) << 10) + (lo - 0xdc00); i++; }
    }
    if (!ch) break;
    if (ch < 0x20) continue;
    if (o + 5 >= cap) break;
    if (ch < 0x80) dst[o++] = (char)ch;
    else if (ch < 0x800) { dst[o++] = (char)(0xc0 | ch >> 6); dst[o++] = (char)(0x80 | (ch & 63)); }
    else if (ch < 0x10000) { dst[o++] = (char)(0xe0 | ch >> 12); dst[o++] = (char)(0x80 | ((ch >> 6) & 63)); dst[o++] = (char)(0x80 | (ch & 63)); }
    else { dst[o++] = (char)(0xf0 | ch >> 18); dst[o++] = (char)(0x80 | ((ch >> 12) & 63)); dst[o++] = (char)(0x80 | ((ch >> 6) & 63)); dst[o++] = (char)(0x80 | (ch & 63)); }
  }
  dst[o] = 0;
}
/* chaine PTP : nombre de caracteres (octet), puis UTF-16 ; renvoie la taille lue ou 0 */
static size_t mt_str(const unsigned char *p, size_t avail, char *dst, size_t cap) {
  dst[0] = 0;
  if (avail < 1) return 0;
  unsigned n = p[0];
  if (1 + 2 * (size_t)n > avail) return 0;
  mt_utf8(p + 1, n, dst, cap);
  return 1 + 2 * (size_t)n;
}
static uint32_t mt_u32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t mt_u64(const unsigned char *p) { return mt_u32(p) | (uint64_t)mt_u32(p + 4) << 32; }
static long long mt_date(const char *s) {        /* « AAAAMMJJThhmmss » -> secondes */
  int y, mo, d, h = 0, mi = 0, se = 0;
  if (sscanf(s, "%4d%2d%2dT%2d%2d%2d", &y, &mo, &d, &h, &mi, &se) < 3 || mo < 1 || mo > 12) return 0;
  y -= mo <= 2;
  long long era = (y >= 0 ? y : y - 399) / 400;
  long long yoe = y - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  long long days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
  return days * 86400 + h * 3600 + mi * 60 + se;
}

static void mt_release(void) {                    /* rend l'USB apres chaque operation (session gardee) */
  if (MT.fin >= 0) { close(MT.fin); MT.fin = -1; }
  if (MT.fout >= 0) { close(MT.fout); MT.fout = -1; }
  MT.ok = 0;
  MT.rpos = MT.rlen = 0;
}
static void mt_close(void) {                      /* tout oublier (debranchement, erreur) */
  mt_release();
  MT.ok = 0;
  MT.ns = 0;
  MT.rpos = MT.rlen = 0;
  for (int i = 0; i < MT_NDC; i++) { free(MT.dc[i].o); MT.dc[i].o = NULL; MT.dc[i].at = 0; MT.dc[i].n = 0; }
}

/* ---- conteneurs PTP ---- */
static void mt_on_term(int sig) {                 /* signal : seulement des appels sans risque */
  (void)sig;
  if (MT.fin >= 0) close(MT.fin);
  if (MT.fout >= 0) close(MT.fout);
  _exit(0);
}
static int mt_write(const void *b, size_t n) {
  const unsigned char *p = b;
  MT.used = time(NULL);
  while (n) {
    size_t chunk = n > MT_OUTCHUNK ? MT_OUTCHUNK : n;
    if (MT.fout < 0) return -1;
    ssize_t w = write(MT.fout, p, chunk);        /* fichier du point de sortie : delai de 5 s respecte */
    if (w < 0 && errno == EINTR) continue;
    int k = w < 0 ? -1 : (int)w;
    if (MT.dbg) logf("mtp : envoi %zu -> %d", n, k);
    if (k <= 0) { logf("mtp : envoi impossible (%d)", k); return -1; }
    p += k; n -= (size_t)k;
  }
  return 0;
}
static int mt_need(size_t n) {                   /* au moins n octets dans le tampon de reception */
  if (MT.rlen - MT.rpos >= n) return 0;
  if (MT.rpos) { memmove(MT.rb, MT.rb + MT.rpos, MT.rlen - MT.rpos); MT.rlen -= MT.rpos; MT.rpos = 0; }
  int empty = 0;
  while (MT.rlen < n) {
    size_t room = MT_RBCAP - MT.rlen;
    if (room > MT_RXMAX) room = MT_RXMAX;
    room &= ~(size_t)511;
    if (!room || MT.fin < 0) return -1;
    ssize_t k = read(MT.fin, MT.rb + MT.rlen, room);   /* rend la main au bout de 3 s sans reponse */
    if (MT.dbg) logf("mtp : lecture -> %zd (%d)", k, k < 0 ? errno : 0);
    if (k < 0 && errno == EINTR) continue;
    if (k < 0) k = 0;
    if (!k) { if (++empty > (MT.patience ? MT.patience : 7)) { logf("mtp : pas de reponse du telephone"); return -1; } continue; }
    MT.rlen += (size_t)k;
  }
  return 0;
}
typedef int (*mt_sink)(void *ctx, const unsigned char *b, size_t n);
/* une operation complete : commande, donnees recues (gardees ou passees a sink), reponse.
   Renvoie le code de reponse (0x2001 = bon) ou -1 si l'USB ne repond plus. */
static int mt_tx(uint16_t code, const uint32_t *par, int np, unsigned char **data, size_t *dlen,
                 mt_sink sink, void *ctx, long long expect) {
  if (data) *data = NULL;
  if (dlen) *dlen = 0;
  unsigned char c[32];
  uint32_t len = 12 + 4 * (uint32_t)np, tid = code == 0x1002 ? 0 : ++MT.tid;
  c[0] = len; c[1] = len >> 8; c[2] = 0; c[3] = 0;
  c[4] = 1; c[5] = 0;                            /* commande */
  c[6] = code & 0xff; c[7] = code >> 8;
  for (int i = 0; i < 4; i++) c[8 + i] = (unsigned char)(tid >> 8 * i);
  for (int k = 0; k < np; k++) for (int i = 0; i < 4; i++) c[12 + 4 * k + i] = (unsigned char)(par[k] >> 8 * i);
  if (mt_write(c, len)) return -1;
  for (;;) {
    if (mt_need(12)) return -1;
    unsigned char *h = MT.rb + MT.rpos;
    uint32_t cl = mt_u32(h);
    unsigned type = h[4] | h[5] << 8, rc = h[6] | h[7] << 8;
    MT.rpos += 12;
    if (type == 3) {                             /* reponse : fin de l'operation */
      size_t rest = cl > 12 && cl < 64 ? cl - 12 : 0;
      if (rest && mt_need(rest)) return -1;
      MT.rpos += rest;
      return (int)rc;
    }
    if (type != 2) { logf("mtp : conteneur inattendu (%u)", type); return -1; }
    long long left = cl == 0xffffffffu ? expect : (long long)cl - 12;   /* plus de 4 Go : taille connue d'avance */
    if (left < 0) left = 0;
    unsigned char *keep = NULL;
    size_t kn = 0;
    if (!sink) {
      keep = malloc((size_t)left + 1);
      if (!keep) return -1;
    }
    int err = 0;
    while (left > 0) {
      size_t have = MT.rlen - MT.rpos;
      if (!have) { if (mt_need(1)) { free(keep); return -1; } have = MT.rlen - MT.rpos; }
      size_t take = have < (unsigned long long)left ? have : (size_t)left;
      if (sink) { if (!err && sink(ctx, MT.rb + MT.rpos, take)) err = 1; }   /* on vide quand meme le flux */
      else { memcpy(keep + kn, MT.rb + MT.rpos, take); kn += take; }
      MT.rpos += take;
      left -= (long long)take;
    }
    if (err) {                                   /* lire la reponse, puis signaler l'arret */
      free(keep);
      if (mt_need(12)) return -1;
      uint32_t rl = mt_u32(MT.rb + MT.rpos);
      MT.rpos += 12;
      if (rl > 12 && rl < 64) { if (mt_need(rl - 12)) return -1; MT.rpos += rl - 12; }
      return 0x2002;
    }
    if (data) *data = keep; else free(keep);
    if (dlen) *dlen = kn;
  }
}

/* ---- recherche du telephone ---- */
static void mt_usbstr(int fd, unsigned idx, char *dst, size_t cap) {
  dst[0] = 0;
  if (!idx) return;
  unsigned char raw[256];
  struct usb_gen_descriptor gd;
  memset(&gd, 0, sizeof gd);
  memset(raw, 0, sizeof raw);
  gd.ugd_data = raw;
  gd.ugd_maxlen = sizeof raw;
  gd.ugd_string_index = (uint8_t)idx;
  gd.ugd_lang_id = 0x0409;
  if (ioctl(fd, USB_GET_STRING_DESC, &gd) || raw[0] < 2) return;
  mt_utf8(raw + 2, (raw[0] - 2) / 2u, dst, cap);
  size_t o = strlen(dst);
  while (o && dst[o - 1] == ' ') dst[--o] = 0;
}
static int mt_find(void) {
  DIR *dd = opendir("/dev");
  struct dirent *de;
  int found = 0;
  struct stat dbs;
  MT.dbg = !stat(DATA_DIR "/cache/mtpdebug", &dbs);   /* journal detaille si ce fichier existe */
  while (!found && dd && (de = readdir(dd))) {
    unsigned bus = 0, addr = 0;
    if (sscanf(de->d_name, "ugen%u.%u", &bus, &addr) != 2) continue;
    char ctl[64];
    snprintf(ctl, sizeof ctl, "/dev/usb/%u.%u.0", bus, addr);
    int fd = open(ctl, O_RDWR);
    if (fd < 0) continue;
    struct usb_device_descriptor dv;
    static unsigned char cd[4096];
    struct usb_gen_descriptor gd;
    memset(&gd, 0, sizeof gd);
    gd.ugd_data = cd;
    gd.ugd_maxlen = sizeof cd;
    if (ioctl(fd, USB_GET_DEVICE_DESC, &dv) || ioctl(fd, USB_GET_FULL_DESC, &gd)) { close(fd); continue; }
    unsigned n = gd.ugd_actlen && gd.ugd_actlen < sizeof cd ? gd.ugd_actlen : (cd[2] | cd[3] << 8);
    if (n > sizeof cd) n = sizeof cd;
    int in_if = 0, ain = -1, aout = -1, ifno = 0;
    for (unsigned o = 0; o + 2 <= n;) {
      unsigned dl = cd[o];
      if (dl < 2 || o + dl > n) break;
      if (cd[o + 1] == 4 && dl >= 9) {            /* interface : appareil photo/MTP (classe 6) ou propre « MTP » */
        if (ain >= 0 && aout >= 0) break;
        in_if = 0; ain = aout = -1; ifno = cd[o + 2];
        if (cd[o + 3] == 0 && cd[o + 5] == 6) in_if = 1;
        else if (cd[o + 3] == 0 && cd[o + 5] == 255) {
          char nm[64];
          mt_usbstr(fd, cd[o + 8], nm, sizeof nm);
          in_if = strstr(nm, "MTP") != NULL;
        }
      } else if (cd[o + 1] == 5 && dl >= 7 && in_if && (cd[o + 3] & 3) == 2) {   /* point « bulk » */
        if (cd[o + 2] & 0x80) ain = cd[o + 2]; else aout = cd[o + 2];
      }
      o += dl;
    }
    if (!in_if || ain < 0 || aout < 0) { close(fd); continue; }
    char man[64], prod[96];
    mt_usbstr(fd, dv.iManufacturer, man, sizeof man);
    mt_usbstr(fd, dv.iProduct, prod, sizeof prod);
    snprintf(MT.model, sizeof MT.model, "%s%s%s", man, man[0] && prod[0] ? " " : "", prod);
    for (char *p = MT.model; *p; p++) if (*p == '\t' || *p == '\n' || *p == '/') *p = ' ';
    if (!MT.model[0]) snprintf(MT.model, sizeof MT.model, "%04x:%04x", dv.idVendor[0] | dv.idVendor[1] << 8, dv.idProduct[0] | dv.idProduct[1] << 8);
    {                                            /* envoi par le fichier du point de sortie */
      close(fd);
      char po[64];
      snprintf(po, sizeof po, "/dev/usb/%u.%u.%d", bus, addr, aout & 15);
      MT.fout = open(po, O_WRONLY);
      int to = 5000, zero = 0, w1 = -1, w2 = -1;
      if (MT.fout >= 0) {
        w1 = ioctl(MT.fout, USB_SET_TX_TIMEOUT, &to) ? errno : 0;
        w2 = ioctl(MT.fout, USB_SET_TX_FORCE_SHORT, &zero) ? errno : 0;
      }
      if (MT.dbg || MT.fout < 0) logf("mtp : sortie %s : %d (%d) reglages %d %d", po, MT.fout, MT.fout < 0 ? errno : 0, w1, w2);
      if (MT.fout < 0) continue;
    }
    {
      char pi[64];
      snprintf(pi, sizeof pi, "/dev/usb/%u.%u.%d", bus, addr, ain & 15);
      MT.fin = open(pi, O_RDONLY);
      int one = 1, to = 3000, sz = 64 * 1024, r1 = -1, r2 = -1, r3 = -1;
      if (MT.fin >= 0) {
        r1 = ioctl(MT.fin, USB_SET_RX_SHORT_XFER, &one) ? errno : 0;
        r2 = ioctl(MT.fin, USB_SET_RX_TIMEOUT, &to) ? errno : 0;
        r3 = ioctl(MT.fin, USB_SET_RX_BUFFER_SIZE, &sz) ? errno : 0;
      }
      if (MT.dbg || MT.fin < 0) logf("mtp : entree %s : %d (%d) reglages %d %d %d", pi, MT.fin, MT.fin < 0 ? errno : 0, r1, r2, r3);
      if (MT.fin < 0) { mt_release(); continue; }
    }
    MT.bus = bus; MT.addr = addr;
    found = 1;
    logf("mtp : %s %s (points %02x/%02x, interface %d)", de->d_name, MT.model, ain, aout, ifno);
  }
  if (dd) closedir(dd);
  return found;
}
static int mt_storages(void) {
  unsigned char *d;
  size_t n;
  MT.ns = 0;
  int rc = mt_tx(0x1004, NULL, 0, &d, &n, NULL, NULL, 0);   /* GetStorageIDs */
  if (rc != 0x2001 || !d || n < 4) { free(d); logf("mtp : stockages illisibles (%x) : telephone verrouille ?", rc); return -1; }
  uint32_t cnt = mt_u32(d);
  for (uint32_t i = 0; i < cnt && 4 + 4 * i + 4 <= n && MT.ns < 8; i++) {
    uint32_t id = mt_u32(d + 4 + 4 * i);
    if (!(id & 0xffff)) continue;                 /* stockage absent (carte retiree) */
    unsigned char *si;
    size_t sn;
    char nm[64] = "";
    long long fr = -1, tot = -1;
    if (mt_tx(0x1005, &id, 1, &si, &sn, NULL, NULL, 0) == 0x2001 && si && sn >= 26) {   /* GetStorageInfo */
      tot = (long long)mt_u64(si + 6);
      fr = (long long)mt_u64(si + 14);
      mt_str(si + 26, sn - 26, nm, sizeof nm);
    }
    free(si);
    for (char *p = nm; *p; p++) if (*p == '/' || *p == '\t' || *p == '\n') *p = '-';
    if (!nm[0]) snprintf(nm, sizeof nm, "Stockage %d", MT.ns + 1);
    for (int k = 0; k < MT.ns; k++)              /* deux stockages du meme nom */
      if (!strcmp(MT.sname[k], nm)) { size_t l = strlen(nm); snprintf(nm + (l > 56 ? 56 : l), 8, " %d", MT.ns + 1); }
    MT.sid[MT.ns] = id;
    snprintf(MT.sname[MT.ns], sizeof MT.sname[0], "%s", nm);
    MT.sfree[MT.ns] = fr; MT.stotal[MT.ns] = tot;
    logf("mtp : stockage %08x « %s » (%lld Mo libres sur %lld)", id, nm, fr >> 20, tot >> 20);
    MT.ns++;
  }
  free(d);
  return MT.ns ? 0 : -1;
}
/* telephone pret (session ouverte) ; a appeler sous MT.mx */
static int mt_ready(void) {
  char ctl[64];
  struct stat st;
  snprintf(ctl, sizeof ctl, "/dev/usb/%u.%u.0", MT.bus, MT.addr);
  int same = MT.bus && !stat(ctl, &st);
  if (MT.ok && same) return 0;
  if (!same) MT.parked = 0;
  MT.parked = 0;
  if (!same && MT.ns) { logf("mtp : telephone debranche"); mt_close(); MT.bus = MT.addr = 0; }
  if (!MT.rb && !(MT.rb = malloc(MT_RBCAP))) return -1;
  if (!mt_find()) return -1;
  MT.tid = 0;
  uint32_t sess = 1;
  MT.patience = 1;                               /* juste apres l'ouverture : courte attente */
  int rc = mt_tx(0x1002, &sess, 1, NULL, NULL, NULL, NULL, 0);   /* OpenSession */
  MT.patience = 0;
  if (rc != 0x2001 && rc != 0x201e) { logf("mtp : session refusee (%x)", rc); mt_close(); return -1; }
  MT.ok = 1;
  if (!MT.ns && mt_storages()) { mt_close(); return -1; }
  return 0;
}
/* echec d'USB en cours d'operation : on repart de zero au prochain appel */
static int mt_fail(int rc) { if (rc < 0) mt_close(); return rc; }

/* ---- contenu d'un dossier (garde 30 s) ---- */
static int mt_objinfo(uint32_t h, MtpObj *o) {
  unsigned char *d;
  size_t n;
  int rc = mt_tx(0x1008, &h, 1, &d, &n, NULL, NULL, 0);   /* GetObjectInfo */
  if (rc != 0x2001 || !d || n < 53) { free(d); return rc < 0 ? -1 : 1; }
  o->h = h;
  o->dir = (d[4] | d[5] << 8) == 0x3001;
  o->size = o->dir ? -1 : (long long)mt_u32(d + 8);
  size_t k = 52, s;
  s = mt_str(d + k, n - k, o->name, sizeof o->name);
  k += s ? s : 1;
  char tmp[64];
  if (k < n) { s = mt_str(d + k, n - k, tmp, sizeof tmp); k += s ? s : 1; }   /* creation */
  o->mtime = 0;
  if (k < n && mt_str(d + k, n - k, tmp, sizeof tmp)) o->mtime = mt_date(tmp);
  free(d);
  if (!o->dir && o->size == 0xffffffffLL) {      /* plus de 4 Go : taille exacte a part */
    uint32_t p2[2] = { h, 0xdc04 };
    if (mt_tx(0x9803, p2, 2, &d, &n, NULL, NULL, 0) == 0x2001 && d && n >= 8) o->size = (long long)mt_u64(d);
    free(d);
  }
  return 0;
}
static int mt_cmp(const void *a, const void *b) { return strcasecmp(((const MtpObj *)a)->name, ((const MtpObj *)b)->name); }
static MtpDir *mt_list(int si, uint32_t parent) {
  time_t now = time(NULL);
  int v = 0;
  for (int i = 0; i < MT_NDC; i++) {
    if (MT.dc[i].o && MT.dc[i].sid == MT.sid[si] && MT.dc[i].parent == parent && now - MT.dc[i].at < 30) return &MT.dc[i];
    if (MT.dc[i].at < MT.dc[v].at) v = i;
  }
  uint32_t par[3] = { MT.sid[si], 0, parent };
  unsigned char *d;
  size_t n;
  int rc = mt_tx(0x1007, par, 3, &d, &n, NULL, NULL, 0);   /* GetObjectHandles */
  if (rc != 0x2001 || !d || n < 4) { free(d); mt_fail(rc); return NULL; }
  uint32_t cnt = mt_u32(d);
  if (cnt > (n - 4) / 4) cnt = (uint32_t)((n - 4) / 4);
  MtpObj *o = calloc(cnt ? cnt : 1, sizeof *o);
  if (!o) { free(d); return NULL; }
  for (uint32_t i = 0; i < cnt; i++) { o[i].h = mt_u32(d + 4 + 4 * i); o[i].size = -2; }
  free(d);
  if (cnt > 4 && parent != 0xffffffffu) {        /* toutes les proprietes d'un coup (bien plus rapide) */
    uint32_t pp[5] = { parent, 0, 0xffffffffu, 0, 1 };
    if (mt_tx(0x9805, pp, 5, &d, &n, NULL, NULL, 0) == 0x2001 && d && n >= 4) {
      static const unsigned char W[11] = { 0, 1, 1, 2, 2, 4, 4, 8, 8, 16, 16 };
      uint32_t ne = mt_u32(d);
      size_t k = 4;
      int last = -1;
      for (uint32_t e = 0; e < ne && k + 8 <= n; e++) {
        uint32_t h = mt_u32(d + k);
        unsigned prop = d[k + 4] | d[k + 5] << 8, ty = d[k + 6] | d[k + 7] << 8;
        k += 8;
        if (last < 0 || o[last].h != h) { last = -1; for (uint32_t i = 0; i < cnt; i++) if (o[i].h == h) { last = (int)i; break; } }
        MtpObj *t = last >= 0 ? &o[last] : NULL;
        size_t sz;
        if (ty == 0xffff) {
          char s[256];
          sz = mt_str(d + k, n - k, s, sizeof s);
          if (!sz) break;
          if (t && prop == 0xdc07) snprintf(t->name, sizeof t->name, "%s", s);
          if (t && prop == 0xdc09) t->mtime = mt_date(s);
        } else if (ty & 0x4000) {
          unsigned b = ty & 0xff;
          if (b > 10 || !W[b] || k + 4 > n) break;
          sz = 4 + (size_t)mt_u32(d + k) * W[b];
        } else {
          if (ty > 10 || !W[ty]) break;
          sz = W[ty];
          if (k + sz > n) break;
          if (t && prop == 0xdc02 && sz >= 2) t->dir = (d[k] | d[k + 1] << 8) == 0x3001;
          if (t && prop == 0xdc04) t->size = sz == 8 ? (long long)mt_u64(d + k) : (long long)mt_u32(d + k);
        }
        k += sz;
      }
    }
    free(d);
  }
  int m = 0;
  for (uint32_t i = 0; i < cnt; i++) {
    if (!o[i].name[0] || o[i].size == -2) {      /* propriete manquante : fiche complete */
      int r = mt_objinfo(o[i].h, &o[i]);
      if (r < 0) { free(o); mt_close(); return NULL; }
      if (r) continue;
    }
    if (o[i].dir) o[i].size = -1;
    for (char *p = o[i].name; *p; p++) if (*p == '/' || *p == '\n' || *p == '\t') *p = '_';
    if (o[i].name[0]) o[m++] = o[i];
  }
  qsort(o, (size_t)m, sizeof *o, mt_cmp);
  free(MT.dc[v].o);
  MT.dc[v] = (MtpDir){ MT.sid[si], parent, m, o, now };
  return &MT.dc[v];
}
/* chemin virtuel -> stockage, objet. *obj vide pour /mtp et la racine d'un stockage.
   0 trouve, -1 introuvable (telephone absent compris) ; a appeler sous MT.mx */
static int mt_resolve(const char *path, int *si, MtpObj *obj) {
  memset(obj, 0, sizeof *obj);
  obj->h = 0xffffffffu; obj->dir = 1; obj->size = -1;
  *si = -1;
  if (mt_ready()) return -1;
  const char *p = path + 4;
  if (!*p || !strcmp(p, "/")) return 0;
  p++;
  char comp[256];
  int first = 1;
  while (*p) {
    size_t l = strcspn(p, "/");
    if (!l || l >= sizeof comp) return -1;
    memcpy(comp, p, l); comp[l] = 0;
    p += l; if (*p == '/') p++;
    if (first) {
      first = 0;
      for (int i = 0; i < MT.ns; i++) if (!strcmp(MT.sname[i], comp)) *si = i;
      if (*si < 0) return -1;
      continue;
    }
    if (!obj->dir) return -1;
    MtpDir *dd = mt_list(*si, obj->h);
    if (!dd) return -1;
    int hit = -1;
    for (int i = 0; i < dd->n; i++) if (!strcmp(dd->o[i].name, comp)) { hit = i; break; }
    if (hit < 0) return -1;
    *obj = dd->o[hit];
  }
  return 0;
}

/* ---- reponses au service des dossiers ---- */
static int mt_lock(int ms) {                      /* jamais d'attente sans fin derriere une copie */
  for (int t = 0; t < ms / 10; t++) { if (!pthread_mutex_trylock(&MT.mx)) return 0; usleep(10 * 1000); }
  return -1;
}
static int mtp_query(const char *q, char **out, size_t *len) {   /* liste, ?st, ?df, ?du, ?mtp */
  size_t cap = 16384, n = 0;
  char *b = malloc(cap);
  if (!b) return -1;
  b[0] = 0;
  if (!strcmp(q, "?usbsig")) {                    /* empreinte de ce qui est branche (surveillance en direct) */
    DIR *dd = opendir("/dev");
    struct dirent *de;
    while (dd && (de = readdir(dd)) && n + 64 < cap)
      if (!strncmp(de->d_name, "ugen", 4)) n += (size_t)snprintf(b + n, cap - n, "%s ", de->d_name);
    if (dd) closedir(dd);
    int nm = getfsstat(NULL, 0, MNT_NOWAIT);
    struct statfs *fs = nm > 0 ? calloc((size_t)nm, sizeof *fs) : NULL;
    if (fs) nm = getfsstat(fs, (long)(nm * sizeof *fs), MNT_NOWAIT);
    for (int i = 0; fs && i < nm && n + 80 < cap; i++)
      if (!strncmp(fs[i].f_mntonname, "/mnt/usb", 8) || !strncmp(fs[i].f_mntonname, "/mnt/ext", 8))
        n += (size_t)snprintf(b + n, cap - n, "%s ", fs[i].f_mntonname);
      else if (!strcmp(fs[i].f_mntonname, "/mnt/disc"))   /* lecteur : un disque insere change le montage */
        n += (size_t)snprintf(b + n, cap - n, "disc:%s:%s ", fs[i].f_fstypename, fs[i].f_mntfromname);
    free(fs);
    static time_t last;                           /* telephone : nouvel essai toutes les 5 s (autorisation donnee...) */
    if (!pthread_mutex_trylock(&MT.mx)) {
      char ctl[64];
      struct stat cs;
      snprintf(ctl, sizeof ctl, "/dev/usb/%u.%u.0", MT.bus, MT.addr);
      if (MT.parked && (!MT.bus || stat(ctl, &cs))) { MT.parked = 0; mt_close(); MT.bus = MT.addr = 0; logf("mtp : telephone debranche"); }
      else if (MT.ok && time(NULL) - MT.used >= 10) { mt_release(); MT.parked = 1; }   /* au repos : rien d'ouvert sur l'USB */
      else if (!MT.parked && (MT.ok || time(NULL) - last >= 5)) { if (!MT.ok) last = time(NULL); mt_ready(); }
      pthread_mutex_unlock(&MT.mx);
    }
    n += (size_t)snprintf(b + n, cap - n, "pc=%d mtp=%d\n", pc_sig(), MT.ok || MT.parked);
    *out = b;
    *len = n;
    return 0;
  }
  if (mt_lock(8000)) { *out = b; *len = 0; return 0; }
  if (!strcmp(q, "?mtp")) {                       /* telephone branche : son nom */
    if (!mt_ready()) n = (size_t)snprintf(b, cap, "%s\n", MT.model);
  } else if (!strncmp(q, "?df ", 4)) {
    int si;
    MtpObj o;
    if (!mt_resolve(q + 4, &si, &o) && si >= 0) n = (size_t)snprintf(b, cap, "%lld %lld\n", MT.sfree[si], MT.stotal[si]);
    else n = (size_t)snprintf(b, cap, "-1 -1\n");
  } else if (!strncmp(q, "?du ", 4)) {           /* taille d'un dossier du telephone */
    int si, files = 0;
    MtpObj o;
    if (!mt_resolve(q + 4, &si, &o) && si >= 0) { long long t = mt_size(si, &o, &files); n = (size_t)snprintf(b, cap, "%lld %d\n", t, files); }
    else n = (size_t)snprintf(b, cap, "-1 -1\n");
  } else if (!strncmp(q, "?st ", 4)) {
    int si;
    MtpObj o;
    if (mt_resolve(q + 4, &si, &o)) n = (size_t)snprintf(b, cap, "-1\n");
    else n = (size_t)snprintf(b, cap, "%o %lld %lld 0 0 %u 0\n", o.dir ? 040555u : 0100444u, o.dir ? 0LL : o.size, o.mtime, o.h);
  } else {
    int si;
    MtpObj o;
    if (!mt_resolve(q, &si, &o) && o.dir) {
      if (si < 0) {
        for (int i = 0; i < MT.ns; i++) n += (size_t)snprintf(b + n, cap - n, "d %s\n", MT.sname[i]);
      } else {
        MtpDir *dd = mt_list(si, o.h);
        for (int i = 0; dd && i < dd->n; i++) {
          if (n + 300 > cap) { char *nb = realloc(b, cap *= 2); if (!nb) break; b = nb; }
          n += (size_t)snprintf(b + n, cap - n, "%c %s\n", dd->o[i].dir ? 'd' : 'f', dd->o[i].name);
        }
      }
    }
  }
  /* connexion gardee : la refermer ferait perdre au telephone la reponse suivante */
  pthread_mutex_unlock(&MT.mx);
  *out = b;
  *len = n;
  return 0;
}
/* morceau d'un fichier du telephone (visionneuses, analyse) */
static long mtp_pread(const char *path, long long off, char *buf, long want) {
  long got = -1;
  if (mt_lock(8000)) return -1;
  int si;
  MtpObj o;
  if (!mt_resolve(path, &si, &o) && !o.dir && si >= 0) {
    if (off >= o.size) got = 0;
    else {
      if (off + want > o.size) want = (long)(o.size - off);
      unsigned char *d;
      size_t n;
      int rc;
      if (off + want <= 0xffffffffLL) {
        uint32_t p[3] = { o.h, (uint32_t)off, (uint32_t)want };
        rc = mt_tx(0x101b, p, 3, &d, &n, NULL, NULL, 0);     /* GetPartialObject */
      } else {
        uint32_t p[4] = { o.h, (uint32_t)off, (uint32_t)(off >> 32), (uint32_t)want };
        rc = mt_tx(0x95c1, p, 4, &d, &n, NULL, NULL, 0);     /* GetPartialObject64 (Android) */
      }
      if (rc == 0x2001 && d) { if ((long)n > want) n = (size_t)want; memcpy(buf, d, n); got = (long)n; }
      else logf("mtp : lecture de %s refusee (%x)", path, rc);
      free(d);
      mt_fail(rc);
    }
  }
  /* connexion gardee (voir mtp_query) */
  pthread_mutex_unlock(&MT.mx);
  return got;
}

/* ---- copie vers la console (operation « copy » avec une source /mtp) ---- */
typedef struct { int fd; int err; } MtSinkCtx;
static int mt_sink_file(void *ctx, const unsigned char *b, size_t n) {
  MtSinkCtx *c = ctx;
  for (size_t w = 0; w < n;) {
    ssize_t k = write(c->fd, b + w, n - w);
    if (k <= 0) { c->err = 1; return -1; }
    w += (size_t)k;
  }
  XP.done += (long long)n;
  if (time(NULL) != xp_last) { xp_last = time(NULL); xp_write("encours"); }
  if (xp_cancelled()) { c->err = 2; return -1; }
  return 0;
}
static long long mt_size(int si, const MtpObj *o, int *files) {   /* sous MT.mx */
  if (!o->dir) { (*files)++; return o->size > 0 ? o->size : 0; }
  MtpDir *dd = mt_list(si, o->h);
  if (!dd) return 0;
  int n = dd->n;
  MtpObj *copy = malloc(sizeof *copy * (n ? n : 1));
  if (!copy) return 0;
  memcpy(copy, dd->o, sizeof *copy * n);         /* le cache peut etre recycle pendant la descente */
  long long t = 0;
  for (int i = 0; i < n; i++) t += mt_size(si, &copy[i], files);
  free(copy);
  return t;
}
static int mt_copy(int si, const MtpObj *o, const char *dst) {   /* 0, -1 erreur, -2 annule ; sous MT.mx */
  if (!o->dir) {
    int fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return -1;
    snprintf(XP.file, sizeof XP.file, "%s", o->name);
    MtSinkCtx c = { fd, 0 };
    uint32_t h = o->h;
    int rc = mt_tx(0x1009, &h, 1, NULL, NULL, mt_sink_file, &c, o->size);   /* GetObject */
    if (close(fd)) c.err = c.err ? c.err : 1;
    if (rc != 0x2001 || c.err) {
      remove(dst);
      if (rc < 0) mt_close();
      if (c.err == 2) return -2;
      logf("mtp : copie de %s impossible (%x)", o->name, rc);
      return -1;
    }
    if (o->mtime > 0) { struct timeval tv[2] = { { (time_t)o->mtime, 0 }, { (time_t)o->mtime, 0 } }; utimes(dst, tv); }
    XP.files++;
    return 0;
  }
  if (mkdir(dst, 0777) && errno != EEXIST) return -1;
  MtpDir *dd = mt_list(si, o->h);
  if (!dd) return -1;
  int n = dd->n;
  MtpObj *copy = malloc(sizeof *copy * (n ? n : 1));
  if (!copy) return -1;
  memcpy(copy, dd->o, sizeof *copy * n);
  int rc = 0;
  for (int i = 0; i < n && !rc; i++) {
    char b[1100];
    snprintf(b, sizeof b, "%s/%s", dst, copy[i].name);
    rc = mt_copy(si, &copy[i], b);
  }
  free(copy);
  return rc;
}
static void mtp_job_copy(const char *src, const char *dst_dir, const char *dst, int move) {   /* telephone -> console */
  if (mt_lock(60000)) { xp_write("erreur:telephone occupe"); return; }
  int si;
  MtpObj o;
  struct stat st;
  if (mt_resolve(src, &si, &o) || si < 0 || o.h == 0xffffffffu) {
    xp_write(!MT.ok ? "erreur:telephone debranche ou verrouille" : "erreur:introuvable");
  } else if (!lstat(dst, &st)) xp_write("erreur:existe deja a destination");
  else {
    char m[1024];
    snprintf(m, sizeof m, "%s", dst_dir);
    for (char *q = m + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(m, 0777); *q = '/'; }
    mkdir(m, 0777);
    int files = 0;
    XP.total = mt_size(si, &o, &files);
    struct statvfs v;
    if (!statvfs(dst_dir, &v) && (long long)v.f_bavail * (long long)v.f_frsize < XP.total) xp_write("erreur:pas assez de place");
    else {
      logf("mtp : copie %s -> %s (%lld octets, %d fichiers)", src, dst, XP.total, files);
      xp_write("encours");
      int rc = mt_copy(si, &o, dst);
      if (rc == -2) { xp_delete(dst); xp_write("annule"); logf("annule"); }
      else if (rc) { xp_delete(dst); xp_write("erreur:copie impossible (telephone debranche ou verrouille ?)"); }
      else {
        if (move) {                              /* deplacer : l'original est retire du telephone apres la copie */
          snprintf(XP.file, sizeof XP.file, "%s", o.name);
          xp_write("suppression");
          uint32_t dp[2] = { o.h, 0 };
          int dr = mt_tx(0x100b, dp, 2, NULL, NULL, NULL, NULL, 0);
          for (int i = 0; i < MT_NDC; i++) MT.dc[i].at = 0;
          mt_fail(dr);
          if (dr != 0x2001) { xp_write("erreur:copie faite, original pas entierement supprime"); pthread_mutex_unlock(&MT.mx); return; }
        }
        xp_write("fini"); logf("termine (%lld octets, %ld s)", XP.done, (long)(time(NULL) - XP.t0));
      }
    }
  }
  /* connexion gardee (voir mtp_query) */
  pthread_mutex_unlock(&MT.mx);
}

/* ===== ecriture vers le telephone : envoi, dossier, renommer, supprimer ===== */
static void mt_dirty(void) { for (int i = 0; i < MT_NDC; i++) MT.dc[i].at = 0; }   /* listes a relire */
/* chaine PTP depuis de l'UTF-8 ; renvoie la taille ecrite */
static size_t mt_put_str(unsigned char *p, const char *s) {
  size_t n = 0;
  unsigned char *q = p + 1;
  const unsigned char *u = (const unsigned char *)s;
  while (*u && n < 250) {
    unsigned ch = *u++;
    if (ch >= 0xf0 && u[0] && u[1] && u[2]) { ch = (ch & 7) << 18 | (u[0] & 63) << 12 | (u[1] & 63) << 6 | (u[2] & 63); u += 3; }
    else if (ch >= 0xe0 && u[0] && u[1]) { ch = (ch & 15) << 12 | (u[0] & 63) << 6 | (u[1] & 63); u += 2; }
    else if (ch >= 0xc0 && u[0]) { ch = (ch & 31) << 6 | (u[0] & 63); u += 1; }
    if (ch >= 0x10000) {
      ch -= 0x10000;
      unsigned hi = 0xd800 + (ch >> 10), lo = 0xdc00 + (ch & 0x3ff);
      *q++ = hi & 0xff; *q++ = hi >> 8; *q++ = lo & 0xff; *q++ = lo >> 8; n += 2;
    } else { *q++ = ch & 0xff; *q++ = ch >> 8; n++; }
  }
  *q++ = 0; *q++ = 0; n++;
  p[0] = (unsigned char)n;
  return 1 + 2 * n;
}
static void mt_le(unsigned char *p, uint64_t v, int n) { for (int i = 0; i < n; i++) p[i] = (unsigned char)(v >> 8 * i); }
typedef int (*mt_src)(void *ctx, unsigned char *b, size_t n);   /* remplit exactement n octets */
/* operation avec donnees envoyees : commande, conteneur de donnees (head puis src), reponse.
   rpar recoit jusqu'a 3 parametres de la reponse. Renvoie le code de reponse ou -1. */
static int mt_tx_out(uint16_t code, const uint32_t *par, int np, const unsigned char *head, size_t headn,
                     long long srcn, mt_src src, void *ctx, uint32_t *rpar) {
  unsigned char c[32];
  uint32_t len = 12 + 4 * (uint32_t)np, tid = ++MT.tid;
  mt_le(c, len, 4); mt_le(c + 4, 1, 2); mt_le(c + 6, code, 2); mt_le(c + 8, tid, 4);
  for (int k = 0; k < np; k++) mt_le(c + 12 + 4 * k, par[k], 4);
  if (mt_write(c, len)) return -1;
  static unsigned char *ob;
  if (!ob && !(ob = malloc(MT_OUTCHUNK))) return -1;
  long long total = 12 + (long long)headn + srcn, sent = 0;
  mt_le(ob, total > 0xffffffffLL ? 0xffffffffu : (uint32_t)total, 4);
  mt_le(ob + 4, 2, 2); mt_le(ob + 6, code, 2); mt_le(ob + 8, tid, 4);
  size_t fill = 12, hpos = 0;
  long long spos = 0;
  int err = 0;
  while (sent < total) {
    while (fill < MT_OUTCHUNK && hpos < headn) ob[fill++] = head[hpos++];
    if (fill < MT_OUTCHUNK && spos < srcn) {
      size_t take = MT_OUTCHUNK - fill;
      if ((long long)take > srcn - spos) take = (size_t)(srcn - spos);
      if (src(ctx, ob + fill, take)) { err = 1; memset(ob + fill, 0, take); }   /* le flux doit aller au bout */
      fill += take; spos += (long long)take;
    }
    int w = mt_write(ob, fill);
    if (w) return -1;
    sent += (long long)fill;
    fill = 0;
  }
  if (mt_need(12)) return -1;
  unsigned char *h = MT.rb + MT.rpos;
  uint32_t cl = mt_u32(h);
  unsigned type = h[4] | h[5] << 8, rc = h[6] | h[7] << 8;
  MT.rpos += 12;
  if (type != 3) { logf("mtp : reponse attendue, conteneur %u", type); return -1; }
  size_t rest = cl > 12 && cl < 64 ? cl - 12 : 0;
  if (rest && mt_need(rest)) return -1;
  for (size_t i = 0; rpar && i < 3; i++) rpar[i] = 4 * i + 4 <= rest ? mt_u32(MT.rb + MT.rpos + 4 * i) : 0;
  MT.rpos += rest;
  return err ? 0x2002 : (int)rc;
}
/* fiche d'un nouvel element (ObjectInfo) */
static size_t mt_objinfo_out(unsigned char *d, uint32_t sid, uint32_t parent, int dir, long long size, const char *name) {
  memset(d, 0, 52);
  mt_le(d, sid, 4);
  mt_le(d + 4, dir ? 0x3001 : 0x3000, 2);
  mt_le(d + 8, dir ? 0 : size > 0xffffffffLL ? 0xffffffffu : (uint32_t)size, 4);
  mt_le(d + 38, parent, 4);
  mt_le(d + 42, dir ? 1 : 0, 2);                  /* dossier ordinaire */
  size_t k = 52;
  k += mt_put_str(d + k, name);
  d[k++] = 0; d[k++] = 0; d[k++] = 0;            /* dates de creation, de modification, mots-cles : vides */
  return k;
}
static int mt_newobj(int si, uint32_t parent, int dir, long long size, const char *name, uint32_t *h) {
  unsigned char info[700];
  size_t n = mt_objinfo_out(info, MT.sid[si], parent, dir, size, name);
  uint32_t par[2] = { MT.sid[si], parent }, rp[3];
  int rc = mt_tx_out(0x100c, par, 2, info, n, 0, NULL, NULL, rp);   /* SendObjectInfo */
  if (rc == 0x2001) *h = rp[2];
  else logf("mtp : creation de %s refusee (%x)", name, rc);
  return rc;
}
typedef struct { int fd; int err; } MtSrcCtx;
static int mt_src_file(void *ctx, unsigned char *b, size_t n) {
  MtSrcCtx *c = ctx;
  size_t got = 0;
  while (got < n) {
    ssize_t k = read(c->fd, b + got, n - got);
    if (k <= 0) { c->err = 1; return -1; }
    got += (size_t)k;
  }
  XP.done += (long long)n;
  if (time(NULL) != xp_last) { xp_last = time(NULL); xp_write("encours"); }
  if (!c->err && xp_cancelled()) c->err = 2;     /* on finit l'envoi en cours, puis on s'arrete */
  return 0;
}
static int mt_name_taken(int si, uint32_t parent, const char *name) {
  MtpDir *dd = mt_list(si, parent);
  for (int i = 0; dd && i < dd->n; i++) if (!strcasecmp(dd->o[i].name, name)) return 1;
  return 0;
}
/* envoi d'un fichier ou d'un dossier de la console vers le telephone ; 0, -1, -2 annule */
static int mt_up(int si, uint32_t parent, const char *src, const char *name) {
  struct stat st;
  if (lstat(src, &st)) return -1;
  uint32_t h = 0;
  if (S_ISDIR(st.st_mode)) {
    if (mt_newobj(si, parent, 1, 0, name, &h) != 0x2001) return -1;
    DIR *d = opendir(src);
    if (!d) return -1;
    struct dirent *e;
    int rc = 0;
    while (!rc && (e = readdir(d))) {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
      char c[1100];
      snprintf(c, sizeof c, "%s/%s", src, e->d_name);
      rc = mt_up(si, h, c, e->d_name);
    }
    closedir(d);
    return rc;
  }
  if (!S_ISREG(st.st_mode)) return 0;            /* liens, peripheriques : ignores */
  int fd = open(src, O_RDONLY);
  if (fd < 0) return -1;
  snprintf(XP.file, sizeof XP.file, "%s", name);
  int rc = mt_newobj(si, parent, 0, st.st_size, name, &h);
  if (rc != 0x2001) { close(fd); return -1; }
  MtSrcCtx c = { fd, 0 };
  rc = mt_tx_out(0x100d, NULL, 0, NULL, 0, st.st_size, mt_src_file, &c, NULL);   /* SendObject */
  close(fd);
  if (rc != 0x2001 || c.err) {
    uint32_t dp[2] = { h, 0 };
    if (rc >= 0) mt_tx(0x100b, dp, 2, NULL, NULL, NULL, NULL, 0);   /* pas de fichier a moitie envoye */
    if (c.err == 2) return -2;
    logf("mtp : envoi de %s impossible (%x)", name, rc);
    return -1;
  }
  XP.files++;
  return 0;
}
static int mt_delete_obj(uint32_t h) {
  uint32_t dp[2] = { h, 0 };
  return mt_tx(0x100b, dp, 2, NULL, NULL, NULL, NULL, 0);   /* DeleteObject (un dossier part avec son contenu) */
}
/* toutes les operations dont la source ou la destination est sur le telephone */
static void mtp_job(const char *op, const char *src, const char *dst_dir, const char *dst, const char *newname) {
  int from = mt_is(src), to = mt_is(dst_dir);
  int known = !strcmp(op, "copy") || !strcmp(op, "move") || !strcmp(op, "delete") || !strcmp(op, "rename") || !strcmp(op, "mkdir");
  if (!known || (from && to && (!strcmp(op, "copy") || !strcmp(op, "move")))) {
    xp_write("erreur:operation impossible sur le telephone");
    logf("refuse : %s %s -> %s (telephone)", op, src, dst_dir);
    return;
  }
  if (from && !to && !strcmp(op, "copy")) { mtp_job_copy(src, dst_dir, dst, 0); return; }
  if (from && !to && !strcmp(op, "move")) { mtp_job_copy(src, dst_dir, dst, 1); return; }
  if (mt_lock(60000)) { xp_write("erreur:telephone occupe"); return; }
  int si;
  MtpObj o;
  if (!strcmp(op, "delete") || !strcmp(op, "rename")) {
    if (mt_resolve(src, &si, &o) || si < 0) xp_write(!MT.ok ? "erreur:telephone debranche ou verrouille" : "erreur:introuvable");
    else if (o.h == 0xffffffffu) xp_write("erreur:dossier essentiel");   /* un stockage entier */
    else if (!strcmp(op, "delete")) {
      snprintf(XP.file, sizeof XP.file, "%s", o.name);
      xp_write("encours");
      int rc = mt_delete_obj(o.h);
      mt_dirty();
      logf("mtp : suppression de %s (%x)", src, rc);
      mt_fail(rc);
      xp_write(rc == 0x2001 ? "fini" : "erreur:suppression refusee par le telephone");
    } else {
      char par[1024];
      snprintf(par, sizeof par, "%s", src);
      char *sl = strrchr(par, '/');
      if (sl) *sl = 0;
      int psi;
      MtpObj po;
      if (!newname[0] || strchr(newname, '/')) xp_write("erreur:nom invalide");
      else if (!mt_resolve(par, &psi, &po) && mt_name_taken(si, po.h, newname)) xp_write("erreur:existe deja a destination");
      else {
        unsigned char s[600];
        size_t n = mt_put_str(s, newname);
        uint32_t pp[2] = { o.h, 0xdc07 };
        int rc = mt_tx_out(0x9804, pp, 2, s, n, 0, NULL, NULL, NULL);   /* SetObjectPropValue : nom */
        mt_dirty();
        logf("mtp : renommer %s en %s (%x)", src, newname, rc);
        mt_fail(rc);
        xp_write(rc == 0x2001 ? "fini" : "erreur:renommage impossible");
      }
    }
  } else {                                        /* copy, move, mkdir : vers le telephone */
    struct stat st;
    const char *name = !strcmp(op, "mkdir") ? newname : (strrchr(dst, '/') ? strrchr(dst, '/') + 1 : dst);
    if (mt_resolve(dst_dir, &si, &o) || si < 0 || !o.dir) xp_write(!MT.ok ? "erreur:telephone debranche ou verrouille" : "erreur:introuvable");
    else if (!name[0] || strchr(name, '/')) xp_write("erreur:nom invalide");
    else if (mt_name_taken(si, o.h, name)) xp_write("erreur:existe deja a destination");
    else if (!strcmp(op, "mkdir")) {
      uint32_t h;
      int rc = mt_newobj(si, o.h, 1, 0, name, &h);
      mt_dirty();
      mt_fail(rc);
      xp_write(rc == 0x2001 ? "fini" : "erreur:creation impossible");
    } else if (lstat(src, &st) || !xp_allowed(src)) xp_write("erreur:introuvable");
    else if (!strcmp(op, "move") && xp_critical(src)) xp_write("erreur:dossier essentiel de la console, operation refusee");
    else {
      int files = 0;
      XP.total = xp_size(src, &files);
      if (MT.sfree[si] >= 0 && MT.sfree[si] < XP.total) xp_write("erreur:pas assez de place");
      else {
        logf("mtp : envoi %s -> %s/%s (%lld octets, %d fichiers)", src, dst_dir, name, XP.total, files);
        xp_write("encours");
        int rc = mt_up(si, o.h, src, name);
        mt_dirty();
        if (!rc) {
          MT.sfree[si] -= XP.total;
          if (!strcmp(op, "move")) { snprintf(XP.file, sizeof XP.file, "%s", name); xp_write("suppression"); xp_delete(src); }
          xp_write("fini");
          logf("termine (%lld octets, %ld s)", XP.done, (long)(time(NULL) - XP.t0));
        } else {
          MtpObj left;                           /* rien de garde a moitie sur le telephone */
          char lp[1100];
          int lsi;
          snprintf(lp, sizeof lp, "%s/%s", dst_dir, name);
          if (MT.ok && !mt_resolve(lp, &lsi, &left) && left.h != 0xffffffffu) { mt_delete_obj(left.h); mt_dirty(); }
          if (rc == -2) { xp_write("annule"); logf("annule"); }
          else xp_write("erreur:envoi vers le telephone impossible (debranche, verrouille ou plein ?)");
        }
      }
    }
  }
  pthread_mutex_unlock(&MT.mx);
}
