/* XPLORER + - (c) 2026 cedsaill */
/* ===== Diffusion de l'ecran sur le reseau (flux MJPEG) =====
   Pour voir XPLORER + dans un casque (Quest...), sur un telephone ou un PC : activer dans
   OPTIONS, puis ouvrir http://<adresse-de-la-console>:8099/ dans le navigateur de l'appareil.
   L'ecran y apparait comme un ecran plat (pas de VR : la console n'a ni compositeur VR ni
   compresseur video materiel accessibles). Image reduite a 1280x720, ~10 images/s.
   Chemin : SDL_RenderReadPixels -> reduction -> JPEG (SDL_image) -> flux multipart/x-mixed-replace.
   RESEAU UNIQUEMENT : aucun acces systeme, aucun risque pour la console.
   Inclus dans main.c (apres la definition de S et de present). */

#include <SDL2/SDL_image.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#define XSTREAM_PORT 8099
#define XSTREAM_W    1280
#define XSTREAM_MS   100                          /* ~10 images par seconde */
#define XSTREAM_MAXCLIENTS 4

static struct {
  SDL_atomic_t on;                                /* diffusion demandee */
  SDL_atomic_t started;                           /* serveur lance une fois pour toutes */
  SDL_atomic_t clients;
  SDL_SpinLock lock;
  unsigned char *jpg;                             /* derniere image compressee */
  int jlen, jcap;
  unsigned seq;                                   /* numero de la derniere image */
  Uint32 t;                                       /* heure de la derniere capture */
  unsigned char *rgb;                             /* tampon de lecture de l'ecran */
  size_t rgbcap;
  char ip[32];
} XST;

/* adresse de la console sur le reseau local (pour l'afficher a l'utilisateur) */
static void xstream_find_ip(void) {
  snprintf(XST.ip, sizeof XST.ip, "%s", "la-console");
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) return;
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons(53);
  a.sin_addr.s_addr = htonl(0x08080808);          /* route vers l'exterieur : aucun paquet envoye */
  struct sockaddr_in me;
  socklen_t ml = sizeof me;
  if (!connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&me, &ml)) {
    unsigned ip = ntohl(me.sin_addr.s_addr);
    snprintf(XST.ip, sizeof XST.ip, "%u.%u.%u.%u", ip >> 24 & 255, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
  }
  close(s);
}

/* capture + reduction + JPEG, appele depuis present() juste avant l'affichage */
static void xstream_grab(void) {
  if (!SDL_AtomicGet(&XST.on) || !SDL_AtomicGet(&XST.clients)) return;
  if (SDL_GetTicks() - XST.t < XSTREAM_MS) return;
  int ow = 0, oh = 0;
  SDL_GetRendererOutputSize(S.r, &ow, &oh);
  if (ow <= 0 || oh <= 0) return;
  size_t need = (size_t)ow * oh * 3;
  if (XST.rgbcap < need) { free(XST.rgb); XST.rgb = malloc(need); XST.rgbcap = XST.rgb ? need : 0; }
  if (!XST.rgb) return;
  if (SDL_RenderReadPixels(S.r, NULL, SDL_PIXELFORMAT_RGB24, XST.rgb, ow * 3)) return;
  XST.t = SDL_GetTicks();
  int dw = XSTREAM_W, dh = (int)((long long)XSTREAM_W * oh / ow);
  if (dw > ow) { dw = ow; dh = oh; }              /* jamais agrandir */
  if (dh < 1) dh = 1;
  SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, dw, dh, 24, SDL_PIXELFORMAT_RGB24);
  if (!surf) return;
  unsigned char *dst = surf->pixels;
  for (int y = 0; y < dh; y++) {                  /* moyenne de blocs (reduction propre) */
    int sy0 = y * oh / dh, sy1 = (y + 1) * oh / dh;
    if (sy1 <= sy0) sy1 = sy0 + 1;
    for (int x = 0; x < dw; x++) {
      int sx0 = x * ow / dw, sx1 = (x + 1) * ow / dw;
      if (sx1 <= sx0) sx1 = sx0 + 1;
      unsigned r = 0, g = 0, b = 0, n = 0;
      for (int sy = sy0; sy < sy1; sy++) {
        const unsigned char *row = XST.rgb + (size_t)sy * ow * 3;
        for (int sx = sx0; sx < sx1; sx++) { const unsigned char *p = row + (size_t)sx * 3; r += p[0]; g += p[1]; b += p[2]; n++; }
      }
      unsigned char *o = dst + (size_t)y * surf->pitch + (size_t)x * 3;
      o[0] = (unsigned char)(r / n); o[1] = (unsigned char)(g / n); o[2] = (unsigned char)(b / n);
    }
  }
  size_t cap = (size_t)dw * dh * 3 + 2048;        /* un JPEG tient toujours dans l'image brute */
  unsigned char *mem = malloc(cap);
  if (mem) {
    SDL_RWops *rw = SDL_RWFromMem(mem, (int)cap);
    if (rw) {
      if (!IMG_SaveJPG_RW(surf, rw, 0, 70)) {
        Sint64 len = SDL_RWtell(rw);
        if (len > 0) {
          SDL_AtomicLock(&XST.lock);
          if (XST.jcap < (int)len) { free(XST.jpg); XST.jpg = malloc((size_t)len); XST.jcap = XST.jpg ? (int)len : 0; }
          if (XST.jpg) { memcpy(XST.jpg, mem, (size_t)len); XST.jlen = (int)len; XST.seq++; }
          SDL_AtomicUnlock(&XST.lock);
        }
      }
      SDL_RWclose(rw);
    }
    free(mem);
  }
  SDL_FreeSurface(surf);
}

