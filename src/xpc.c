/* XPLORER + - (c) 2026 cedsaill */
/* ===== PC Windows sur le reseau local (« XPLORER PC ») =====
   Sur le PC, l'utilisateur lance lui-meme pc/XPLORER PC.cmd : un petit serveur qui annonce sa
   presence (UDP 5061, toutes les 2 s) et sert les disques du PC en TCP (port annonce).
   Securite : aucune adresse ni cle dans l'application. La premiere ouverture de « PC » demande
   l'association : il faut taper OUI dans la fenetre du PC, qui donne alors une cle aleatoire
   (256 bits) gardee dans DATA_DIR/pc.cle, une par PC (chaque PC s'annonce avec un
   identifiant aleatoire). Une cle refusee est oubliee : l'association est redemandee. Le PC refuse toute demande sans cle acceptee et
   n'ecoute que le reseau local.
   Chemins virtuels : /pc (les disques), /pc/C:/Users/...
   Protocole : une connexion par demande, ligne « cle\tCOMMANDE\targ1\targ2\targ3\n »,
   reponse « OK ... » ou « ERR raison », puis les donnees.
   Inclus dans bootstrap.c (avant xmtp.c). */

#define PC_BEACON 5061
#define PC_KEYF DATA_DIR "/pc.cle"
#define PC_CHUNK (1 << 20)
#define PC_MAX 8                                  /* PC associes gardes (une cle par PC) */

/* chaque PC a un identifiant aleatoire (dans son annonce) et sa propre cle */
static struct {
  pthread_mutex_t mx, pair;
  int udp, loaded, n;
  uint32_t bip; int bport; time_t seen;         /* derniere annonce retenue */
  char bid[40];                                 /* identifiant du PC annonce */
  struct { char id[40], key[80], name[64]; } e[PC_MAX];
} PC = { .mx = PTHREAD_MUTEX_INITIALIZER, .pair = PTHREAD_MUTEX_INITIALIZER, .udp = -1 };

static int pc_is(const char *p) { return !strncmp(p, "/pc", 3) && (p[3] == '/' || !p[3]); }
static const char *pc_path(const char *v) {      /* "/pc/C:/x" -> "C:/x", "/pc" -> "" */
  v += 3;
  while (*v == '/') v++;
  return v;
}

