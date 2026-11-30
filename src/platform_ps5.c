/* XPLORER + - (c) 2026 cedsaill */
/*
 * XPLORER + - ce qui depend de la console.
 *
 * L'interface tourne dans l'application LXPL00001. Ce qu'elle ne peut pas faire seule
 * (fermeture propre, travail sur les fichiers) est demande au bootstrap par de petits
 * fichiers dans /data/xplorer.
 */
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "platform.h"

#define DATA_DIR "/data/xplorer"
#define LOG_PATH DATA_DIR "/xplorer.log"

int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceParamGetInt(int id, int *value);
int sceSystemServiceGetStatus(void *status);
int sceSystemServiceReceiveEvent(void *event);

int plat_sys_lang(void) {
  int v = 1;
  if (sceSystemServiceParamGetInt(1 /* langue */, &v) < 0) v = 1;
  return v;
}

const char *plat_root(void) { return ""; }
const char *plat_data_dir(void) { return DATA_DIR; }

void plat_log(const char *fmt, ...) {
  FILE *f = fopen(LOG_PATH, "a");
  if (!f) return;
  va_list ap;
  va_start(ap, fmt);
  fprintf(f, "[ui] ");
  vfprintf(f, fmt, ap);
  fprintf(f, "\n");
  va_end(ap);
  fclose(f);
}

int plat_init(void) {
  mkdir(DATA_DIR, 0755);
  plat_log("demarrage de l'interface");
  return 0;
}

void plat_after_window(void) { sceSystemServiceHideSplashScreen(); }

void plat_quit(void) { plat_log("fin de l'interface"); }

/* evenements du systeme : menu PS, passage en arriere-plan */
void plat_poll_system(int *overlaid) {
  static unsigned char st[256], prev_over = 0xff, prev_bg = 0xff;
  static unsigned char ev[0x2010];
  *overlaid = 0;
  memset(st, 0, sizeof st);
  if (sceSystemServiceGetStatus(st) < 0) return;
  int nevents = *(int *)st;
  unsigned char over = st[4], bg = st[5];
  if (over != prev_over || bg != prev_bg) {
    plat_log("etat systeme : menu PS %s, arriere-plan %s", over ? "ouvert" : "ferme", bg ? "oui" : "non");
    prev_over = over; prev_bg = bg;
  }
  for (int i = 0; i < nevents && i < 8; i++) {   /* la file d'evenements du systeme est videe */
    memset(ev, 0, sizeof ev);
    if (sceSystemServiceReceiveEvent(ev) < 0) break;
    plat_log("evenement systeme : 0x%x", *(unsigned int *)ev);
  }
  *overlaid = bg ? 1 : over ? 2 : 0;
}

/* adresse IP locale (pratique pour le FTP) : on « vise » une adresse publique en UDP
   (rien n'est envoye) et on lit l'adresse choisie par le systeme pour sortir */
static void local_ip(char *ip, size_t n) {
  ip[0] = 0;
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) return;
  struct sockaddr_in a = { 0 };
  a.sin_family = AF_INET;
  a.sin_port = htons(53);
  a.sin_addr.s_addr = htonl(0x08080808);
  socklen_t len = sizeof a;
  if (!connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&a, &len))
    inet_ntop(AF_INET, &a.sin_addr, ip, (socklen_t)n);
  close(s);
  if (!strcmp(ip, "0.0.0.0")) ip[0] = 0;
}

void plat_sysinfo(char *ip, size_t iplen, long long *free_mb, int *temp_c) {
  local_ip(ip, iplen);
  *free_mb = -1;                                 /* l'application ne peut pas le lire elle-meme */
  *temp_c = -1;
}