static int xstream_send(int c, const void *b, size_t n) {
  const char *p = b;
  while (n) {
    ssize_t k = send(c, p, n, 0);
    if (k <= 0) return -1;
    p += k; n -= (size_t)k;
  }
  return 0;
}

static const char XSTREAM_HTML[] =
  "HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nCache-Control: no-cache\r\n\r\n"
  "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
  "<title>XPLORER +</title>"
  "<style>html,body{margin:0;height:100%;background:#000;overflow:hidden}"
  "img{position:fixed;inset:0;width:100%;height:100%;object-fit:contain}</style>"
  "<img src=\"/s\" alt=\"XPLORER +\">";

static int xstream_client(void *arg) {
  int c = (int)(intptr_t)arg;
  int one = 1;
  setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  struct timeval tv = { 10, 0 };
  setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  char req[1024];
  ssize_t r = recv(c, req, sizeof req - 1, 0);
  if (r <= 0) { close(c); return 0; }
  req[r] = 0;
  int want_stream = strstr(req, "GET /s") != NULL;   /* "/" -> page, "/s" -> flux */
  if (!want_stream) { xstream_send(c, XSTREAM_HTML, sizeof XSTREAM_HTML - 1); close(c); return 0; }
  if (SDL_AtomicAdd(&XST.clients, 1) >= XSTREAM_MAXCLIENTS) { SDL_AtomicAdd(&XST.clients, -1); close(c); return 0; }
  const char *head =
    "HTTP/1.0 200 OK\r\nConnection: close\r\nServer: XPLORER+\r\nCache-Control: no-cache\r\n"
    "Pragma: no-cache\r\nContent-Type: multipart/x-mixed-replace; boundary=xplframe\r\n\r\n";
  int ok = !xstream_send(c, head, strlen(head));
  unsigned last = 0;
  static unsigned char outbuf[512 * 1024];
  while (ok && SDL_AtomicGet(&XST.on)) {
    SDL_AtomicLock(&XST.lock);
    int len = 0;
    if (XST.seq != last && XST.jlen > 0 && XST.jlen <= (int)sizeof outbuf) { memcpy(outbuf, XST.jpg, (size_t)(len = XST.jlen)); last = XST.seq; }
    SDL_AtomicUnlock(&XST.lock);
    if (!len) { SDL_Delay(15); continue; }
    char hdr[128];
    int hl = snprintf(hdr, sizeof hdr, "--xplframe\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n", len);
    ok = !xstream_send(c, hdr, (size_t)hl) && !xstream_send(c, outbuf, (size_t)len) && !xstream_send(c, "\r\n", 2);
  }
  SDL_AtomicAdd(&XST.clients, -1);
  close(c);
  return 0;
}

static int xstream_server(void *arg) {
  (void)arg;
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) { plat_log("diffusion : serveur impossible (%d)", errno); return 0; }
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons(XSTREAM_PORT);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) {
    plat_log("diffusion : port %d indisponible (%d)", XSTREAM_PORT, errno);
    close(s);
    SDL_AtomicSet(&XST.started, 0);
    return 0;
  }
  plat_log("diffusion : en ecoute sur le port %d", XSTREAM_PORT);
  for (;;) {
    int c = accept(s, NULL, NULL);
    if (c < 0) { SDL_Delay(100); continue; }
    SDL_Thread *t = SDL_CreateThread(xstream_client, "xstr-cli", (void *)(intptr_t)c);
    if (t) SDL_DetachThread(t);
    else close(c);
  }
  return 0;
}

/* activer / couper, depuis OPTIONS. Renvoie 1 si active. */
static int xstream_toggle(void) {
  if (SDL_AtomicGet(&XST.on)) { SDL_AtomicSet(&XST.on, 0); plat_log("diffusion : coupee"); return 0; }
  if (!SDL_AtomicGet(&XST.started)) {
    SDL_AtomicSet(&XST.started, 1);
    xstream_find_ip();
    SDL_Thread *t = SDL_CreateThread(xstream_server, "xstr-srv", NULL);
    if (t) SDL_DetachThread(t);
    else { SDL_AtomicSet(&XST.started, 0); plat_log("diffusion : fil serveur impossible"); return 0; }
  }
  SDL_AtomicSet(&XST.on, 1);
  XST.t = 0;
  plat_log("diffusion : active, http://%s:%d/", XST.ip, XSTREAM_PORT);
  return 1;
}
static int xstream_is_on(void) { return SDL_AtomicGet(&XST.on); }
static const char *xstream_url(void) {
  static char u[64];
  snprintf(u, sizeof u, "http://%s:%d/", XST.ip[0] ? XST.ip : "la-console", XSTREAM_PORT);
  return u;
}
