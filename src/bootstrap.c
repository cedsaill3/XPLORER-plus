/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * XPLORER + - (c) 2026 cedsaill
 *
 * Elevation des droits (gpl/elfldr.c, gpl/pt.c) et installation de l'application : (c) 2024 John Tornblom
 *
 * XPLORER + - bootstrap (le fichier a envoyer au chargeur ELF de la PS5).
 *
 *  1. installe ou met a jour l'application LXPL00001 (tuile « XPLORER + ») ;
 *  2. ferme l'ancienne fenetre si elle est ouverte, puis ouvre l'explorateur avec les droits root ;
 *  3. reste en arriere-plan : sert la liste des dossiers a l'application (port 5052, local),
 *     fait les copies, deplacements et suppressions, surveille les peripheriques demandes,
 *     et redonne les droits quand la tuile est rouverte.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include <sys/disk.h>
#include <sys/sysctl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <sqlite3.h>
#include <ps5/kernel.h>

#include <netinet/tcp.h>

#include <archive.h>
#include <archive_entry.h>

#include "../gpl/elfldr.h"
#include "i18n.h"
#include "version.h"
#include "sha256.h"

#define DATA_DIR      "/data/xplorer"       /* dossier de l'explorateur : journal, demandes, extraits */
#define LOG_PATH      DATA_DIR "/xplorer.log"
#define DB_COPY       DATA_DIR "/appinfo.db"
#define PID_PATH      DATA_DIR "/bootstrap.pid"
#define APPINFO_DB    "/system_data/priv/mms/appinfo.db"

/* Fichiers integres au moment de la compilation */
#define INCBIN(name, file)                                   \
  __asm__(".section .rodata\n.global " #name "\n.global " #name "_end\n" \
          ".align 16\n" #name ":\n.incbin \"" file "\"\n" #name "_end:\n.previous\n"); \
  extern const uint8_t name[], name##_end[];

/* application (dessinee par la carte graphique) : compilee dans build/app */
#define GPU_ID        "LXPL00001"                    /* tuile « XPLORER + » */
#define GPU_BUILD     "build/app"
/* fichiers ranges dans /data/homebrew (effaces par une reinitialisation) ; /system_ex/app ne
   recoit qu'un dossier vide, sur lequel ils sont montes a chaque demarrage */
#define HB_DIR        "/data/homebrew"
#define GPU_DIR       HB_DIR "/XPLORER+"
#define GPU_MNT       "/system_ex/app/" GPU_ID
INCBIN(gpu_eboot, GPU_BUILD "/eboot.bin")
INCBIN(gpu_libc, GPU_BUILD "/sce_module/libc.prx")
INCBIN(gpu_param, GPU_BUILD "/sce_sys/param.json")
INCBIN(xpl_icon, GPU_BUILD "/sce_sys/icon0.png")
INCBIN(xpl_fond, "assets/fond.jpg")               /* fond d'ecran du theme Windows (vert neon) */
INCBIN(xpl_fond_mac, "assets/fond_mac.jpg")       /* fond d'ecran du theme Mac */
INCBIN(xpl_ico_win, "assets/icones_windows.png")  /* icones du theme Windows */
INCBIN(xpl_ico_mac, "assets/icones_mac.png")      /* icones du theme Mac */

typedef struct app_launch_ctx {
  uint32_t structsize;
  uint32_t user_id;
  uint32_t app_opt;
  uint64_t crash_report;
  uint32_t check_flag;
} app_launch_ctx_t;

int  sceUserServiceInitialize(void *);
int  sceUserServiceGetForegroundUser(uint32_t *user_id);
void sceUserServiceTerminate(void);
int  sceSystemServiceGetAppIdOfRunningBigApp(void);
int  sceSystemServiceKillApp(int app_id, int how, int reason, int core_dump);
int  sceSystemServiceLaunchApp(const char *title_id, char **argv, app_launch_ctx_t *ctx);
int  sceAppInstUtilInitialize(void);
int  sceAppInstUtilAppInstallAll(void *);
int  sceAppInstUtilAppUnInstall(const char *title_id);
int  sceSystemServiceRequestReboot(void);          /* redemarrage propre, comme depuis le menu */
int  sceSystemStateMgrReboot(void);
int  sceKernelSendNotificationRequest(int, void *, size_t, int);
int  sceSystemServiceGetAppTitleId(int app_id, char *title_id);
int  sceSystemServiceParamGetInt(int id, int *value);

static void logf(const char *fmt, ...) {
  FILE *f = fopen(LOG_PATH, "a");
  if (!f) return;
  va_list ap;
  va_start(ap, fmt);
  fprintf(f, "[bootstrap] ");
  vfprintf(f, fmt, ap);
  fprintf(f, "\n");
  va_end(ap);
  fclose(f);
}

static void notify(const char *msg) {
  struct { char pad[45]; char message[3075]; } req;
  memset(&req, 0, sizeof req);
  snprintf(req.message, sizeof req.message, "%s", tr(msg));
  sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
  logf("%s", msg);
}

static int write_file(const char *path, const uint8_t *data, size_t size, int mode);

static int write_file(const char *path, const uint8_t *data, size_t size, int mode) {
  int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, mode);
  if (fd < 0) return -1;
  size_t off = 0;
  while (off < size) {
    ssize_t w = write(fd, data + off, size - off);
    if (w <= 0) { close(fd); return -1; }
    off += (size_t)w;
  }
  close(fd);
  return 0;
}

static int copy_file(const char *src, const char *dst) {
  int in = open(src, O_RDONLY);
  if (in < 0) return -1;
  int out = open(dst, O_CREAT | O_TRUNC | O_WRONLY, 0644);
  if (out < 0) { close(in); return -1; }
  char buf[65536];
  ssize_t n;
  int rc = 0;
  while ((n = read(in, buf, sizeof buf)) > 0)
    if (write(out, buf, n) != n) { rc = -1; break; }
  close(in);
  close(out);
  return rc;
}

/* installation d'une application (methode de websrv) */
static int install_app(const char *title_id, const char *dir) {
  int (*install_title_dir)(const char *, const char *, void *) = 0;
  uint32_t handle;
  if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle))
    install_title_dir = (void *)kernel_dynlib_resolve(-1, handle, "Wudg3Xe3heE");
  if (install_title_dir) return install_title_dir(title_id, dir, 0);
  return sceAppInstUtilAppInstallAll(0);
}

/* copie de la base des applications, avec son journal (WAL) s'il y en a un : un jeu tout
   juste installe ou monte peut n'etre encore que dans le journal */
static int copy_appinfo(void) {
  struct stat st;
  remove(DB_COPY "-wal");
  remove(DB_COPY "-shm");
  if (copy_file(APPINFO_DB, DB_COPY)) return -1;
  if (!stat(APPINFO_DB "-wal", &st) && st.st_size > 0 && copy_file(APPINFO_DB "-wal", DB_COPY "-wal"))
    remove(DB_COPY "-wal");
  return 0;
}

