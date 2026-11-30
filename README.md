<p align="center"><img src="assets/icon0.png" width="160" alt="XPLORER +"></p>

# XPLORER +

Explorateur de fichiers pour PS5 jailbreakée, façon Explorateur Windows ou Finder Mac : tout le disque de la console, les clés USB, le stockage étendu, ton téléphone Android et ton PC, dans une seule fenêtre.

![XPLORER +](captures/01-stockages-windows.png)

## Copie directe entre tous tes appareils

Le point fort d'XPLORER + : tout se copie **directement, dans tous les sens**, depuis la console, sans câble vers le PC et sans passer par une clé USB.

| De ↓ / vers → | Console | Clé USB | Téléphone Android | PC Windows |
|---|:---:|:---:|:---:|:---:|
| **Console** | ✔ | ✔ | ✔ | ✔ |
| **Clé USB** | ✔ | ✔ | ✔ | ✔ |
| **Téléphone Android** | ✔ | ✔ | — | ✔ |
| **PC Windows** | ✔ | ✔ | ✔ | — |

Copier, couper-coller, « Copier vers… » et « Déplacer vers… » marchent partout, y compris sur plusieurs éléments cochés d'un coup.

## Fonctions

- **Tout le disque de la console** en lecture et écriture, ainsi que Data, les clés et disques USB, le stockage étendu et le lecteur de disques.
- **Copier, couper, coller, renommer, supprimer, nouveau dossier**, et la **sélection multiple** pour agir sur plusieurs éléments à la fois.
- **Téléphone Android** branché en USB (« Transfert de fichiers ») : lecture et écriture. **Android uniquement** : les iPhone ne sont pas pris en charge.
- **Ton PC Windows** par le réseau de la maison : tous ses disques, voir [Accès au PC](#accès-au-pc).
- **Fouille** du disque : par nom, par contenu, par octets, ou par type (programmes, PKG, jeux, images, archives, gros fichiers, doublons…).
- **Analyse** d'un fichier : format, vue hexadécimale, chaînes, extraction.
- Visionneuse d'images, lecteur audio, éditeur de texte, extraction d'archives.
- Infos système et périphériques USB branchés.
- **Thèmes** Windows et Mac, en 6 langues (selon la langue de la console).
- **Protections** : les zones vitales du système sont refusées, et toute opération risquée demande une ou deux confirmations.

| | |
|---|---|
| ![](captures/03-tout-le-disque.png) | ![](captures/06-analyse-elf.png) |
| ![](captures/08-fouille.png) | ![](captures/04-pc-windows.png) |

## Prérequis

- Une PS5 jailbreakée avec un **chargeur ELF** sur le port 9021 et **kstuff** (etaHEN, par exemple).
- Testé en firmware 13.60.

## Installation

1. Envoie `xplorer.elf` au chargeur ELF de la console (port 9021).
2. La tuile **XPLORER +** apparaît sur l'écran d'accueil et s'ouvre.
3. Garde une copie de `xplorer.elf` dans `/data/payloads` : c'est elle qui sert après un redémarrage de la console.

Pour désinstaller : **OPTIONS → Désinstaller XPLORER +**.

## Commandes

| Touche | Action |
|---|---|
| ✕ | Ouvrir |
| ○ | Retour |
| △ | Actions : copier, coller, renommer, supprimer… |
| □ | Actualiser |
| R1 / L1 | Cocher un élément / tout cocher ou tout décocher |
| L2 / R2 | Page précédente / suivante |
| R3 | Fouiller |
| OPTIONS | Menu : infos système, périphériques USB, thème, quitter |

## Téléphone (Android uniquement)

Branche le téléphone Android en USB, déverrouille-le et choisis **« Transfert de fichiers »**. Sur Samsung, réponds **« Autoriser »**. Il apparaît tout seul dans la liste, à gauche.

## Accès au PC

1. Copie le dossier `pc` sur ton PC Windows et lance **`XPLORER PC.cmd`**. Rien à installer : il utilise PowerShell, déjà présent dans Windows. La fenêtre affiche tout ce qui se passe.
2. Sur la console, ouvre **« PC »** dans XPLORER +.
3. La première fois, tape **OUI** dans la fenêtre du PC pour accepter ta console.

Sécurité :
- Rien ne tourne sur le PC tant que tu n'as pas lancé `XPLORER PC.cmd`. **Fermer la fenêtre coupe tout accès.**
- Seuls les appareils du **réseau de la maison** sont acceptés, jamais Internet.
- Une console n'a accès à rien tant que tu ne l'as pas acceptée. Elle reçoit alors une **clé secrète propre à ce PC**.
- Le dossier Windows, les dossiers des programmes et la racine des disques ne peuvent pas être modifiés.
- Pour retirer l'accès à une console, efface sa ligne dans `%APPDATA%\XPLORER PC\consoles-autorisees.txt`.
- Les échanges ne sont pas chiffrés : à n'utiliser que sur le réseau de la maison.

## Copier un jeu du disque

Il faut **[ps5-app-dumper](https://github.com/EchoStretch/ps5-app-dumper)**, à déposer dans `/data/payloads`. Il n'est pas fourni avec XPLORER +.

Sélectionne le lecteur de disques, puis choisis **△ → Copier le jeu du disque** et lance le jeu une fois. Choisis ensuite la destination (un disque USB assez grand) dans la page web de ps5-app-dumper.

## Compilation

Lance `bash build.sh` sous Linux ou WSL. Les outils nécessaires sont listés en tête du fichier : kit PS5, modèle d'application native, ps5-opengl, SDL2 avec le correctif `gpu/sdl2-rendu-audio.patch`. Le résultat est `build/xplorer.elf`.

## Crédits

- **cedsaill** : XPLORER +.
- Élévation des droits (`gpl/elfldr.c`, `gpl/pt.c`) : John Törnblom, GPL-3.0.
- Polices DejaVu (voir `assets/DejaVu-LICENSE.txt`), SDL2, ps5-opengl, ps5-payload-sdk.

## Licence

GPL-3.0 : voir [LICENSE](LICENSE).
