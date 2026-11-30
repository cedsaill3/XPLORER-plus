/* XPLORER + - (c) 2026 cedsaill */
/*
 * XPLORER + - nom d'un jeu ou d'une application d'apres son dossier.
 *
 *   <dossier>/sce_sys/param.json   jeux et applications PS5
 *   <dossier>/sce_sys/param.sfo    jeux PS4
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <jansson.h>

#include "platform.h"
#include "i18n.h"

/* nom dans param.json (PS5) : langue de la console, sinon celle du jeu, sinon anglais */
static int read_param_json(const char *path, char *title, size_t n) {
  json_t *j = json_load_file(path, 0, NULL);
  if (!j) return -1;
  json_t *loc = json_object_get(j, "localizedParameters");
  const char *lang = json_string_value(json_object_get(loc, "defaultLanguage"));
  const char *langs[] = { i18n_locale(), lang, "en-US", "en-GB" };
  const char *name = NULL;
  for (int i = 0; i < 4; i++) {
    if (!langs[i]) continue;
    name = json_string_value(json_object_get(json_object_get(loc, langs[i]), "titleName"));
    if (name) break;
  }
  if (!name) name = json_string_value(json_object_get(j, "titleName"));
  if (name) snprintf(title, n, "%s", name);
  json_decref(j);
  return name ? 0 : -1;
}

/* nom dans param.sfo (PS4) : format binaire « PSF » */
static int read_param_sfo(const char *path, char *title, size_t n) {
  FILE *f = fopen(path, "rb");
  if (!f) return -1;
  static unsigned char buf[65536];
  size_t len = fread(buf, 1, sizeof buf, f);
  fclose(f);
  if (len < 20 || memcmp(buf, "\0PSF", 4)) return -1;
  uint32_t keys = buf[8] | buf[9] << 8 | buf[10] << 16 | (uint32_t)buf[11] << 24;
  uint32_t data = buf[12] | buf[13] << 8 | buf[14] << 16 | (uint32_t)buf[15] << 24;
  uint32_t count = buf[16] | buf[17] << 8 | buf[18] << 16 | (uint32_t)buf[19] << 24;
  for (uint32_t i = 0; i < count && 20 + i * 16 + 16 <= len; i++) {
    unsigned char *e = buf + 20 + i * 16;
    uint16_t koff = e[0] | e[1] << 8;
    uint32_t dlen = e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24;
    uint32_t doff = e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
    if (keys + koff >= len || data + doff + dlen > len) continue;
    if (!strcmp((char *)buf + keys + koff, "TITLE")) {
      snprintf(title, n, "%.*s", (int)dlen, (char *)buf + data + doff);
      return 0;
    }
  }
  return -1;
}

int scan_folder_title(const char *dir, char *title, size_t n) {
  char p[1200];
  snprintf(p, sizeof p, "%s/sce_sys/param.json", dir);
  if (!access(p, F_OK)) return read_param_json(p, title, n);
  snprintf(p, sizeof p, "%s/sce_sys/param.sfo", dir);
  if (!access(p, F_OK)) return read_param_sfo(p, title, n);
  return -1;
}