static void pc_load(void) {                       /* sous PC.mx ; lignes « identifiant cle nom » */
  if (PC.loaded) return;
  PC.loaded = 1;
  FILE *f = fopen(PC_KEYF, "r");
  if (!f) return;
  char l[256];
  while (PC.n < PC_MAX && fgets(l, sizeof l, f)) {
    char id[40] = "", k[80] = "", nm[64] = "";
    if (sscanf(l, "%39s %79s %63[^\n]", id, k, nm) < 2 || strlen(k) != 64 || strlen(id) < 8) continue;
    if (strspn(id, "0123456789abcdef") != strlen(id)) continue;   /* ancien format : a refaire */
    snprintf(PC.e[PC.n].id, sizeof PC.e[0].id, "%s", id);
    snprintf(PC.e[PC.n].key, sizeof PC.e[0].key, "%s", k);
    snprintf(PC.e[PC.n].name, sizeof PC.e[0].name, "%s", nm[0] ? nm : "PC");
    PC.n++;
  }
  fclose(f);
}
static void pc_save(void) {                       /* sous PC.mx */
  FILE *f = fopen(PC_KEYF ".tmp", "w");
  if (!f) return;
  for (int i = 0; i < PC.n; i++) fprintf(f, "%s %s %s\n", PC.e[i].id, PC.e[i].key, PC.e[i].name);
  fclose(f);
  chmod(PC_KEYF ".tmp", 0600);
  rename(PC_KEYF ".tmp", PC_KEYF);
}
static int pc_find(const char *id) {              /* sous PC.mx */
  for (int i = 0; i < PC.n; i++) if (!strcmp(PC.e[i].id, id)) return i;
  return -1;
}
static void pc_forget(const char *id) {           /* cle refusee par ce PC : association a refaire */
  int i = pc_find(id);
  if (i < 0) return;
  PC.e[i] = PC.e[--PC.n];
  pc_save();
}
static int pc_online(void) { return PC.seen && time(NULL) - PC.seen < 8; }   /* sous PC.mx */
static int pc_cur(void) { return pc_online() ? pc_find(PC.bid) : -1; }      /* sous PC.mx */
static void pc_poll(void) {                       /* lit les annonces recues ; sous PC.mx */
  if (PC.udp < 0) {
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    if (u < 0) return;
    int one = 1;
    setsockopt(u, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(u, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_port = htons(PC_BEACON);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(u, (struct sockaddr *)&a, sizeof a)) { close(u); return; }
    fcntl(u, F_SETFL, fcntl(u, F_GETFL) | O_NONBLOCK);
    PC.udp = u;
  }
  for (int i = 0; i < 64; i++) {
    char b[96];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t r = recvfrom(PC.udp, b, sizeof b - 1, 0, (struct sockaddr *)&from, &fl);
    if (r <= 0) break;
    b[r] = 0;
    int port = 0;
    char id[40] = "";
    if (sscanf(b, "XPLORERPC 1 %d %39s", &port, id) == 2 && port > 0 && port < 65536 &&
        strlen(id) >= 8 && strspn(id, "0123456789abcdef") == strlen(id)) {
      uint32_t ip = ntohl(from.sin_addr.s_addr);
      /* plusieurs PC allumes : on reste sur le meme, un PC associe passe avant un inconnu */
      int same = !strcmp(id, PC.bid), known = pc_find(id) >= 0, curk = pc_cur() >= 0;
      if (same || !pc_online() || (known && !curk)) {
        PC.bip = ip; PC.bport = port; PC.seen = time(NULL);
        snprintf(PC.bid, sizeof PC.bid, "%s", id);
      }
    }
  }
}

static int pc_connect(uint32_t ip, int port, int tmo) {
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) return -1;
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_len = sizeof a;
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  a.sin_addr.s_addr = htonl(ip);
  int fl = fcntl(s, F_GETFL);
  fcntl(s, F_SETFL, fl | O_NONBLOCK);              /* PC eteint : pas d'attente de plus de 3 s */
  if (connect(s, (struct sockaddr *)&a, sizeof a)) {
    if (errno != EINPROGRESS) { close(s); return -1; }
    fd_set w;
    FD_ZERO(&w);
    FD_SET(s, &w);
    struct timeval ct = { 3, 0 };
    int e = 0;
    socklen_t el = sizeof e;
    if (select(s + 1, NULL, &w, NULL, &ct) <= 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el) || e) { close(s); return -1; }
  }
  fcntl(s, F_SETFL, fl);
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  struct timeval tv = { tmo, 0 };
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  return s;
}
static int pc_send(int s, const void *b, size_t n) {
  const char *p = b;
  while (n) {
    ssize_t k = send(s, p, n, 0);
    if (k <= 0) return -1;
    p += k; n -= (size_t)k;
  }
  return 0;
}
static int pc_line(int s, char *line, size_t cap) {   /* une ligne de reponse, sans le \n */
  size_t n = 0;
  while (n + 1 < cap) {
    char ch;
    if (recv(s, &ch, 1, 0) != 1) { line[n] = 0; return -1; }
    if (ch == '\n') break;
    line[n++] = ch;
  }
  line[n] = 0;
  return 0;
}
static int pc_readn(int s, char *b, size_t n) {
  while (n) {
    ssize_t k = recv(s, b, n, 0);
    if (k <= 0) return -1;
    b += k; n -= (size_t)k;
  }
  return 0;
}
static int pc_readall(int s, char **out, size_t *len) {
  size_t cap = 16384, n = 0;
  char *b = malloc(cap);
  if (!b) return -1;
  for (;;) {
    if (n + 4096 > cap) { char *nb = realloc(b, cap *= 2); if (!nb) { free(b); return -1; } b = nb; }
    ssize_t k = recv(s, b + n, cap - n - 1, 0);
    if (k < 0) { free(b); return -1; }
    if (!k) break;
    n += (size_t)k;
  }
  b[n] = 0;
  *out = b;
  *len = n;
  return 0;
}
/* envoie une demande au PC annonce ; renvoie la connexion apres une reponse « OK » (ligne dans
   line), sinon -1 */