/* La tuile est-elle enregistree dans la base des applications ? 1 oui, 0 non, -1 on ne sait pas */
static int app_registered(const char *id) {
  if (copy_appinfo()) return -1;
  sqlite3 *db;
  if (sqlite3_open_v2(DB_COPY, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) { sqlite3_close(db); return -1; }
  sqlite3_stmt *st;
  int found = -1;
  if (sqlite3_prepare_v2(db, "select 1 from tbl_appinfo where titleId = ? limit 1", -1, &st, NULL) == SQLITE_OK) {
    sqlite3_bind_text(st, 1, id, -1, SQLITE_STATIC);
    found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
  }
  sqlite3_close(db);
  return found;
}

/* Desinstallation : une application installee par dossier (sans PKG) n'est pas retiree par le
   systeme (il repond OK sans rien faire) et l'accueil refuse de la supprimer. On retire donc
   nous-memes ses lignes des deux bases ; la tuile disparait au redemarrage. Seul GPU_ID est vise. */
static int db_exec(sqlite3 *db, const char *sql, const char *a, const char *b) {
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return 0;
  if (a) sqlite3_bind_text(st, 1, a, -1, SQLITE_TRANSIENT);
  if (b) sqlite3_bind_text(st, 2, b, -1, SQLITE_TRANSIENT);
  sqlite3_step(st);
  sqlite3_finalize(st);
  return sqlite3_changes(db);
}
static int unregister_app(const char *id) {
  char loc[64], flag[64], cid[96] = "";
  snprintf(loc, sizeof loc, "cid:local:%s", id);
  snprintf(flag, sizeof flag, "nsx_content_flag_%s", id);
  int n = 0;
  sqlite3 *db;
  if (sqlite3_open_v2(APPINFO_DB, &db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK) {
    sqlite3_busy_timeout(db, 5000);
    n += db_exec(db, "DELETE FROM tbl_appinfo WHERE titleId = ?", id, NULL);
    n += db_exec(db, "DELETE FROM tbl_conceptinfo WHERE local_concept_id = ?", loc, NULL);
  }
  sqlite3_close(db);
  if (sqlite3_open_v2("/system_data/priv/mms/app.db", &db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK) {
    sqlite3_busy_timeout(db, 5000);
    char tabs[16][64];                            /* tables par utilisateur : trouvees par leur nom */
    int nt = 0;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT name FROM sqlite_master WHERE type='table' AND (name LIKE 'tbl_iconinfo_%' "
                           "OR name LIKE 'tbl_concepticoninfo_%' OR name LIKE 'tbl_info_%')", -1, &st, NULL) == SQLITE_OK) {
      while (nt < 16 && sqlite3_step(st) == SQLITE_ROW)
        snprintf(tabs[nt++], sizeof tabs[0], "%s", (const char *)sqlite3_column_text(st, 0));
      sqlite3_finalize(st);
    }
    char q[256];
    for (int i = 0; i < nt && !cid[0]; i++) {     /* concept propre a l'icone, s'il n'est partage avec personne */
      if (strncmp(tabs[i], "tbl_iconinfo_", 13)) continue;
      snprintf(q, sizeof q, "SELECT localConceptId FROM \"%s\" WHERE titleId = ?", tabs[i]);
      if (sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, id, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
          snprintf(cid, sizeof cid, "%s", (const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
      }
      if (cid[0]) {
        snprintf(q, sizeof q, "SELECT 1 FROM \"%s\" WHERE localConceptId = ? AND titleId <> ? LIMIT 1", tabs[i]);
        if (sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK) {
          sqlite3_bind_text(st, 1, cid, -1, SQLITE_TRANSIENT);
          sqlite3_bind_text(st, 2, id, -1, SQLITE_TRANSIENT);
          if (sqlite3_step(st) == SQLITE_ROW) cid[0] = 0;
          sqlite3_finalize(st);
        }
      }
    }
    n += db_exec(db, "DELETE FROM tbl_contentinfo WHERE titleId = ?", id, NULL);
    n += db_exec(db, "DELETE FROM tbl_conceptmetadata WHERE localConceptId IN (?, ?)", loc, cid[0] ? cid : loc);
    for (int i = 0; i < nt; i++) {
      if (!strncmp(tabs[i], "tbl_iconinfo_", 13)) {
        snprintf(q, sizeof q, "DELETE FROM \"%s\" WHERE titleId = ?", tabs[i]);
        n += db_exec(db, q, id, NULL);
      } else if (!strncmp(tabs[i], "tbl_concepticoninfo_", 20)) {
        snprintf(q, sizeof q, "DELETE FROM \"%s\" WHERE localConceptId IN (?, ?)", tabs[i]);
        n += db_exec(db, q, loc, cid[0] ? cid : loc);
      } else {
        snprintf(q, sizeof q, "DELETE FROM \"%s\" WHERE key = ?", tabs[i]);
        n += db_exec(db, q, flag, NULL);
      }
    }
  }
  sqlite3_close(db);
  return n;
}

static pid_t pid_by_name(const char *name);
static int alive(pid_t pid);
/* fichier identique a celui integre ? */
static int same_content(const char *path, const uint8_t *d, size_t n) {
  struct stat st;
  if (stat(path, &st) || (size_t)st.st_size != n) return 0;
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  uint8_t *b = malloc(n);
  int same = b && fread(b, 1, n, f) == n && !memcmp(b, d, n);
  free(b);
  fclose(f);
  return same;
}

/* ecrit le fichier s'il a change : -1 erreur, 0 deja a jour, 1 ecrit */
static int put_file(const char *path, const uint8_t *d, size_t n, int mode) {
  if (same_content(path, d, n)) return 0;
  char tmp[256];
  snprintf(tmp, sizeof tmp, "%s.nouveau", path);
  if (write_file(tmp, d, n, mode)) { remove(tmp); return -1; }
  if (rename(tmp, path)) { remove(tmp); return -1; }
  return 1;
}

/* /system_ex en ecriture (comme le fait le lanceur de homebrews) */
static int remount_system_ex_rw(void) {
#define IOV(s) { (void *)(s), (s) ? strlen(s) + 1 : 0 }
  struct iovec iov[] = {
    IOV("from"), IOV("/dev/ssd0.system_ex"), IOV("fspath"), IOV("/system_ex"),
    IOV("fstype"), IOV("exfatfs"), IOV("large"), IOV("yes"), IOV("timezone"), IOV("static"),
    IOV("async"), IOV(NULL), IOV("ignoreacl"), IOV(NULL),
  };
#undef IOV
  return nmount(iov, sizeof iov / sizeof iov[0], MNT_UPDATE);
}

static int xp_delete(const char *p);

/* application native (eboot.bin) : installee ou mise a jour sous la tuile LXPL00001.
   /system_ex est en lecture seule au demarrage : on le remonte en ecriture seulement quand on
   a vraiment quelque chose a y ecrire (nouveau build), et on le laisse ensuite tel quel
   (le remettre en lecture seule cassait la mise a jour suivante). */
static int gpu_installed;
#define GPU_ICON xpl_icon
#define GPU_ICON_END xpl_icon_end
static int gpu_mounted(void) {
  struct statfs sf;
  return !statfs(GPU_MNT, &sf) && !strcmp(sf.f_fstypename, "nullfs");
}

/* point de montage vide dans /system_ex : les anciennes versions y copiaient l'appli, retiree ici */
static int gpu_mountpoint(void) {
  struct stat st;
  if (gpu_mounted()) return 0;
  int old = !stat(GPU_MNT "/eboot.bin", &st) || !stat(GPU_MNT "/sce_sys", &st);
  if (!old && !stat(GPU_MNT, &st)) return 0;
  if (remount_system_ex_rw()) { logf("interface GPU : /system_ex inaccessible (%d)", errno); return -1; }
  if (old) {                                     /* refaite au prochain demarrage si /system_ex reste en lecture seule */
    xp_delete(GPU_MNT);
    if (stat(GPU_MNT "/eboot.bin", &st)) logf("interface GPU : ancienne copie retiree de /system_ex");
    else logf("interface GPU : ancienne copie non retiree (%d), nouvel essai au prochain demarrage", errno);
  }
  if (mkdir(GPU_MNT, 0755) && errno != EEXIST) { logf("interface GPU : point de montage impossible (%d)", errno); return -1; }
  return 0;
}

static int gpu_mount(void) {
  if (gpu_mounted()) return 0;
#define IOV(s) { (void *)(s), (s) ? strlen(s) + 1 : 0 }
  struct iovec iov[] = { IOV("fstype"), IOV("nullfs"), IOV("from"), IOV(GPU_DIR), IOV("fspath"), IOV(GPU_MNT) };
#undef IOV
  int e = nmount(iov, sizeof iov / sizeof iov[0], 0);
  logf("interface GPU : %s monte sur %s (%d)", GPU_DIR, GPU_MNT, e ? errno : 0);
  return e;
}

static int install_gpu_app(void) {
  mkdir(HB_DIR, 0755);
  if (mkdir(GPU_DIR, 0755) && errno != EEXIST) {
    logf("interface GPU : %s impossible (%d)", GPU_DIR, errno);
    return -1;
  }
  if (gpu_mountpoint() || gpu_mount()) return -1;
  /* empreinte de la version installee : on ne relit pas les 35 Mo a chaque ouverture */
  char stamp[96], cur[96] = "";
  snprintf(stamp, sizeof stamp, "%s %zu %zu %s %s", DX_VERSION, (size_t)(gpu_eboot_end - gpu_eboot),
           (size_t)(gpu_libc_end - gpu_libc), __DATE__, __TIME__);
  struct stat st;
  FILE *sf = fopen(GPU_DIR "/dxstamp", "r");
  if (sf) { if (!fgets(cur, sizeof cur, sf)) cur[0] = 0; fclose(sf); }
  cur[strcspn(cur, "\r\n")] = 0;
  if (!strcmp(cur, stamp) && !stat(GPU_DIR "/eboot.bin", &st) && !stat("/user/app/" GPU_ID "/sce_sys/param.json", &st)
      && app_registered(GPU_ID) != 0) {
    gpu_installed = 1;
    return 0;
  }
  mkdir(GPU_DIR "/sce_module", 0755);
  mkdir(GPU_DIR "/sce_sys", 0755);
  mkdir("/user/app/" GPU_ID, 0755);
  mkdir("/user/app/" GPU_ID "/sce_sys", 0755);
  int r[6] = {
    put_file(GPU_DIR "/eboot.bin", gpu_eboot, gpu_eboot_end - gpu_eboot, 0755),
    put_file(GPU_DIR "/sce_module/libc.prx", gpu_libc, gpu_libc_end - gpu_libc, 0755),
    put_file(GPU_DIR "/sce_sys/param.json", gpu_param, gpu_param_end - gpu_param, 0644),
    put_file(GPU_DIR "/sce_sys/icon0.png", GPU_ICON, GPU_ICON_END - GPU_ICON, 0644),
    put_file("/user/app/" GPU_ID "/sce_sys/param.json", gpu_param, gpu_param_end - gpu_param, 0644),
    put_file("/user/app/" GPU_ID "/sce_sys/icon0.png", GPU_ICON, GPU_ICON_END - GPU_ICON, 0644),
  };
  int changed = 0;
  for (int i = 0; i < 6; i++) {
    if (r[i] < 0) { logf("interface GPU : ecriture impossible (fichier %d)", i); return -1; }
    changed |= r[i];
  }
  int reg = app_registered(GPU_ID);
  if (changed || reg == 0) {
    sceAppInstUtilInitialize();
    int e = install_app(GPU_ID, "/user/app/");
    logf("interface GPU : application %s (%d)", reg == 0 ? "installee" : "mise a jour", e);
  }
  sf = fopen(GPU_DIR "/dxstamp", "w");
  if (sf) { fprintf(sf, "%s\n", stamp); fclose(sf); }
  gpu_installed = 1;
  return 0;
}

/* droits complets pour l'application (hors du bac a sable). Elle ecrit « attente des droits »
   dans le journal une fois demarree : avant, elle charge encore ses modules depuis /app0 et
   ne les trouverait plus hors du bac a sable. */
static long log_size(void) { struct stat st; return stat(LOG_PATH, &st) ? 0 : (long)st.st_size; }
static int ui_waiting(long from, pid_t pid) {
  FILE *f = fopen(LOG_PATH, "r");
  if (!f) return 0;
  fseek(f, from, SEEK_SET);
  char line[256], want[64];
  snprintf(want, sizeof want, "attente des droits (pid %d)", (int)pid);
  int found = 0;
  while (!found && fgets(line, sizeof line, f)) found = strstr(line, want) != NULL;
  fclose(f);
  return found;
}
static long gpu_log_from;
#define UI_AUTHID 0x4801000000000013ULL         /* droits donnes a l'application (raise_app) */
/* Droits de la fenetre : root et vraie racine du disque (elfldr_raise_privileges), puis
   identite de service systeme. Version eprouvee, inchangee depuis des mois : ne pas y toucher
   (les essais de « gardien » autour des references de racine ont fait planter la console). */
static int raise_app(pid_t pid) {
  for (int i = 0; i < 100 && !ui_waiting(gpu_log_from, pid) && alive(pid); i++) usleep(100 * 1000);
  int e = elfldr_raise_privileges(pid);
  if (!e) e = kernel_set_ucred_authid(pid, UI_AUTHID);
  return e;
}

/* Lecture des dossiers pour l'interface GPU : une application n'a pas le droit de lister
   un dossier (appel refuse par le systeme). Elle demande la liste au bootstrap par une
   connexion locale (127.0.0.1 seulement) : chemin en entree, une ligne par element
   (« d nom » pour un dossier, « f nom » sinon) en sortie. */
#define DIR_PORT 5052
static long long xp_size(const char *p, int *files);
static int xp_allowed(const char *p);
/* reponse envoyee d'un coup : de petits envois successifs attendraient chacun l'accuse
   de reception du client (environ 100 ms par dossier) */
static void dir_send_all(int c, const char *b, size_t n) {
  while (n) {
    ssize_t k = send(c, b, n, 0);
    if (k <= 0) return;
    b += k; n -= (size_t)k;
  }
}
static int pc_is(const char *p);                  /* PC du reseau local : xpc.c */
static int pc_query(const char *q, char **out, size_t *len);
static long pc_pread(const char *path, long long off, char *buf, long want);
static int mt_is(const char *p);                  /* telephones (MTP) : xmtp.c */
static int mtp_query(const char *q, char **out, size_t *len);
static long mtp_pread(const char *path, long long off, char *buf, long want);
static void *dir_client(void *arg) {
  int c = (int)(intptr_t)arg;
  int one = 1;
  setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  struct timeval tv = { 3, 0 };                  /* jamais de fil bloque sans fin */
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  char path[1024];
  size_t n = 0;
  while (n + 1 < sizeof path) {
    ssize_t r = recv(c, path + n, 1, 0);
    if (r <= 0 || path[n] == '\n') break;
    n++;
  }
  path[n] = 0;
  if (pc_is(path) || !strcmp(path, "?pc") ||
      ((!strncmp(path, "?st ", 4) || !strncmp(path, "?df ", 4) || !strncmp(path, "?du ", 4)) && pc_is(path + 4))) {
    struct timeval lt = { 120, 0 };              /* association : on attend le OUI tape sur le PC */
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &lt, sizeof lt);
    char *o;
    size_t l;
    if (!pc_query(path, &o, &l)) { dir_send_all(c, o, l); free(o); }
    close(c);
    return NULL;
  }
  if (mt_is(path) || !strcmp(path, "?mtp") || !strcmp(path, "?usbsig") ||
      ((!strncmp(path, "?st ", 4) || !strncmp(path, "?df ", 4) || !strncmp(path, "?du ", 4)) && mt_is(path + 4))) {
    struct timeval lt = { 60, 0 };               /* un gros dossier du telephone peut prendre du temps */
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &lt, sizeof lt);
    char *o;
    size_t l;
    if (!mtp_query(path, &o, &l)) { dir_send_all(c, o, l); free(o); }
    close(c);
    return NULL;
  }
  if (!strncmp(path, "?df ", 4)) {              /* espace libre et taille d'un stockage */
    struct statvfs v;
    char out[64];
    int len = statvfs(path + 4, &v) ? snprintf(out, sizeof out, "-1 -1\n")
      : snprintf(out, sizeof out, "%lld %lld\n", (long long)v.f_bavail * (long long)v.f_frsize, (long long)v.f_blocks * (long long)v.f_frsize);
    send(c, out, len, 0);
    close(c);
    return NULL;
  }
  if (!strncmp(path, "?du ", 4)) {              /* taille d'un jeu ou d'un dossier, nombre de fichiers */
    struct timeval tv = { 60, 0 };
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    char out[64];
    int files = 0, len;
    const char *q = path + 4;
    if (!xp_allowed(q) || !strcmp(q, "/") || !strcmp(q, "/mnt"))   /* /dev compris */
      len = snprintf(out, sizeof out, "-1 -1\n");
    else { long long sz = xp_size(path + 4, &files); len = snprintf(out, sizeof out, "%lld %d\n", sz, files); }
    send(c, out, len, 0);
    close(c);
    return NULL;
  }
  if (!strcmp(path, "?mnt") || !strcmp(path, "?ps") || !strcmp(path, "?sys") || !strcmp(path, "?usb")) {
    size_t cap = 65536, len = 0;
    char *out = malloc(cap);
    if (!out) { close(c); return NULL; }
    out[0] = 0;
    if (!strcmp(path, "?mnt")) {                 /* points de montage : source, dossier, type, taille, libre */
      int nm = getfsstat(NULL, 0, MNT_NOWAIT);
      struct statfs *fs = nm > 0 ? calloc((size_t)nm, sizeof *fs) : NULL;
      if (fs) nm = getfsstat(fs, (long)(nm * sizeof *fs), MNT_NOWAIT);
      for (int i = 0; fs && i < nm; i++) {
        if (len + 700 > cap) { char *nb = realloc(out, cap *= 2); if (!nb) break; out = nb; }
        len += (size_t)snprintf(out + len, cap - len, "%s\t%s\t%s\t%lld\t%lld\t%s\n", fs[i].f_mntfromname, fs[i].f_mntonname, fs[i].f_fstypename,
                                (long long)fs[i].f_blocks * (long long)fs[i].f_bsize, (long long)fs[i].f_bavail * (long long)fs[i].f_bsize,
                                fs[i].f_flags & MNT_RDONLY ? "lecture seule" : "lecture-ecriture");
      }
      free(fs);
    } else if (!strcmp(path, "?ps")) {           /* processus : pid et nom */
      int mib[4] = { 1, 14, 8, 0 };
      size_t sz = 0;
      if (!sysctl(mib, 4, NULL, &sz, NULL, 0)) {
        sz += sz / 2 + 65536;
        unsigned char *buf = malloc(sz);
        if (buf && !sysctl(mib, 4, buf, &sz, NULL, 0))
          for (unsigned char *q = buf; q + 460 < buf + sz;) {
            int size = *(int *)q;
            if (size <= 0) break;
            if (len + 64 > cap) { char *nb = realloc(out, cap *= 2); if (!nb) break; out = nb; }
            len += (size_t)snprintf(out + len, cap - len, "%d\t%.19s\n", *(pid_t *)(q + 72), (const char *)q + 447);
            q += size;
          }
        free(buf);
      }
    } else if (!strcmp(path, "?usb")) {          /* peripheriques USB branches : lecture seule des descripteurs */
      DIR *dd = opendir("/dev");
      struct dirent *de;
      while (dd && (de = readdir(dd))) {
        unsigned bus = 0, addr = 0;
        if (sscanf(de->d_name, "ugen%u.%u", &bus, &addr) != 2) continue;
        char ctl[64];
        snprintf(ctl, sizeof ctl, "/dev/usb/%u.%u.0", bus, addr);   /* point de controle de l'appareil */
        int fd = open(ctl, O_RDWR);
        if (fd < 0) fd = open(ctl, O_RDONLY);
        if (fd < 0) continue;                     /* controleurs de la console (concentrateurs racine) */
        struct usb_device_descriptor dv;
        memset(&dv, 0, sizeof dv);
        if (ioctl(fd, USB_GET_DEVICE_DESC, &dv)) { close(fd); continue; }
        unsigned vid = dv.idVendor[0] | dv.idVendor[1] << 8, pid = dv.idProduct[0] | dv.idProduct[1] << 8;
        unsigned bcd = dv.bcdUSB[0] | dv.bcdUSB[1] << 8;
        char sv[128] = "", sp[128] = "";
        for (int w = 0; w < 2; w++) {             /* noms donnes par l'appareil lui-meme (UTF-16 -> texte) */
          unsigned idx = w ? dv.iProduct : dv.iManufacturer;
          char *dst = w ? sp : sv;
          if (!idx) continue;
          unsigned char raw[256];
          struct usb_gen_descriptor gd;
          memset(&gd, 0, sizeof gd);
          memset(raw, 0, sizeof raw);
          gd.ugd_data = raw;
          gd.ugd_maxlen = sizeof raw;
          gd.ugd_string_index = (uint8_t)idx;
          gd.ugd_lang_id = 0x0409;
          if (ioctl(fd, USB_GET_STRING_DESC, &gd)) continue;
          unsigned n = raw[0], o = 0;                /* longueur annoncee (au plus 255) */
          for (unsigned i = 2; i + 1 < n && o < 120; i += 2) {
            unsigned ch = raw[i] | raw[i + 1] << 8;
            if (ch < 0x20) continue;
            if (ch < 0x80) dst[o++] = (char)ch;
            else if (ch < 0x800) { dst[o++] = (char)(0xc0 | ch >> 6); dst[o++] = (char)(0x80 | (ch & 63)); }
            else { dst[o++] = (char)(0xe0 | ch >> 12); dst[o++] = (char)(0x80 | ((ch >> 6) & 63)); dst[o++] = (char)(0x80 | (ch & 63)); }
          }
          dst[o] = 0;
          while (o && dst[o - 1] == ' ') dst[--o] = 0;
          for (char *p = dst; *p; p++) if (*p == '\t' || *p == '\n') *p = ' ';
        }
        int icls[8], nic = 0;
        unsigned power = 0, selfp = 0;
        {                                         /* configuration : classes des interfaces, consommation */
          static unsigned char cd[2048];
          struct usb_gen_descriptor gd;
          memset(&gd, 0, sizeof gd);
          gd.ugd_data = cd;
          gd.ugd_maxlen = sizeof cd;
          gd.ugd_config_index = 0;
          if (!ioctl(fd, USB_GET_FULL_DESC, &gd)) {
            unsigned n = gd.ugd_actlen && gd.ugd_actlen < sizeof cd ? gd.ugd_actlen : (cd[2] | cd[3] << 8);
            if (n > sizeof cd) n = sizeof cd;
            if (n >= 9 && cd[1] == 2) { power = cd[8] * (bcd >= 0x300 ? 8u : 2u); selfp = (cd[7] & 0x40) != 0; }
            for (unsigned o = 0; o + 2 <= n && nic < 8;) {
              unsigned dl = cd[o];
              if (dl < 2 || o + dl > n) break;
              if (cd[o + 1] == 4 && dl >= 9 && cd[o + 3] == 0) icls[nic++] = cd[o + 5];   /* interface, reglage 0 */
              o += dl;
            }
          }
        }
        char drv[160] = "";                       /* pilotes attaches (umass, uhid, ukbd...) si la console le dit */
        for (int i = 0; i < nic; i++) {
          char name[32] = "";
          struct usb_gen_descriptor gd;
          memset(&gd, 0, sizeof gd);
          gd.ugd_data = name;
          gd.ugd_maxlen = sizeof name - 1;
          gd.ugd_iface_index = (uint8_t)i;
          if (ioctl(fd, USB_GET_IFACE_DRIVER, &gd) || !name[0]) continue;
          name[strcspn(name, ": ")] = 0;           /* « umass0: <description> » -> « umass0 » */
          if (strstr(drv, name)) continue;
          size_t l = strlen(drv);
          snprintf(drv + l, sizeof drv - l, "%s%s", l ? "," : "", name);
        }
        close(fd);
        char cls[48] = "";
        for (int i = 0; i < nic; i++) { size_t l = strlen(cls); snprintf(cls + l, sizeof cls - l, "%s%d", l ? "," : "", icls[i]); }
        unsigned speed = bcd >= 0x310 ? 5 : bcd >= 0x300 ? 4 : bcd >= 0x200 ? 3 : bcd ? 2 : 0;   /* d'apres la norme annoncee */
        if (len + 600 > cap) { char *nb = realloc(out, cap *= 2); if (!nb) break; out = nb; }
        /* noeud, bus, adresse, vid, pid, fabricant, produit, classe, sous-classe, classes d'interfaces,
           vitesse, consommation (mA, 0 : sa propre alimentation), ports (concentrateur), pilotes */
        len += (size_t)snprintf(out + len, cap - len, "%s\t%u\t%u\t%04x\t%04x\t%s\t%s\t%u\t%u\t%s\t%u\t%u\t%u\t%s\n",
                                de->d_name, bus, addr, vid, pid, sv, sp, dv.bDeviceClass, dv.bDeviceSubClass, cls, speed,
                                selfp ? 0 : power, dv.bDeviceClass == 9 ? 1u : 0u, drv);
      }
      if (dd) closedir(dd);
    } else {                                     /* systeme : firmware, version, demarrage */
      char ver[256] = "", ost[64] = "";
      size_t l1 = sizeof ver, l2 = sizeof ost;
      sysctlbyname("kern.version", ver, &l1, NULL, 0);
      sysctlbyname("kern.ostype", ost, &l2, NULL, 0);
      ver[strcspn(ver, "\n")] = 0;
      struct timeval bt = { 0, 0 };
      size_t l3 = sizeof bt;
      sysctlbyname("kern.boottime", &bt, &l3, NULL, 0);
      uint32_t fw = kernel_get_fw_version();
      len = (size_t)snprintf(out, cap, "firmware\t%x.%02x\nversion\t%s %s\ndemarre\t%lld\n", (fw >> 24) & 0xff, (fw >> 16) & 0xff, ost, ver, (long long)bt.tv_sec);
    }
    dir_send_all(c, out, len);
    free(out);
    close(c);
    return NULL;
  }
  if (!strncmp(path, "?st ", 4)) {              /* infos d'un element (si l'application ne peut pas les lire) */
    struct stat st;
    char out[200];
    int len = lstat(path + 4, &st) ? snprintf(out, sizeof out, "-1\n")
      : snprintf(out, sizeof out, "%o %lld %lld %u %u %llu %llu\n", (unsigned)st.st_mode, (long long)st.st_size,
                 (long long)st.st_mtime, (unsigned)st.st_uid, (unsigned)st.st_gid,
                 (unsigned long long)st.st_ino, (unsigned long long)st.st_rdev);
    dir_send_all(c, out, (size_t)len);
    close(c);
    return NULL;
  }
  if (!strncmp(path, "?rd ", 4)) {              /* lecture d'un morceau de fichier : « ?rd debut taille chemin » */
    struct timeval lt = { 30, 0 };
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &lt, sizeof lt);
    long long off = 0;
    long want = 0;
    int pos = 0;
    if (sscanf(path + 4, "%lld %ld %n", &off, &want, &pos) >= 2 && pos > 0 && want > 0 && want <= (8 << 20) && off >= 0) {
      if (mt_is(path + 4 + pos) || pc_is(path + 4 + pos)) {   /* fichier du telephone ou du PC */
        char *b = malloc((size_t)want);
        long r = !b ? -1 : pc_is(path + 4 + pos) ? pc_pread(path + 4 + pos, off, b, want) : mtp_pread(path + 4 + pos, off, b, want);
        if (r > 0) dir_send_all(c, b, (size_t)r);
        free(b);
        close(c);
        return NULL;
      }
      int fd = open(path + 4 + pos, O_RDONLY | O_NONBLOCK);   /* un peripherique ne bloque jamais */
      char *b = fd >= 0 ? malloc((size_t)want) : NULL;
      if (b) {
        ssize_t r = pread(fd, b, (size_t)want, off);
        if (r > 0) dir_send_all(c, b, (size_t)r);
      }
      free(b);
      if (fd >= 0) close(fd);
    }
    close(c);
    return NULL;
  }
  DIR *d = n ? opendir(path) : NULL;
  if (d) {
    struct dirent *e;
    size_t cap = 16384, len = 0;
    char *out = malloc(cap);
    while (out && (e = readdir(d))) {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
      int t = e->d_type;
      if (t == DT_UNKNOWN) {                     /* certains disques (exFAT) ne le disent pas */
        char full[1400];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", path, e->d_name);
        if (!lstat(full, &st))
          t = S_ISDIR(st.st_mode) ? DT_DIR : S_ISLNK(st.st_mode) ? DT_LNK : S_ISCHR(st.st_mode) ? DT_CHR
            : S_ISBLK(st.st_mode) ? DT_BLK : S_ISFIFO(st.st_mode) ? DT_FIFO : S_ISSOCK(st.st_mode) ? DT_SOCK : DT_REG;
      }
      /* type : d dossier, l lien, c/b peripherique, p tube, s prise, f fichier */
      char k = t == DT_DIR ? 'd' : t == DT_LNK ? 'l' : t == DT_CHR ? 'c' : t == DT_BLK ? 'b'
             : t == DT_FIFO ? 'p' : t == DT_SOCK ? 's' : 'f';
      if (len + 600 > cap) { char *nb = realloc(out, cap *= 2); if (!nb) break; out = nb; }
      len += (size_t)snprintf(out + len, cap - len, "%c %s\n", k, e->d_name);
    }
    closedir(d);
    if (out) dir_send_all(c, out, len);
    free(out);
  }
  close(c);
  return NULL;
}
static void *dir_server(void *arg) {
  (void)arg;
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) return NULL;
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a = { 0 };
  a.sin_family = AF_INET;
  a.sin_port = htons(DIR_PORT);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int bound = 0;
  for (int i = 0; i < 40 && !(bound = !bind(s, (struct sockaddr *)&a, sizeof a)); i++) usleep(250 * 1000);   /* ancien bootstrap */
  if (!bound || listen(s, 16)) { logf("dossiers : service local indisponible (%d)", errno); close(s); return NULL; }
  for (;;) {
    int c = accept(s, NULL, NULL);
    if (c < 0) { usleep(100 * 1000); continue; }
    pthread_t t;
    if (pthread_create(&t, NULL, dir_client, (void *)(intptr_t)c)) close(c);
    else pthread_detach(t);
  }
  return NULL;
}

