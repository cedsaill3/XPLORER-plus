/* XPLORER + - (c) 2026 cedsaill */
/*
 * XPLORER + - ce qui depend de la console.
 */
#pragma once
#include <stddef.h>

#define NAME_LEN  96
#define PATH_LEN  512

const char *plat_root(void);                       /* prefixe des chemins de la console ("") */
const char *plat_data_dir(void);                   /* dossier de l'explorateur */
int  plat_init(void);
void plat_after_window(void);                      /* apres creation de la fenetre (ecran de demarrage) */
void plat_log(const char *fmt, ...);               /* journal de diagnostic */
void plat_quit(void);
int  plat_sys_lang(void);                          /* langue de la console (2 = francais, 1 = anglais...) */
/* adresse IP locale (vide si inconnue), espace libre en Mo (-1 si inconnu), temperature (-1 si inconnue) */
void plat_sysinfo(char *ip, size_t iplen, long long *free_mb, int *temp_c);
void plat_poll_system(int *overlaid);              /* evenements du systeme (menu PS, arriere-plan) */

/* nom du jeu ou de l'application contenu dans un dossier (param.json PS5, param.sfo PS4) */
int scan_folder_title(const char *dir, char *title, size_t n);