static int pc_req(const char *cmd, const char *a1, const char *a2, const char *a3, int tmo, char *line, size_t cap) {
  char key[80] = "", id[40] = "";
  uint32_t ip = 0;
  int port = 0;
  line[0] = 0;
  pthread_mutex_lock(&PC.mx);
  pc_load();
  pc_poll();
  int c = pc_cur();
  if (c >= 0) {
    snprintf(key, sizeof key, "%s", PC.e[c].key);
    snprintf(id, sizeof id, "%s", PC.bid);
    ip = PC.bip; port = PC.bport;
  }
  pthread_mutex_unlock(&PC.mx);
  if (!key[0]) { snprintf(line, cap, "ERR pc"); return -1; }
  int s = pc_connect(ip, port, tmo);
  if (s < 0) { snprintf(line, cap, "ERR pc"); return -1; }
  size_t rl = strlen(key) + strlen(cmd) + strlen(a1) + strlen(a2) + strlen(a3) + 8;
  char *rq = malloc(rl);
  if (!rq) { close(s); return -1; }
  int n = snprintf(rq, rl, "%s\t%s\t%s\t%s\t%s\n", key, cmd, a1, a2, a3);
  int bad = pc_send(s, rq, (size_t)n) || pc_line(s, line, cap) || strncmp(line, "OK", 2);
  free(rq);
  if (bad) {
    if (!line[0]) snprintf(line, cap, "ERR pc");
    if (!strcmp(line, "ERR cle")) {              /* retiree sur le PC : l'association sera redemandee */
      logf("pc : la cle n'est plus acceptee par ce PC, association a refaire");
      pthread_mutex_lock(&PC.mx);
      pc_forget(id);
      pthread_mutex_unlock(&PC.mx);
    }
    close(s);
    return -1;
  }
  return s;
}
static int pc_simple(const char *cmd, const char *a1, const char *a2, char *line, size_t cap) {
  int s = pc_req(cmd, a1, a2, "", 120, line, cap);
  if (s < 0) return -1;
  close(s);
  return 0;
}

/* association avec le PC annonce : il faut taper OUI sur le PC (au plus 60 s) */
static int pc_pair(void) {
  if (pthread_mutex_trylock(&PC.pair)) return -1;  /* deja en cours */
  pthread_mutex_lock(&PC.mx);
  pc_load();
  pc_poll();
  uint32_t ip = PC.bip;
  int port = PC.bport, on = pc_online();
  char id[40];
  snprintf(id, sizeof id, "%s", PC.bid);
  pthread_mutex_unlock(&PC.mx);
  int rc = -1;
  if (on) {
    int s = pc_connect(ip, port, 60);
    char line[256];
    if (s >= 0) {
      logf("pc : association demandee, en attente de OUI sur le PC");
      if (!pc_send(s, "-\tPAIR\t\t\t\n", 10) && !pc_line(s, line, sizeof line)) {
        char k[80] = "", n[64] = "";
        if (sscanf(line, "OK %79s %63s", k, n) >= 1 && strlen(k) == 64) {
          pthread_mutex_lock(&PC.mx);
          int i = pc_find(id);
          if (i < 0 && PC.n < PC_MAX) i = PC.n++;
          if (i < 0) { PC.e[0] = PC.e[--PC.n]; i = PC.n++; }   /* plein : le plus ancien laisse sa place */
          snprintf(PC.e[i].id, sizeof PC.e[0].id, "%s", id);
          snprintf(PC.e[i].key, sizeof PC.e[0].key, "%s", k);
          snprintf(PC.e[i].name, sizeof PC.e[0].name, "%s", n[0] ? n : "PC");
          pc_save();
          pthread_mutex_unlock(&PC.mx);
          logf("pc : associe a %s", n[0] ? n : "PC");
          rc = 0;
        } else logf("pc : association refusee sur le PC");
      }
      close(s);
    }
  }
  pthread_mutex_unlock(&PC.pair);
  return rc;
}