static pid_t gpu_pid(void) {
  int app = sceSystemServiceGetAppIdOfRunningBigApp();
  char tid[32] = { 0 };
  if (app <= 0 || sceSystemServiceGetAppTitleId(app, tid) || strcmp(tid, GPU_ID)) return -1;
  return pid_by_name("eboot.bin");
}

/* ouverture d'une application */
static int launch_title(const char *title_id) {
  app_launch_ctx_t ctx = { 0 };
  char *argv[] = { NULL };
  int app_id, err;
  if ((err = sceUserServiceGetForegroundUser(&ctx.user_id))) return err;
  if ((app_id = sceSystemServiceGetAppIdOfRunningBigApp()) > 0) {
    sceSystemServiceKillApp(app_id, -1, 0, 0);
    usleep(300 * 1000);
  }
  ctx.structsize = sizeof ctx;
  err = sceSystemServiceLaunchApp(title_id, argv, &ctx);
  logf("lancement de %s : %d", title_id, err);
  return err < 0 ? err : 0;
}

static int alive(pid_t pid) { return pid > 0 && (kill(pid, 0) == 0 || errno != ESRCH); }

static pid_t pid_by_name(const char *name) {      /* liste des processus du systeme */
  int mib[4] = { 1 /* CTL_KERN */, 14 /* KERN_PROC */, 8 /* KERN_PROC_PROC */, 0 };
  size_t len = 0;
  pid_t found = -1;
  for (int tries = 0; tries < 4; tries++) {
    if (sysctl(mib, 4, NULL, &len, NULL, 0)) return -1;
    len += len / 2 + 65536;                      /* la liste peut grandir entre les deux appels */
    unsigned char *buf = malloc(len);
    if (!buf) return -1;
    if (sysctl(mib, 4, buf, &len, NULL, 0)) { free(buf); continue; }
    for (unsigned char *p = buf; p + 460 < buf + len;) {
      int size = *(int *)p;
      if (size <= 0) break;
      if (!strcmp((const char *)p + 447, name)) found = *(pid_t *)(p + 72);
      p += size;
    }
    free(buf);
    break;
  }
  return found;
}

/* ------------------------------------------------------------------ */
/* Copies, deplacements et suppressions, faits ici (le bootstrap        */
/* continue meme si l'ecran se ferme ou qu'un jeu est lance). Demande : */
/* fichier xjob (operation, source, destination, nouveau nom).          */
/* Progression : cache/xprog. Annulation : cache/xcancel.               */
/* ------------------------------------------------------------------ */
#define XJOB    DATA_DIR "/xjob"
#define XPROG   DATA_DIR "/cache/xprog"
#define XCANCEL DATA_DIR "/cache/xcancel"

/* tout le disque de la console (le bootstrap a les droits root) ; chemin propre, jamais « .. » */
static int xp_allowed(const char *p) {
  if (!p || p[0] != '/' || strstr(p, "/../") || strstr(p, "/./") || strstr(p, "//")) return 0;
  size_t l = strlen(p);
  if (l >= 3 && !strcmp(p + l - 3, "/..")) return 0;
  return 1;
}
/* zones du systeme : lues et copiees, jamais modifiees (la console ne demarrerait plus) */
static int xp_protected(const char *p) {
  static const char *const SYS[] = { "/system", "/system_ex", "/system_data", "/system_tmp", "/preinst", "/preinst2",
                                     "/dev", "/proc", "/usr", "/update", "/user/system", "/user/home", "/mnt/sandbox" };
  for (size_t i = 0; i < sizeof SYS / sizeof SYS[0]; i++) {
    size_t l = strlen(SYS[i]);
    if (!strncmp(p, SYS[i], l) && (p[l] == '/' || !p[l])) return 1;
  }
  return 0;
}
static int xp_real_ok(const char *p) { (void)p; return 1; }   /* tout le disque : les liens aussi */
/* dossiers vitaux : les supprimer, deplacer, renommer ou changer leurs droits casserait la
   console ou effacerait tout un disque. Refuses dans tous les cas (leur contenu reste modifiable,
   avec avertissement dans l'interface). */
static int kstuff_on(void);
static int xp_critical(const char *p) {
  if (!p || !p[0] || !strcmp(p, "/")) return 1;
  int depth = 0;
  for (const char *c = p; *c; c++) depth += *c == '/';
  if (depth == 1) return 1;                       /* /system, /user, /data, /mnt, /dev... */
  if (!strncmp(p, "/mnt/", 5) && depth == 2) return 1;   /* un disque branche entier */
  static const char *const K[] = { "/user/app", "/user/appmeta", "/user/patch", "/user/addcont", "/user/home", "/user/system",
                                   "/user/savedata", "/user/license", "/system_ex/app", "/system/common", "/system/priv",
                                   "/system/vsh", "/system/sys", "/system_data/priv", "/data/etaHEN" };
  for (size_t i = 0; i < sizeof K / sizeof *K; i++) if (!strcmp(p, K[i])) return 1;
  return 0;
}

static struct { long long done, total; time_t t0; char file[256]; int files; } XP;
static time_t xp_last;
static char xp_state[200];                       /* dernier etat ecrit */
static int xp_quiet_fini;                        /* relais : une etape finie ne termine pas l'operation */
static void xp_write(const char *state) {
  snprintf(xp_state, sizeof xp_state, "%s", state);
  if (xp_quiet_fini && !strcmp(state, "fini")) state = "encours";
  char tmp[] = XPROG ".tmp";
  FILE *f = fopen(tmp, "w");
  if (!f) return;
  long sec = (long)(time(NULL) - XP.t0);
  long long speed = sec > 0 ? XP.done / sec : 0;
  fprintf(f, "%s\n%lld\n%lld\n%lld\n%d\n%s\n", state, XP.done, XP.total, speed, XP.files, XP.file);
  fclose(f);
  rename(tmp, XPROG);
}
static int xp_cancelled(void) { struct stat st; return !stat(XCANCEL, &st); }
#include "xpc.c"
#include "xmtp.c"

static long long xp_size(const char *p, int *files) {        /* taille totale (dossier : recursif) */
  struct stat st;
  if (lstat(p, &st)) return 0;
  if (!S_ISDIR(st.st_mode)) { (*files)++; return st.st_size; }
  long long t = 0;
  DIR *d = opendir(p);
  struct dirent *e;
  while (d && (e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char c[1024];
    snprintf(c, sizeof c, "%s/%s", p, e->d_name);
    t += xp_size(c, files);
  }
  if (d) closedir(d);
  return t;
}

static int xp_copy_file(const char *src, const char *dst, mode_t mode) {
  int in = open(src, O_RDONLY), out = in < 0 ? -1 : open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode & 0777);
  if (in < 0 || out < 0) { if (in >= 0) close(in); return -1; }
  static char *buf;
  if (!buf) buf = malloc(4 << 20);
  int rc = buf ? 0 : -1;
  snprintf(XP.file, sizeof XP.file, "%s", strrchr(src, '/') ? strrchr(src, '/') + 1 : src);
  while (!rc) {
    ssize_t n = read(in, buf, 4 << 20);
    if (n == 0) break;
    if (n < 0) { rc = -1; break; }
    for (ssize_t w = 0; w < n;) {
      ssize_t k = write(out, buf + w, n - w);
      if (k <= 0) { rc = -1; break; }        /* disque plein ou retire */
      w += k;
    }
    XP.done += n;
    if (time(NULL) != xp_last) { xp_last = time(NULL); xp_write("encours"); }
    if (xp_cancelled()) rc = -2;
  }
  close(in);
  if (close(out)) rc = rc ? rc : -1;
  if (rc) remove(dst);                         /* pas de fichier a moitie copie */
  return rc;
}