/* etat pour la surveillance : 0 rien, 1 PC visible pas associe, 2 PC associe et allume */
static int pc_sig(void) {
  pthread_mutex_lock(&PC.mx);
  pc_load();
  pc_poll();
  int r = !pc_online() ? 0 : pc_cur() >= 0 ? 2 : 1;
  pthread_mutex_unlock(&PC.mx);
  return r;
}

/* ---- reponses au service des dossiers : liste, ?pc, ?st, ?df, ?du ---- */
static int pc_query(const char *q, char **out, size_t *len) {
  size_t cap = 16384, n = 0;
  char *b = malloc(cap);
  if (!b) return -1;
  b[0] = 0;
  char line[512];
  if (!strcmp(q, "?pc")) {                        /* nom du PC, « ? » s'il reste a l'associer */
    pthread_mutex_lock(&PC.mx);
    pc_load();
    int fresh = PC.udp < 0;                       /* premiere ecoute : l'annonce arrive toutes les 2 s */
    pc_poll();
    for (int i = 0; fresh && i < 25 && !pc_online(); i++) {
      pthread_mutex_unlock(&PC.mx);
      usleep(100 * 1000);
      pthread_mutex_lock(&PC.mx);
      pc_poll();
    }
    if (pc_online()) { int c = pc_cur(); n = (size_t)snprintf(b, cap, "%s\n", c >= 0 ? PC.e[c].name : "?"); }
    pthread_mutex_unlock(&PC.mx);
  } else if (!strncmp(q, "?df ", 4)) {
    long long f = -1, t = -1;
    const char *p = pc_path(q + 4);
    int s = p[0] ? pc_req("DF", p, "", "", 10, line, sizeof line) : -1;
    if (s >= 0) { sscanf(line + 2, "%lld %lld", &f, &t); close(s); }
    n = (size_t)snprintf(b, cap, "%lld %lld\n", f, t);
  } else if (!strncmp(q, "?du ", 4)) {
    long long t = -1;
    int files = -1;
    const char *p = pc_path(q + 4);
    int s = p[0] ? pc_req("DU", p, "", "", 120, line, sizeof line) : -1;
    if (s >= 0) { sscanf(line + 2, "%lld %d", &t, &files); close(s); }
    n = (size_t)snprintf(b, cap, "%lld %d\n", t, files);
  } else if (!strncmp(q, "?st ", 4)) {
    const char *p = pc_path(q + 4);
    char k = 0;
    long long sz = 0, mt = 0;
    if (!p[0]) n = (size_t)snprintf(b, cap, "40555 0 0 0 0 0 0\n");
    else {
      int s = pc_req("STAT", p, "", "", 10, line, sizeof line);
      if (s >= 0) { sscanf(line + 2, " %c %lld %lld", &k, &sz, &mt); close(s); }
      if (k == 'd') n = (size_t)snprintf(b, cap, "40755 0 %lld 0 0 0 0\n", mt);
      else if (k == 'f') n = (size_t)snprintf(b, cap, "100644 %lld %lld 0 0 0 0\n", sz, mt);
      else n = (size_t)snprintf(b, cap, "-1\n");
    }
  } else {                                        /* contenu d'un dossier */
    pthread_mutex_lock(&PC.mx);
    pc_load();
    pc_poll();
    int has = pc_cur() >= 0;
    pthread_mutex_unlock(&PC.mx);
    if (!has) pc_pair();                          /* premiere ouverture : OUI a taper sur le PC */
    int s = pc_req("LIST", pc_path(q), "", "", 30, line, sizeof line);
    if (s >= 0) {
      char *t;
      size_t tl;
      if (!pc_readall(s, &t, &tl)) { free(b); b = t; n = tl; }
      close(s);
    }
  }
  *out = b;
  *len = n;
  return 0;
}
static long pc_pread(const char *path, long long off, char *buf, long want) {
  char line[128], a2[32], a3[32];
  snprintf(a2, sizeof a2, "%lld", off);
  snprintf(a3, sizeof a3, "%ld", want);
  int s = pc_req("READ", pc_path(path), a2, a3, 30, line, sizeof line);
  if (s < 0) return -1;
  long got = atol(line + 3);
  if (got < 0 || got > want || pc_readn(s, buf, (size_t)got)) got = -1;
  close(s);
  return got;
}