static int xp_copy(const char *src, const char *dst) {      /* 0, -1 erreur, -2 annule */
  struct stat st;
  if (lstat(src, &st)) return -1;
  if (!S_ISDIR(st.st_mode)) { int r = xp_copy_file(src, dst, st.st_mode); if (!r) XP.files++; return r; }
  if (mkdir(dst, 0777) && errno != EEXIST) return -1;
  DIR *d = opendir(src);
  if (!d) return -1;
  struct dirent *e;
  int rc = 0;
  while (!rc && (e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char a[1024], b[1024];
    snprintf(a, sizeof a, "%s/%s", src, e->d_name);
    snprintf(b, sizeof b, "%s/%s", dst, e->d_name);
    rc = xp_copy(a, b);
  }
  closedir(d);
  return rc;
}

static int xp_delete(const char *p) {
  struct stat st;
  if (lstat(p, &st)) return 0;
  if (!S_ISDIR(st.st_mode)) return unlink(p);
  /* dossier aux droits fermes (cree par une appli sans droits complets) : on l'ouvre d'abord,
     sinon son contenu ne peut pas etre efface */
  if ((st.st_mode & 0700) != 0700 || access(p, W_OK | X_OK)) chmod(p, 0777);
  DIR *d = opendir(p);
  struct dirent *e;
  int rc = 0;
  while (d && (e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char c[1024];
    snprintf(c, sizeof c, "%s/%s", p, e->d_name);
    rc |= xp_delete(c);
  }
  if (d) closedir(d);
  return rmdir(p) | rc;
}

/* sauvegarde d'un disque de /dev (sflash0, lecteur de disques cd0...) : une seule lecture complete ; l'empreinte
   SHA-256 est calculee au passage et enregistree a cote de l'image (<image>.sha256). Le lecteur signale lui-meme
   un secteur illisible (la copie s'arrete alors en erreur). */
static void xp_dump(const char *src, const char *dst_dir) {
  int in = open(src, O_RDONLY);
  if (in < 0) { xp_write("erreur:lecture du peripherique impossible"); logf("sauvegarde : %s illisible (%d)", src, errno); return; }
  off_t size = 0;
  if (ioctl(in, DIOCGMEDIASIZE, &size) || size <= 0) {
    close(in);
    xp_write(!strncmp(strrchr(src, '/') + 1, "cd", 2) ? "erreur:aucun disque dans le lecteur" : "erreur:ce peripherique n'est pas un disque");
    return;
  }
  char m[1024];
  snprintf(m, sizeof m, "%s", dst_dir);
  for (char *q = m + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(m, 0777); *q = '/'; }
  mkdir(m, 0777);
  struct statvfs v;
  if (!statvfs(dst_dir, &v) && (long long)v.f_bavail * (long long)v.f_frsize < (long long)size) {
    close(in); xp_write("erreur:pas assez de place"); return;
  }
  time_t now = time(NULL);
  struct tm tm;
  localtime_r(&now, &tm);
  char dst[1200];
  const char *dn = strrchr(src, '/') + 1;          /* lecteur de disques (cd0) : image ISO */
  snprintf(dst, sizeof dst, "%s/%s-%04d%02d%02d-%02d%02d%02d.%s", dst_dir, dn,
           tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, strncmp(dn, "cd", 2) ? "bin" : "iso");
  snprintf(XP.file, sizeof XP.file, "%s", strrchr(dst, '/') + 1);
  XP.total = (long long)size;
  logf("sauvegarde : %s (%lld octets) -> %s", src, (long long)size, dst);
  int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  static unsigned char *a;
  if (!a) a = malloc(1 << 20);
  if (out < 0 || !a) { close(in); if (out >= 0) close(out); xp_write("erreur:ecriture impossible"); return; }
  int rc = 0;
  long long left = size;
  Sha256 hs;
  sha256_init(&hs);
  xp_write("encours");
  while (left > 0 && !rc) {
    ssize_t want = left > (1 << 20) ? (1 << 20) : (ssize_t)left;
    ssize_t r = read(in, a, want);
    if (r <= 0) { rc = -1; break; }
    sha256_update(&hs, a, (size_t)r);
    for (ssize_t w = 0; w < r;) { ssize_t k = write(out, a + w, r - w); if (k <= 0) { rc = -1; break; } w += k; }
    left -= r; XP.done += r;
    if (time(NULL) != xp_last) { xp_last = time(NULL); xp_write("encours"); }
    if (xp_cancelled()) rc = -2;
  }
  close(in);
  if (close(out) && !rc) rc = -1;
  if (rc == -2) { remove(dst); xp_write("annule"); return; }
  if (rc) { remove(dst); xp_write("erreur:copie interrompue"); logf("sauvegarde : echec de lecture ou d'ecriture a %lld octets", XP.done); return; }
  char hx[65], hp[1300];
  sha256_final_hex(&hs, hx);
  snprintf(hp, sizeof hp, "%s.sha256", dst);
  FILE *hf = fopen(hp, "w");
  if (hf) { fprintf(hf, "%s  %s\n", hx, strrchr(dst, '/') + 1); fclose(hf); }
  xp_write("fini");
  logf("sauvegarde : terminee (%lld octets, %ld s, SHA-256 %s)", (long long)size, (long)(time(NULL) - XP.t0), hx);
}

static char xp_newname[1024];                     /* nom a donner a la destination (copie en double) */
/* telephone <-> PC : relais par un dossier temporaire de la console (copie, puis envoi, puis
   suppression de l'original pour un deplacement) ; rien n'est garde a moitie */
static void xp_bridge(const char *op, const char *src, const char *dst_dir, const char *dst) {
  const char *tmp = DATA_DIR "/cache/relais";
  const char *base = strrchr(dst, '/') ? strrchr(dst, '/') + 1 : dst;
  char mid[1100];
  snprintf(mid, sizeof mid, "%s/%s", tmp, base);
  xp_delete(tmp);
  mkdir(tmp, 0777);
  logf("relais : %s -> console -> %s/%s", src, dst_dir, base);
  xp_quiet_fini = 1;                             /* 1) vers la console */
  if (mt_is(src)) mtp_job_copy(src, tmp, mid, 0);
  else pc_job("copy", src, tmp, mid, "");
  if (strcmp(xp_state, "fini")) { xp_quiet_fini = 0; xp_delete(tmp); logf("relais : arrete (%s)", xp_state); return; }
  int move = !strcmp(op, "move");               /* 2) de la console vers la destination */
  xp_quiet_fini = move;
  if (mt_is(dst_dir)) mtp_job("copy", mid, dst_dir, dst, "");
  else pc_job("copy", mid, dst_dir, dst, "");
  int ok = !strcmp(xp_state, "fini");
  xp_quiet_fini = 0;
  if (ok && move) {                              /* 3) deplacer : l'original est retire */
    if (mt_is(src)) mtp_job("delete", src, "", "", "");
    else pc_job("delete", src, "", "", "");
    if (strcmp(xp_state, "fini")) xp_write("erreur:copie faite, original pas entierement supprime");
  } else if (!ok && move) xp_write(xp_state);   /* etat d'erreur deja pret : on le rend final */
  xp_delete(tmp);
  logf("relais : %s", ok ? "termine" : xp_state);
}
static void xp_run(const char *op, const char *src, const char *dst_dir) {
  memset(&XP, 0, sizeof XP);
  XP.t0 = time(NULL);
  remove(XCANCEL);
  const char *base = strrchr(src, '/') ? strrchr(src, '/') + 1 : src;
  if (xp_newname[0] && !strchr(xp_newname, '/') && strcmp(xp_newname, "..") && strcmp(xp_newname, ".")) base = xp_newname;
  char dst[1024];
  snprintf(dst, sizeof dst, "%s/%s", dst_dir, base);
  struct stat st;
  if (!strcmp(op, "query")) {                     /* essai : reponse du service des dossiers dans cache/xq */
    char *o;
    size_t l;
    if (!mtp_query(src, &o, &l)) { put_file(DATA_DIR "/cache/xq", (const uint8_t *)o, l, 0666); free(o); }
    xp_write("fini");
    return;
  }
  if (pc_is(src) || pc_is(dst_dir)) {             /* PC du reseau local : copier, deplacer, supprimer, renommer, dossier */
    if (mt_is(src) || mt_is(dst_dir)) {          /* telephone <-> PC : relais par la console */
      if ((strcmp(op, "copy") && strcmp(op, "move")) || (mt_is(src) && mt_is(dst_dir)) || (pc_is(src) && pc_is(dst_dir))) {
        xp_write("erreur:operation impossible sur le telephone");
        return;
      }
      xp_bridge(op, src, dst_dir, dst);
      return;
    }
    if (!xp_allowed(src) || (dst_dir[0] && !xp_allowed(dst_dir))) { xp_write("erreur:emplacement non autorise"); return; }
    pc_job(op, src, dst_dir, dst, xp_newname);
    return;
  }
  if (mt_is(src) || mt_is(dst_dir)) {             /* telephone (MTP) : copier, deplacer, supprimer, renommer, dossier */
    if (!xp_allowed(src) || (dst_dir[0] && !xp_allowed(dst_dir))) { xp_write("erreur:emplacement non autorise"); return; }
    mtp_job(op, src, dst_dir, dst, xp_newname);
    return;
  }
  if (!strcmp(op, "dumper")) {                    /* copie d'un jeu (disque ou installe) : ps5-app-dumper vers une cle USB */
    /* deja lance ? son interface web ecoute sur 8081 (ou un des ports suivants) */
    for (int port = 8081; port <= 8090; port++) {  /* d'autres services ecoutent aussi par ici : on lit leur page */
      int sk = socket(AF_INET, SOCK_STREAM, 0);
      if (sk < 0) continue;
      struct timeval tv = { 1, 0 };
      setsockopt(sk, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      setsockopt(sk, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
      struct sockaddr_in a = { 0 };
      a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      int up = 0;
      if (!connect(sk, (struct sockaddr *)&a, sizeof a)) {
        static const char rq[] = "GET / HTTP/1.0\r\nHost: localhost\r\n\r\n";
        char pg[4097];
        size_t n = 0;
        if (send(sk, rq, sizeof rq - 1, 0) > 0)
          for (ssize_t r; n < sizeof pg - 1 && (r = recv(sk, pg + n, sizeof pg - 1 - n, 0)) > 0;) n += (size_t)r;
        pg[n] = 0;
        for (char *c = pg; *c; c++) *c = (char)tolower((unsigned char)*c);
        up = strstr(pg, "dumper") != NULL;
      }
      close(sk);
      if (up) { logf("ps5-app-dumper deja lance (port %d)", port); xp_write("fini"); return; }
    }
    /* le payload : le plus recent « ps5-app-dumper*.elf » trouve sur la console */
    static const char *const DIRS[] = { "/data/payloads", "/data/etaHEN/payloads", "/data/homebrew/ps5-app-dumper", "/data/homebrew",
                                        "/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3", "/mnt/usb0/homebrew/ps5-app-dumper",
                                        "/mnt/usb1/homebrew/ps5-app-dumper", "/mnt/ext0/homebrew/ps5-app-dumper", "/mnt/ext1/homebrew/ps5-app-dumper" };
    char best[600] = "", bestname[256] = "";
    for (size_t i = 0; i < sizeof DIRS / sizeof *DIRS; i++) {
      DIR *dd = opendir(DIRS[i]);
      struct dirent *de;
      while (dd && (de = readdir(dd))) {
        size_t l = strlen(de->d_name);
        if (strncasecmp(de->d_name, "ps5-app-dumper", 14) || l < 5 || strcasecmp(de->d_name + l - 4, ".elf")) continue;
        if (strcmp(de->d_name, bestname) > 0) {
          snprintf(bestname, sizeof bestname, "%s", de->d_name);
          snprintf(best, sizeof best, "%s/%s", DIRS[i], de->d_name);
        }
      }
      if (dd) closedir(dd);
    }
    if (!best[0]) { xp_write("erreur:ps5-app-dumper introuvable"); logf("ps5-app-dumper introuvable sur la console"); return; }
    int fd = open(best, O_RDONLY);
    int s9 = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a9 = { 0 };
    a9.sin_family = AF_INET; a9.sin_port = htons(9021); a9.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd < 0 || s9 < 0 || connect(s9, (struct sockaddr *)&a9, sizeof a9)) {
      if (fd >= 0) close(fd);
      if (s9 >= 0) close(s9);
      xp_write(fd < 0 ? "erreur:lecture impossible" : "erreur:chargeur ELF injoignable (port 9021)"); return;
    }
    snprintf(XP.file, sizeof XP.file, "%s", bestname);
    xp_write("encours");
    static char db[1 << 16];
    int ok = 1;
    for (ssize_t r; ok && (r = read(fd, db, sizeof db)) > 0;)
      for (ssize_t w = 0; w < r;) { ssize_t k = send(s9, db + w, (size_t)(r - w), 0); if (k <= 0) { ok = 0; break; } w += k; }
    close(fd); close(s9);
    xp_write(ok ? "fini" : "erreur:envoi interrompu");
    logf("ps5-app-dumper : %s lance%s", best, ok ? "" : " (envoi interrompu)");
    return;
  }
  if (!strcmp(op, "uninstall")) {                 /* desinstaller XPLORER + (OPTIONS), puis redemarrer si demande */
    int reboot_after = !strcmp(dst_dir, "reboot");
    xp_write("encours");
    logf("desinstallation demandee%s", reboot_after ? " (puis redemarrage)" : "");
    int app = sceSystemServiceGetAppIdOfRunningBigApp();
    char tid[32] = { 0 };
    if (app > 0 && !sceSystemServiceGetAppTitleId(app, tid) && !strcmp(tid, GPU_ID)) sceSystemServiceKillApp(app, -1, 0, 0);
    for (int i = 0; i < 50; i++) {                /* la tuile doit etre fermee, sinon le systeme refuse */
      int a2 = sceSystemServiceGetAppIdOfRunningBigApp();
      char t2[32] = { 0 };
      if (a2 > 0) sceSystemServiceGetAppTitleId(a2, t2);
      if (a2 <= 0 || strcmp(t2, GPU_ID)) break;
      usleep(100 * 1000);
    }
    usleep(1500 * 1000);
    sceAppInstUtilInitialize();
    logf("desinstallation : demande au systeme (%d)", sceAppInstUtilAppUnInstall(GPU_ID));
    sleep(2);
    xp_delete("/user/app/" GPU_ID);
    xp_delete("/user/appmeta/" GPU_ID);
    if (gpu_mounted()) logf("desinstallation : demontage (%d)", unmount(GPU_MNT, MNT_FORCE) ? errno : 0);
    if (!gpu_mounted()) {
      remount_system_ex_rw();
      xp_delete(GPU_MNT);
      xp_delete(GPU_DIR);
    }
    logf("desinstallation : inscription retiree des bases (%d lignes)", unregister_app(GPU_ID));
    {                                             /* dossier de travail : tout, sauf les fichiers de l'utilisateur */
      DIR *dd = opendir(DATA_DIR);
      struct dirent *de;
      while (dd && (de = readdir(dd))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..") || !strcmp(de->d_name, "sauvegardes") ||
            !strcmp(de->d_name, "captures") || !strcmp(de->d_name, "extraits") || !strcmp(de->d_name, "xplorer.log")) continue;
        char c[512];
        snprintf(c, sizeof c, DATA_DIR "/%s", de->d_name);
        xp_delete(c);
      }
      if (dd) closedir(dd);
    }
    logf("desinstallation terminee (sauvegardes, captures et extraits gardes dans " DATA_DIR ")");
    if (reboot_after) {
      notify("XPLORER + désinstallé : redémarrage de la console…");
      sleep(3);
      int r = sceSystemServiceRequestReboot();
      logf("redemarrage demande (%d)", r);
      if (r) logf("redemarrage, second essai (%d)", sceSystemStateMgrReboot());
    } else notify("XPLORER + désinstallé : redémarre la console pour retirer la tuile");
    sleep(1);
    _exit(0);
  }
  /* garde-fous : chemins propres, et jamais toucher aux dossiers vitaux eux-memes */
  int touches_src = !strcmp(op, "delete") || !strcmp(op, "move") || !strcmp(op, "rename") || !strcmp(op, "chmod") ||
                    !strcmp(op, "write") || !strcmp(op, "patch");
  if (touches_src && (!xp_allowed(src) || xp_critical(src))) {
    xp_write(xp_allowed(src) ? "erreur:dossier essentiel de la console, operation refusee" : "erreur:emplacement non autorise");
    logf("refuse : %s sur %s (dossier vital ou chemin invalide)", op, src);
    return;
  }
  if (touches_src && !strncmp(src, "/dev/", 5)) {   /* peripheriques (flash, disques) : lecture seulement */
    xp_write("erreur:emplacement non autorise"); logf("refuse : %s sur un peripherique (%s)", op, src); return;
  }
  if (!strcmp(op, "rename") && (!xp_allowed(xp_newname) || xp_critical(xp_newname))) { xp_write("erreur:nom invalide"); return; }
  if ((!strcmp(op, "mkdir") || !strcmp(op, "extract")) && !xp_allowed(dst_dir)) { xp_write("erreur:emplacement non autorise"); return; }
  if ((!strcmp(op, "extract") || !strcmp(op, "mount")) && !xp_allowed(src)) { xp_write("erreur:emplacement non autorise"); return; }
  if (!strcmp(op, "dump")) {                      /* sauvegarde d'un disque de /dev, lecture seule */
    if (strncmp(src, "/dev/", 5) || !xp_allowed(src) || !xp_allowed(dst_dir) || xp_protected(dst_dir)) { xp_write("erreur:emplacement non autorise"); return; }
    xp_dump(src, dst_dir);
    return;
  }
  if (!strcmp(op, "elf")) {                       /* payload : envoye au chargeur ELF de la console (port 9021) */
    {                                             /* kstuff deja actif : le renvoyer ferait planter la console */
      char low[256];
      size_t k = 0;
      for (; base[k] && k < sizeof low - 1; k++) low[k] = (char)tolower((unsigned char)base[k]);
      low[k] = 0;
      if (strstr(low, "kstuff") && kstuff_on() != 0) {   /* actif, ou test impossible : on ne prend pas le risque */
        xp_write("erreur:kstuff deja actif");
        logf("payload refuse : %s, kstuff est deja charge", src);
        return;
      }
    }
    int fd = open(src, O_RDONLY);
    struct stat es;
    if (fd < 0 || fstat(fd, &es) || es.st_size <= 0 || es.st_size > 256LL * 1024 * 1024) {
      if (fd >= 0) close(fd);
      xp_write("erreur:lecture impossible"); return;
    }
    int s9 = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a9 = { 0 };
    a9.sin_family = AF_INET;
    a9.sin_port = htons(9021);
    a9.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s9 < 0 || connect(s9, (struct sockaddr *)&a9, sizeof a9)) {
      if (s9 >= 0) close(s9);
      close(fd);
      xp_write("erreur:chargeur ELF injoignable (port 9021)"); logf("payload : chargeur injoignable (%d)", errno); return;
    }
    snprintf(XP.file, sizeof XP.file, "%s", base);
    XP.total = es.st_size;
    xp_write("encours");
    static char eb[1 << 16];
    int ok = 1;
    for (ssize_t r; ok && (r = read(fd, eb, sizeof eb)) > 0;) {
      for (ssize_t w = 0; w < r;) { ssize_t k = send(s9, eb + w, (size_t)(r - w), 0); if (k <= 0) { ok = 0; break; } w += k; }
      XP.done += r;
    }
    close(fd);
    close(s9);
    xp_write(ok ? "fini" : "erreur:envoi interrompu");
    logf("payload : %s envoye au port 9021 (%lld octets)%s", src, XP.done, ok ? "" : " (interrompu)");
    return;
  }
  if (!strcmp(op, "patch")) {                     /* octets modifies (editeur hexadecimal), original garde en .orig */
    FILE *pf = fopen(DATA_DIR "/cache/xpatch", "r");
    if (!pf) { xp_write("erreur:introuvable"); return; }
    struct stat ps;
    if (lstat(src, &ps) || !S_ISREG(ps.st_mode)) { fclose(pf); xp_write("erreur:introuvable"); return; }
    char orig[1100];
    snprintf(orig, sizeof orig, "%s.orig", src);
    struct stat os;
    if (lstat(orig, &os) && xp_copy_file(src, orig, ps.st_mode)) { fclose(pf); xp_write("erreur:copie impossible (disque plein ou retire ?)"); return; }
    int fd = open(src, O_WRONLY);
    if (fd < 0) { fclose(pf); xp_write("erreur:ecriture impossible"); return; }
    char line[4200];
    long long changed = 0;
    int ok = 1;
    while (ok && fgets(line, sizeof line, pf)) {  /* « debut octets-en-hexa » */
      long long off = -1;
      char hex[4100] = "";
      if (sscanf(line, "%lld %4095s", &off, hex) != 2 || off < 0) continue;
      unsigned char bytes[2048];
      int nb = 0;
      for (int i = 0; hex[i] && hex[i + 1] && nb < (int)sizeof bytes; i += 2) {
        unsigned v;
        if (sscanf(hex + i, "%2x", &v) != 1) break;
        bytes[nb++] = (unsigned char)v;
      }
      if (nb && pwrite(fd, bytes, (size_t)nb, off) != nb) ok = 0;
      changed += nb;
    }
    fclose(pf);
    close(fd);
    remove(DATA_DIR "/cache/xpatch");
    xp_write(ok ? "fini" : "erreur:ecriture impossible");
    logf("edition : %s, %lld octets modifies (original : %s)", src, changed, orig);
    return;
  }
  if (!strcmp(op, "rename")) {                     /* renommer : src = ancien chemin, 4e ligne = nouveau nom */
    if (xp_newname[0] != '/' || strstr(xp_newname, "/..")) { xp_write("erreur:nom invalide"); return; }
    if (lstat(src, &st)) { xp_write("erreur:introuvable"); return; }
    if (!lstat(xp_newname, &st)) { xp_write("erreur:existe deja a destination"); return; }
    if (rename(src, xp_newname)) { xp_write("erreur:renommage impossible"); logf("renommage refuse (%s -> %s, %d)", src, xp_newname, errno); return; }
    xp_write("fini"); logf("renomme : %s -> %s", src, xp_newname);
    return;
  }
  if (!strcmp(op, "mkdir")) {                      /* nouveau dossier : dst_dir = parent, 4e ligne = nom */
    char np[1200];
    if (!xp_newname[0] || strchr(xp_newname, '/')) { xp_write("erreur:nom invalide"); return; }
    snprintf(np, sizeof np, "%s/%s", strcmp(dst_dir, "/") ? dst_dir : "", xp_newname);
    if (!lstat(np, &st)) { xp_write("erreur:existe deja a destination"); return; }
    if (mkdir(np, 0777)) { xp_write("erreur:creation impossible"); logf("mkdir refuse (%s, %d)", np, errno); return; }
    xp_write("fini"); logf("nouveau dossier : %s", np);
    return;
  }
  if (!strcmp(op, "chmod")) {                      /* droits : src = chemin, dst_dir = mode en octal */
    long mode = strtol(dst_dir, NULL, 8);
    if (mode < 0 || mode > 07777) { xp_write("erreur:droits invalides"); return; }
    if (lstat(src, &st)) { xp_write("erreur:introuvable"); return; }
    if (chmod(src, (mode_t)mode)) { xp_write("erreur:droits refuses"); logf("chmod refuse (%s %lo, %d)", src, mode, errno); return; }
    xp_write("fini"); logf("droits : %s -> %lo", src, mode);
    return;
  }
  if (!strcmp(op, "mount")) {                      /* remonter en lecture-ecriture le disque qui contient src */
    int nm = getfsstat(NULL, 0, MNT_NOWAIT), best = -1;
    struct statfs *fs = nm > 0 ? calloc((size_t)nm, sizeof *fs) : NULL;
    if (fs) nm = getfsstat(fs, (long)(nm * sizeof *fs), MNT_NOWAIT);
    size_t bl = 0;
    for (int i = 0; fs && i < nm; i++) {           /* le point de montage le plus long qui contient src */
      size_t l = strlen(fs[i].f_mntonname);
      if (!strncmp(src, fs[i].f_mntonname, l) && (l == 1 || src[l] == '/' || !src[l]) && l >= bl) { bl = l; best = i; }
    }
    if (best < 0) { free(fs); xp_write("erreur:disque introuvable"); return; }
    if (!(fs[best].f_flags & MNT_RDONLY)) { logf("deja en ecriture : %s", fs[best].f_mntonname); free(fs); xp_write("fini"); return; }
    struct iovec iov[] = {
      { (void *)"from", 5 }, { fs[best].f_mntfromname, strlen(fs[best].f_mntfromname) + 1 },
      { (void *)"fspath", 7 }, { fs[best].f_mntonname, strlen(fs[best].f_mntonname) + 1 },
      { (void *)"fstype", 7 }, { fs[best].f_fstypename, strlen(fs[best].f_fstypename) + 1 },
    };
    int r = nmount(iov, 6, MNT_UPDATE);
    char mp[256]; snprintf(mp, sizeof mp, "%s", fs[best].f_mntonname);
    free(fs);
    if (r) { xp_write("erreur:remontage impossible (lecture seule verrouillee)"); logf("remontage refuse (%s, %d)", mp, errno); return; }
    xp_write("fini"); logf("remonte en ecriture : %s", mp);
    return;
  }
  if (!strcmp(op, "extract")) {                    /* extraire une archive (ZIP, 7z, tar, gz, xz, bz2...) dans dst_dir */
    if (lstat(src, &st) || !S_ISREG(st.st_mode)) { xp_write("erreur:introuvable"); return; }
    struct archive *ar = archive_read_new(), *ext = archive_write_disk_new();
    archive_read_support_filter_all(ar);
    archive_read_support_format_all(ar);
    archive_write_disk_set_options(ext, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_PERM |
                                        ARCHIVE_EXTRACT_SECURE_NODOTDOT | ARCHIVE_EXTRACT_SECURE_SYMLINKS);
    archive_write_disk_set_standard_lookup(ext);
    if (archive_read_open_filename(ar, src, 1 << 16) != ARCHIVE_OK) {
      logf("extraction : ouverture impossible (%s)", archive_error_string(ar));
      archive_read_free(ar); archive_write_free(ext);
      xp_write("erreur:archive illisible ou format non pris en charge"); return;
    }
    { char m[1300]; snprintf(m, sizeof m, "%s", dst_dir); for (char *q = m + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(m, 0777); *q = '/'; } mkdir(m, 0777); }
    XP.total = 0;
    xp_write("encours");
    struct archive_entry *ent;
    int rc = 0, r;
    while ((r = archive_read_next_header(ar, &ent)) == ARCHIVE_OK) {
      if (xp_cancelled()) { rc = -2; break; }
      char out[2300];
      snprintf(out, sizeof out, "%s/%s", dst_dir, archive_entry_pathname(ent));
      archive_entry_set_pathname(ent, out);
      const char *hl = archive_entry_hardlink(ent);
      if (hl) { char h2[2300]; snprintf(h2, sizeof h2, "%s/%s", dst_dir, hl); archive_entry_set_hardlink(ent, h2); }
      snprintf(XP.file, sizeof XP.file, "%s", strrchr(out, '/') ? strrchr(out, '/') + 1 : out);
      if (archive_write_header(ext, ent) == ARCHIVE_OK) {
        const void *buf; size_t sz; la_int64_t off;
        while ((r = archive_read_data_block(ar, &buf, &sz, &off)) == ARCHIVE_OK)
          if (archive_write_data_block(ext, buf, sz, off) != ARCHIVE_OK) { rc = -1; break; }
        if (r != ARCHIVE_EOF && r != ARCHIVE_OK) rc = -1;
        archive_write_finish_entry(ext);
        XP.files++; XP.done += archive_entry_size(ent);
      }
      if (time(NULL) != xp_last) { xp_last = time(NULL); xp_write("encours"); }
      if (rc) break;
    }
    if (r != ARCHIVE_EOF && r != ARCHIVE_OK && rc == 0) { rc = -1; logf("extraction : %s", archive_error_string(ar)); }
    archive_read_free(ar); archive_write_free(ext);
    if (rc == -2) { xp_write("annule"); logf("extraction annulee (%s)", src); return; }
    xp_write(rc ? "erreur:extraction incomplete (archive abimee ou disque plein ?)" : "fini");
    logf("extraction : %s -> %s (%d fichiers%s)", src, dst_dir, XP.files, rc ? ", incomplete" : "");
    return;
  }
  if (!strcmp(op, "write")) {                      /* editeur de texte : cache/xtext ecrit dans src, original en .orig */
    const char *cp = DATA_DIR "/cache/xtext";
    int cf = open(cp, O_RDONLY);
    if (cf < 0) { xp_write("erreur:introuvable"); return; }
    struct stat cs;
    fstat(cf, &cs);
    mode_t mode = 0644;
    if (!lstat(src, &st) && S_ISREG(st.st_mode)) {
      mode = st.st_mode & 0777;
      char orig[1100];
      snprintf(orig, sizeof orig, "%s.orig", src);
      struct stat os;
      if (lstat(orig, &os) && xp_copy_file(src, orig, st.st_mode)) { close(cf); xp_write("erreur:copie impossible (disque plein ou retire ?)"); return; }
    } else if (!lstat(src, &st)) { close(cf); xp_write("erreur:ce n'est pas un fichier"); return; }
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.xnouveau", src);
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (out < 0) { close(cf); xp_write("erreur:ecriture impossible"); return; }
    static char wb[1 << 16];
    int ok = 1;
    for (ssize_t r; (r = read(cf, wb, sizeof wb)) > 0;)
      for (ssize_t w = 0; w < r;) { ssize_t k = write(out, wb + w, (size_t)(r - w)); if (k <= 0) { ok = 0; r = 0; break; } w += k; }
    close(cf); close(out);
    if (!ok) { remove(tmp); xp_write("erreur:ecriture impossible (disque plein ?)"); return; }
    if (rename(tmp, src)) { remove(tmp); xp_write("erreur:remplacement impossible"); return; }
    XP.total = XP.done = cs.st_size;
    xp_write("fini");
    logf("texte enregistre : %s (%lld octets)", src, (long long)cs.st_size);
    return;
  }
  int modifies_src = strcmp(op, "copy") != 0;      /* deplacer ou supprimer touchent la source */
  if (!xp_allowed(src) || (strcmp(op, "delete") && !xp_allowed(dst))) {
    xp_write("erreur:emplacement non autorise"); logf("refuse (%s %s)", op, src); return;
  }
  /* aucune restriction (choix du proprietaire de la console), sauf « / » lui-meme */
  (void)modifies_src;
  if (!strcmp(src, "/")) { xp_write("erreur:emplacement non autorise"); return; }
  if (xp_protected(src) || (strcmp(op, "delete") && xp_protected(dst))) logf("zone systeme modifiee (%s %s)", op, src);
  if (lstat(src, &st)) { xp_write("erreur:introuvable"); return; }
  {                                              /* dossier parent reel de la source (un lien lui-meme reste supprimable) */
    char par[1024];
    snprintf(par, sizeof par, "%s", src);
    char *sl = strrchr(par, '/');
    if (sl && sl != par) *sl = 0;
    if (!xp_real_ok(par) || (!S_ISLNK(st.st_mode) && !xp_real_ok(src))) {
      xp_write("erreur:emplacement non autorise"); logf("chemin reel refuse (%s %s)", op, src); return;
    }
  }
  logf("%s %s -> %s", op, src, strcmp(op, "delete") ? dst : "-");
  if (!strcmp(op, "delete")) {
    snprintf(XP.file, sizeof XP.file, "%s", base);
    xp_write("encours");
    xp_write(xp_delete(src) ? "erreur:suppression incomplete" : "fini");
    return;
  }
  size_t sl = strlen(src);
  if (!strncmp(dst, src, sl) && (dst[sl] == '/' || !dst[sl])) { xp_write("erreur:destination dans la source"); return; }
  if (!lstat(dst, &st)) { xp_write("erreur:existe deja a destination"); return; }
  {                                              /* dossier de destination cree au besoin */
    char m[1024];
    snprintf(m, sizeof m, "%s", dst_dir);
    for (char *q = m + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(m, 0777); *q = '/'; }
    mkdir(m, 0777);
  }
  if (!xp_real_ok(dst_dir)) { xp_write("erreur:emplacement non autorise"); logf("destination reelle refusee (%s)", dst_dir); return; }
  if (!strcmp(op, "move") && !rename(src, dst)) { xp_write("fini"); return; }   /* meme disque : instantane */
  int files = 0;
  XP.total = xp_size(src, &files);
  struct statvfs v;
  if (!statvfs(dst_dir, &v) && (long long)v.f_bavail * (long long)v.f_frsize < XP.total) {
    xp_write("erreur:pas assez de place"); return;
  }
  xp_write("encours");
  int rc = xp_copy(src, dst);
  if (rc == -2) { xp_delete(dst); xp_write("annule"); logf("annule"); return; }
  if (rc) { xp_delete(dst); xp_write("erreur:copie impossible (disque plein ou retire ?)"); logf("echec de copie"); return; }
  if (!strcmp(op, "move")) {
    /* deplacement entre deux disques : l'original n'est supprime qu'apres verification de
       la copie (meme taille totale, meme nombre de fichiers), puis on verifie qu'il a disparu */
    int sf = 0, df = 0;
    long long ss = xp_size(src, &sf), ds = xp_size(dst, &df);
    if (ss != ds || sf != df) {
      xp_delete(dst);
      xp_write("erreur:copie incomplete, original garde");
      logf("verification echouee (%lld/%lld octets, %d/%d fichiers), original garde", ds, ss, df, sf);
      return;
    }
    snprintf(XP.file, sizeof XP.file, "%s", base);
    xp_write("suppression");
    xp_delete(src);
    if (!lstat(src, &st)) { usleep(500 * 1000); xp_delete(src); }   /* un second essai */
    if (!lstat(src, &st)) {
      int rf = 0;
      long long rs = xp_size(src, &rf);
      xp_write("erreur:copie faite, original pas entierement supprime");
      logf("original pas entierement supprime (%d fichiers, %lld octets restent)", rf, rs);
      return;
    }
  }
  xp_write("fini");
  logf("termine (%lld octets, %ld s)", XP.done, (long)(time(NULL) - XP.t0));
}

static void *xp_thread(void *u) {
  (void)u;
  for (;;) {
    usleep(250 * 1000);
    FILE *f = fopen(XJOB, "r");
    if (!f) continue;
    char op[32] = "", src[1024] = "", dst[1024] = "";
    if (fgets(op, sizeof op, f) && fgets(src, sizeof src, f)) { if (!fgets(dst, sizeof dst, f)) dst[0] = 0; }
    if (!fgets(xp_newname, sizeof xp_newname, f)) xp_newname[0] = 0;
    xp_newname[strcspn(xp_newname, "\r\n")] = 0;
    fclose(f);
    remove(XJOB);
    op[strcspn(op, "\r\n")] = 0; src[strcspn(src, "\r\n")] = 0; dst[strcspn(dst, "\r\n")] = 0;
    xp_run(op, src, dst);
  }
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Surveillance de peripheriques (/dev) : demandee depuis l'explorateur */
/* (cache/surveiller : « chemin<TAB>heure de fin », 0 = sans limite).   */
/* Tout ce qu'un peripherique envoie est enregistre dans               */
/* captures/<nom>.bin, avec un journal date dans captures/<nom>.txt.   */
/* Continue en arriere-plan, meme pendant les jeux.                    */
/* ------------------------------------------------------------------ */
#define WATCH_LIST  DATA_DIR "/cache/surveiller"
#define CAPTURE_DIR DATA_DIR "/captures"
#define WATCH_MAX   8
#define WATCH_CAP   (256LL * 1024 * 1024)        /* taille maximale d'une capture */
static void *watch_thread(void *u) {
  (void)u;
  struct { char path[256]; int fd; long long total; time_t end; int done; } W[WATCH_MAX];
  int nw = 0;
  time_t list_mtime = 0;
  static unsigned char buf[64 * 1024];
  for (;;) {
    usleep(200 * 1000);
    struct stat st;
    if (stat(WATCH_LIST, &st)) {                   /* plus rien a surveiller */
      for (int i = 0; i < nw; i++) close(W[i].fd);
      if (nw) logf("surveillance : arretee");
      nw = 0; list_mtime = 0;
      continue;
    }
    if (st.st_mtime != list_mtime) {               /* liste modifiee : on (re)ouvre */
      list_mtime = st.st_mtime;
      for (int i = 0; i < nw; i++) close(W[i].fd);
      nw = 0;
      FILE *f = fopen(WATCH_LIST, "r");
      char line[256];
      while (f && nw < WATCH_MAX && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strchr(line, '\t');
        time_t end = 0;
        if (tab) { *tab = 0; end = (time_t)strtoll(tab + 1, NULL, 10); }
        if (strncmp(line, "/dev/", 5) || strstr(line, "..")) continue;
        int fd = open(line, O_RDONLY | O_NONBLOCK);
        if (fd < 0) { logf("surveillance : %s impossible a ouvrir (%d)", line, errno); continue; }
        snprintf(W[nw].path, sizeof W[nw].path, "%s", line);
        W[nw].fd = fd; W[nw].total = 0; W[nw].end = end; W[nw].done = 0; nw++;
        logf("surveillance : %s (%s)", line, end ? "duree choisie" : "sans limite");
      }
      if (f) fclose(f);
      mkdir(CAPTURE_DIR, 0777);
    }
    int active = 0;
    for (int i = 0; i < nw; i++) {
      if (!W[i].done && W[i].end && time(NULL) >= W[i].end) { W[i].done = 1; logf("surveillance : %s terminee (duree atteinte, %lld octets)", W[i].path, W[i].total); }
      if (!W[i].done && W[i].total >= WATCH_CAP) { W[i].done = 1; logf("surveillance : %s terminee (256 Mo captures)", W[i].path); }
      active += !W[i].done;
    }
    if (nw && !active) { remove(WATCH_LIST); continue; }   /* tout est termine : liste retiree */
    for (int i = 0; i < nw; i++) {
      if (W[i].done) continue;
      fd_set rs; FD_ZERO(&rs); FD_SET(W[i].fd, &rs);
      struct timeval tv = { 0, 0 };
      if (select(W[i].fd + 1, &rs, NULL, NULL, &tv) <= 0) continue;
      ssize_t r = read(W[i].fd, buf, sizeof buf);
      if (r <= 0) continue;
      const char *base = strrchr(W[i].path, '/') + 1;
      char p[300];
      snprintf(p, sizeof p, CAPTURE_DIR "/%s.bin", base);
      FILE *o = fopen(p, "ab");
      if (o) { fwrite(buf, 1, (size_t)r, o); fclose(o); }
      W[i].total += r;
      snprintf(p, sizeof p, CAPTURE_DIR "/%s.txt", base);
      o = fopen(p, "a");
      if (o) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char app[16] = "-";
        int a = sceSystemServiceGetAppIdOfRunningBigApp();
        if (a > 0) sceSystemServiceGetAppTitleId(a, app);
        fprintf(o, "[%02d:%02d:%02d] %ld octets (total %lld)  application ouverte : %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec, (long)r, W[i].total, app);
        fclose(o);
      }
    }
  }
  return NULL;
}

/* Un seul bootstrap a la fois : l'ancien s'arrete quand on renvoie xplorer.elf */
static void single_instance(void) {
  FILE *f = fopen(PID_PATH, "r");
  if (f) {
    int old = 0;
    if (fscanf(f, "%d", &old) == 1 && old > 0 && old != getpid()) {
      kill(old, SIGKILL);
      logf("ancien bootstrap arrete (pid %d)", old);
    }
    fclose(f);
  }
  f = fopen(PID_PATH, "w");
  if (f) { fprintf(f, "%d\n", getpid()); fclose(f); }
}

/* kstuff (lecture des applications maison signees localement) : sans lui, la console refuse
   d'ouvrir la tuile (erreur 0x80020008, « fichier non executable »). Reconnu a son appel systeme
   0xffffffff00000027, passe par la porte d'entree de getpid : reponse 0 seulement s'il est la. */
void *dx_kgate;
__asm__(".text\n.globl dx_kcall\ndx_kcall:\n  mov 8(%rsp), %rax\n  jmp *dx_kgate(%rip)\n");
uint64_t dx_kcall(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static int kstuff_on(void) {                      /* 1 : actif, 0 : absent, -1 : test impossible */
  intptr_t g = kernel_dynlib_dlsym(-1, 0x1, "getpid");
  if (!g) g = kernel_dynlib_dlsym(-1, 0x2001, "getpid");
  if (!g) return -1;
  dx_kgate = (void *)(g + 7);
  return dx_kcall(0, 0, 0, 0, 0, 0, 0xffffffff00000027ULL) == 0;
}
/* recharge kstuff depuis une copie deja sur la console (chargeur ELF, port 9021), jamais deux fois */
static int kstuff_reload(void) {
  if (kstuff_on() != 0) return 0;
  {                                              /* un autre (lanceur, jailbreak) va peut-etre le charger : */
    struct timeval bt = { 0, 0 };                /* deux kstuff font planter la console */
    size_t l = sizeof bt;
    sysctlbyname("kern.boottime", &bt, &l, NULL, 0);
    long up = bt.tv_sec ? (long)(time(NULL) - bt.tv_sec) : 0;
    int wait = up < 300 ? 60 : 5;                /* secondes */
    for (int t = 0; t < wait * 10 && kstuff_on() == 0; t++) usleep(100 * 1000);
    if (kstuff_on() != 0) { logf("kstuff charge par un autre entre-temps : rien a faire"); return 1; }
  }
  static const char *const cand[] = { "/data/payloads/kstuff-lite.elf", "/data/payloads/kstuff.elf",
                                      "/data/etaHEN/payloads/kstuff-lite.elf", "/data/etaHEN/payloads/kstuff.elf",
                                      "/mnt/usb0/kstuff-lite.elf", "/mnt/usb0/kstuff.elf" };
  for (size_t i = 0; i < sizeof cand / sizeof *cand; i++) {
    int fd = open(cand[i], O_RDONLY);
    if (fd < 0) continue;
    int s9 = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a9 = { 0 };
    a9.sin_family = AF_INET;
    a9.sin_port = htons(9021);
    a9.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s9 < 0 || connect(s9, (struct sockaddr *)&a9, sizeof a9)) {
      if (s9 >= 0) close(s9);
      close(fd);
      logf("kstuff absent, chargeur ELF injoignable (%d)", errno);
      return 0;
    }
    static char kb[1 << 16];
    for (ssize_t r; (r = read(fd, kb, sizeof kb)) > 0;)
      for (ssize_t w = 0; w < r;) { ssize_t k = send(s9, kb + w, (size_t)(r - w), 0); if (k <= 0) { r = 0; break; } w += k; }
    close(fd);
    close(s9);
    for (int t = 0; t < 100 && kstuff_on() == 0; t++) usleep(100 * 1000);
    int on = kstuff_on() > 0;
    logf("kstuff absent : %s renvoye, %s", cand[i], on ? "actif" : "toujours absent");
    if (on) usleep(1500 * 1000);
    return on;
  }
  logf("kstuff absent et aucune copie sur la console");
  return 0;
}

/* ancienne fenetre restee suspendue en arriere-plan (la console refuse alors d'en ouvrir une
   autre) : reconnue a son numero note dans le journal et a ses droits, puis arretee */
static int kill_stale_ui(void) {
  FILE *f = fopen(LOG_PATH, "r");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, sz > 262144 ? sz - 262144 : 0, SEEK_SET);
  char line[300];
  int pid = -1, v;
  while (fgets(line, sizeof line, f)) {
    char *q = strstr(line, "attente des droits (pid ");
    if (q && sscanf(q, "attente des droits (pid %d)", &v) == 1) pid = v;
  }
  fclose(f);
  if (pid <= 0 || !alive(pid) || kernel_get_ucred_authid(pid) != UI_AUTHID) return 0;   /* bien notre fenetre */
  kill(pid, SIGKILL);
  for (int i = 0; i < 30 && alive(pid); i++) usleep(100 * 1000);
  logf("ancienne fenetre arretee (pid %d)", pid);
  usleep(500 * 1000);
  return 1;
}
/* ouvre l'application et lui donne les droits */
static pid_t xpl_open_ui(void) {
  gpu_log_from = log_size();
  pid_t p = gpu_pid();
  if (p <= 0) {
    if (launch_title(GPU_ID) && (!kill_stale_ui() || launch_title(GPU_ID)) && (!kstuff_reload() || launch_title(GPU_ID))) {
      logf("lancement impossible (kstuff : %s)", kstuff_on() > 0 ? "actif" : "absent");
      return -1;
    }
    for (int i = 0; i < 80 && p <= 0; i++) { usleep(100 * 1000); p = gpu_pid(); }
  }
  if (p <= 0) return -1;
  logf("interface ouverte (pid %d, droits %d)", p, raise_app(p));
  return p;
}

static void mt_on_term(int sig);
int main(int argc, char **argv) {
  (void)argc; (void)argv;
  signal(SIGTERM, mt_on_term);                   /* arret ou redemarrage : rien d'ouvert sur l'USB */
  signal(SIGHUP, mt_on_term);
  signal(SIGCHLD, SIG_IGN);                      /* gardiens de la fenetre : pas de processus zombie */
  mkdir(DATA_DIR, 0755);
  mkdir(DATA_DIR "/cache", 0755);
  logf("--- demarrage --- XPLORER + v" DX_VERSION);
  if (!remove(XJOB)) logf("ancienne operation en attente ignoree");   /* jamais rejouee au demarrage */
  remove(XCANCEL);
  { int k = kstuff_on(); logf("kstuff : %s", k > 0 ? "actif" : k == 0 ? "absent" : "test impossible"); }
  {
    int lang = 1;
    if (sceSystemServiceParamGetInt(1, &lang) < 0) lang = 1;
    i18n_init(lang);
  }
  if (sceUserServiceInitialize(0)) { logf("UserService indisponible"); return EXIT_FAILURE; }
  single_instance();
  { pthread_t t; if (!pthread_create(&t, NULL, dir_server, NULL)) pthread_detach(t); }
  { pthread_t t; if (!pthread_create(&t, NULL, xp_thread, NULL)) pthread_detach(t); }
  { pthread_t t; if (!pthread_create(&t, NULL, watch_thread, NULL)) pthread_detach(t); }
  {                                              /* fond d'ecran : seulement le sien */
    struct stat st;
    mkdir(DATA_DIR "/fonds", 0755);
    DIR *fd = opendir(DATA_DIR "/fonds");
    struct dirent *fe;
    while (fd && (fe = readdir(fd))) {
      if (fe->d_name[0] == '.' || !strcmp(fe->d_name, "dev_xplorer_fond.jpg") || !strcmp(fe->d_name, "fond_mac.jpg")) continue;
      char a[400];
      snprintf(a, sizeof a, DATA_DIR "/fonds/%s", fe->d_name);
      if (!lstat(a, &st) && S_ISREG(st.st_mode)) remove(a);
    }
    if (fd) closedir(fd);
    if (put_file(DATA_DIR "/fonds/dev_xplorer_fond.jpg", xpl_fond, (size_t)(xpl_fond_end - xpl_fond), 0644) < 0 ||
        put_file(DATA_DIR "/fonds/fond_mac.jpg", xpl_fond_mac, (size_t)(xpl_fond_mac_end - xpl_fond_mac), 0644) < 0)
      logf("fond d'ecran non installe (%d)", errno);
    mkdir(DATA_DIR "/icones", 0755);              /* icones des deux themes */
    if (put_file(DATA_DIR "/icones/icones_windows.png", xpl_ico_win, (size_t)(xpl_ico_win_end - xpl_ico_win), 0644) < 0 ||
        put_file(DATA_DIR "/icones/icones_mac.png", xpl_ico_mac, (size_t)(xpl_ico_mac_end - xpl_ico_mac), 0644) < 0)
      logf("icones non installees (%d)", errno);
  }
  kill_stale_ui();                               /* fenetre d'une version precedente, meme en arriere-plan */
  if (install_gpu_app()) { notify("XPLORER + : installation impossible"); return EXIT_FAILURE; }
  {                                              /* deja ouvert (version precedente) : on repart a neuf */
    int app = sceSystemServiceGetAppIdOfRunningBigApp();
    char tid[32] = { 0 };
    if (app > 0 && !sceSystemServiceGetAppTitleId(app, tid) && !strcmp(tid, GPU_ID)) {
      sceSystemServiceKillApp(app, -1, 0, 0);
      for (int i = 0; i < 50 && sceSystemServiceGetAppIdOfRunningBigApp() > 0; i++) usleep(100 * 1000);
      usleep(500 * 1000);
    }
  }
  pid_t ui = xpl_open_ui();
  for (;;) {
    while (ui > 0 && alive(ui)) usleep(300 * 1000);
    if (ui > 0) logf("ferme, en attente de la tuile");
    pid_t closed = ui;
    ui = -1;
    while (ui <= 0) {                            /* tuile rouverte : droits redonnes (jamais relance ici) */
      usleep(300 * 1000);
      pid_t p = gpu_pid();
      if (p <= 0 || p == closed || !alive(p)) continue;
      gpu_log_from = log_size() > 65536 ? log_size() - 65536 : 0;
      logf("tuile ouverte (pid %d, droits %d)", p, raise_app(p));
      ui = p;
    }
  }
  return EXIT_SUCCESS;
}