/* ---- copies ---- */
static char *pc_buf(void) { static char *b; if (!b) b = malloc(PC_CHUNK); return b; }
static void pc_progress(long long n) {
  XP.done += n;
  if (time(NULL) != xp_last) { xp_last = time(NULL); xp_write("encours"); }
}
static int pc_get(const char *pp, const char *dst, const char *name) {   /* 0, -1, -2 annule */
  char line[256];
  char *buf = pc_buf();
  if (!buf) return -1;
  int s = pc_req("GET", pp, "", "", 60, line, sizeof line);
  if (s < 0) { logf("pc : lecture de %s refusee (%s)", pp, line); return -1; }
  long long size = atoll(line + 3), got = 0;
  int fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) { close(s); return -1; }
  snprintf(XP.file, sizeof XP.file, "%s", name);
  int rc = 0;
  while (got < size && !rc) {
    size_t want = size - got < PC_CHUNK ? (size_t)(size - got) : PC_CHUNK;
    ssize_t k = recv(s, buf, want, 0);
    if (k <= 0) { rc = -1; break; }
    for (ssize_t w = 0; w < k;) {
      ssize_t x = write(fd, buf + w, (size_t)(k - w));
      if (x <= 0) { rc = -1; break; }
      w += x;
    }
    got += k;
    pc_progress(k);
    if (!rc && xp_cancelled()) rc = -2;
  }
  close(s);
  if (close(fd) && !rc) rc = -1;
  if (rc) remove(dst);
  else XP.files++;
  return rc;
}
static int pc_copy_in(const char *pp, const char *dst, int dir, const char *name) {
  if (!dir) return pc_get(pp, dst, name);
  if (mkdir(dst, 0777) && errno != EEXIST) return -1;
  char line[256];
  int s = pc_req("LIST", pp, "", "", 30, line, sizeof line);
  if (s < 0) return -1;
  char *t;
  size_t n;
  int r = pc_readall(s, &t, &n);
  close(s);
  if (r) return -1;
  int rc = 0;
  for (char *l = t, *nl; !rc && (nl = memchr(l, '\n', (size_t)(t + n - l))); l = nl + 1) {
    *nl = 0;
    if (strlen(l) < 3 || l[1] != ' ') continue;
    char sp[1200], dp[1200];
    snprintf(sp, sizeof sp, "%s/%s", pp, l + 2);
    snprintf(dp, sizeof dp, "%s/%s", dst, l + 2);
    rc = pc_copy_in(sp, dp, l[0] == 'd', l + 2);
  }
  free(t);
  return rc;
}
static int pc_put(const char *src, const char *pp, long long size, const char *name) {   /* 0, -1, -2 */
  char line[256], a2[32];
  char *buf = pc_buf();
  if (!buf) return -1;
  int fd = open(src, O_RDONLY);
  if (fd < 0) return -1;
  snprintf(a2, sizeof a2, "%lld", size);
  int s = pc_req("PUT", pp, a2, "", 60, line, sizeof line);
  if (s < 0) { close(fd); logf("pc : envoi de %s refuse (%s)", pp, line); return -1; }
  snprintf(XP.file, sizeof XP.file, "%s", name);
  long long left = size;
  int rc = 0;
  while (left > 0 && !rc) {
    size_t want = left < PC_CHUNK ? (size_t)left : PC_CHUNK;
    ssize_t k = read(fd, buf, want);
    if (k <= 0 || pc_send(s, buf, (size_t)k)) { rc = -1; break; }
    left -= k;
    pc_progress(k);
    if (xp_cancelled()) rc = -2;                 /* connexion coupee : le PC efface le fichier commence */
  }
  if (!rc && (pc_line(s, line, sizeof line) || strncmp(line, "OK", 2))) rc = -1;
  close(s);
  close(fd);
  if (!rc) XP.files++;
  return rc;
}
static int pc_up(const char *src, const char *pp, const char *name) {
  struct stat st;
  char line[256];
  if (lstat(src, &st)) return -1;
  if (S_ISDIR(st.st_mode)) {
    if (pc_simple("MKDIR", pp, "", line, sizeof line)) { logf("pc : dossier %s refuse (%s)", pp, line); return -1; }
    DIR *d = opendir(src);
    if (!d) return -1;
    struct dirent *e;
    int rc = 0;
    while (!rc && (e = readdir(d))) {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
      char c[1200], p[1200];
      snprintf(c, sizeof c, "%s/%s", src, e->d_name);
      snprintf(p, sizeof p, "%s/%s", pp, e->d_name);
      rc = pc_up(c, p, e->d_name);
    }
    closedir(d);
    return rc;
  }
  if (!S_ISREG(st.st_mode)) return 0;            /* liens, peripheriques : ignores */
  return pc_put(src, pp, st.st_size, name);
}
static const char *pc_err(const char *line, const char *dflt) {
  if (strstr(line, "existe")) return "erreur:existe deja a destination";
  if (strstr(line, "protege")) return "erreur:dossier protege du PC (Windows, programmes ou racine)";
  if (strstr(line, "acces")) return "erreur:acces refuse par Windows";
  if (strstr(line, "cle")) return "erreur:PC non associe";
  if (!strcmp(line, "ERR pc")) return "erreur:PC eteint ou XPLORER PC ferme";
  return dflt;
}

/* toutes les operations dont la source ou la destination est sur le PC */
static void pc_job(const char *op, const char *src, const char *dst_dir, const char *dst, const char *newname) {
  int from = pc_is(src), to = pc_is(dst_dir);
  int known = !strcmp(op, "copy") || !strcmp(op, "move") || !strcmp(op, "delete") || !strcmp(op, "rename") || !strcmp(op, "mkdir");
  char line[512];
  if (!known || (from && to && (!strcmp(op, "copy") || !strcmp(op, "move")))) {
    xp_write("erreur:operation impossible sur le PC");
    logf("refuse : %s %s -> %s (PC)", op, src, dst_dir);
    return;
  }
  pthread_mutex_lock(&PC.mx);
  pc_load();
  pc_poll();
  int has = pc_cur() >= 0;
  pthread_mutex_unlock(&PC.mx);
  if (!has) { xp_write("erreur:PC non associe"); return; }
  const char *sp = pc_path(src);
  if (!strcmp(op, "delete") || !strcmp(op, "rename")) {
    if (!strchr(sp, '/')) { xp_write("erreur:dossier essentiel"); return; }   /* /pc ou un disque entier */
    const char *base = strrchr(sp, '/') + 1;
    snprintf(XP.file, sizeof XP.file, "%s", base);
    if (!strcmp(op, "delete")) {
      xp_write("encours");
      int r = pc_simple("DEL", sp, "", line, sizeof line);
      logf("pc : suppression de %s (%s)", sp, r ? line : "ok");
      xp_write(r ? pc_err(line, "erreur:suppression refusee par le PC") : "fini");
    } else if (!newname[0] || strchr(newname, '/')) xp_write("erreur:nom invalide");
    else {
      int r = pc_simple("REN", sp, newname, line, sizeof line);
      logf("pc : renommer %s en %s (%s)", sp, newname, r ? line : "ok");
      xp_write(r ? pc_err(line, "erreur:renommage impossible") : "fini");
    }
    return;
  }
  if (!strcmp(op, "mkdir")) {
    const char *dp = pc_path(dst_dir);
    char np[1200];
    if (!dp[0]) { xp_write("erreur:choisis d'abord un disque du PC"); return; }
    if (!newname[0] || strchr(newname, '/')) { xp_write("erreur:nom invalide"); return; }
    snprintf(np, sizeof np, "%s/%s", dp, newname);
    int r = pc_simple("MKDIR", np, "", line, sizeof line);
    xp_write(r ? pc_err(line, "erreur:creation impossible") : "fini");
    return;
  }
  struct stat st;
  if (from) {                                     /* PC -> console */
    char k = 0;
    long long sz = 0, mt = 0;
    int files = 0;
    if (!strchr(sp, '/')) { xp_write("erreur:copie d'un disque entier du PC : choisis des dossiers"); return; }
    int s = pc_req("STAT", sp, "", "", 10, line, sizeof line);
    if (s >= 0) { sscanf(line + 2, " %c %lld %lld", &k, &sz, &mt); close(s); }
    if (k != 'd' && k != 'f') { xp_write(pc_err(line, "erreur:introuvable")); return; }
    if (!lstat(dst, &st)) { xp_write("erreur:existe deja a destination"); return; }
    if (k == 'd') {
      s = pc_req("DU", sp, "", "", 120, line, sizeof line);
      if (s >= 0) { sscanf(line + 2, "%lld %d", &sz, &files); close(s); }
    } else files = 1;
    XP.total = sz;
    char m[1024];
    snprintf(m, sizeof m, "%s", dst_dir);
    for (char *q = m + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(m, 0777); *q = '/'; }
    mkdir(m, 0777);
    struct statvfs v;
    if (!statvfs(dst_dir, &v) && (long long)v.f_bavail * (long long)v.f_frsize < XP.total) { xp_write("erreur:pas assez de place"); return; }
    logf("pc : copie %s -> %s (%lld octets, %d fichiers)", sp, dst, XP.total, files);
    xp_write("encours");
    int rc = pc_copy_in(sp, dst, k == 'd', strrchr(sp, '/') + 1);
    if (rc == -2) { xp_delete(dst); xp_write("annule"); logf("annule"); return; }
    if (rc) { xp_delete(dst); xp_write("erreur:copie depuis le PC impossible (PC eteint ou XPLORER PC ferme ?), rien n'a ete garde a moitie"); return; }
    if (!strcmp(op, "move")) {
      xp_write("suppression");
      if (pc_simple("DEL", sp, "", line, sizeof line)) { xp_write("erreur:copie faite, original pas supprime du PC"); return; }
    }
    xp_write("fini");
    logf("termine (%lld octets, %ld s)", XP.done, (long)(time(NULL) - XP.t0));
    return;
  }
  /* console -> PC */
  const char *dp = pc_path(dst_dir);
  const char *name = strrchr(dst, '/') ? strrchr(dst, '/') + 1 : dst;
  char tp[1200];
  if (!dp[0]) { xp_write("erreur:choisis d'abord un disque du PC"); return; }
  snprintf(tp, sizeof tp, "%s/%s", dp, name);
  if (lstat(src, &st) || !xp_allowed(src)) { xp_write("erreur:introuvable"); return; }
  if (!strcmp(op, "move") && xp_critical(src)) { xp_write("erreur:dossier essentiel de la console, operation refusee"); return; }
  int s = pc_req("STAT", tp, "", "", 10, line, sizeof line);
  if (s >= 0) { close(s); xp_write("erreur:existe deja a destination"); return; }
  if (strcmp(line, "ERR absent")) { xp_write(pc_err(line, "erreur:PC injoignable")); return; }
  int files = 0;
  XP.total = xp_size(src, &files);
  long long fr = -1, tt = -1;
  s = pc_req("DF", dp, "", "", 10, line, sizeof line);
  if (s >= 0) { sscanf(line + 2, "%lld %lld", &fr, &tt); close(s); }
  if (fr >= 0 && fr < XP.total) { xp_write("erreur:pas assez de place"); return; }
  logf("pc : envoi %s -> %s (%lld octets, %d fichiers)", src, tp, XP.total, files);
  xp_write("encours");
  int rc = pc_up(src, tp, name);
  if (rc) {
    pc_simple("DEL", tp, "", line, sizeof line);  /* rien de garde a moitie sur le PC */
    if (rc == -2) { xp_write("annule"); logf("annule"); }
    else xp_write("erreur:envoi vers le PC impossible (PC eteint, XPLORER PC ferme ou disque plein ?), rien n'a ete garde a moitie");
    return;
  }
  if (!strcmp(op, "move")) { snprintf(XP.file, sizeof XP.file, "%s", name); xp_write("suppression"); xp_delete(src); }
  xp_write("fini");
  logf("termine (%lld octets, %ld s)", XP.done, (long)(time(NULL) - XP.t0));
}
