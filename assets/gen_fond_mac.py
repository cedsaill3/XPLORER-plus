# XPLORER + - (c) 2026 cedsaill
# XPLORER + : fond d'ecran du theme Mac (grandes ondulations douces bleu, violet et orange
# sur fond sombre), 1920x1080. Lancer depuis assets/ : python3 gen_fond_mac.py
import numpy as np
from PIL import Image, ImageFilter

W, H = 1920, 1080
y, x = np.mgrid[0:H, 0:W].astype(np.float32)
u, v = x / W, y / H

# ciel : bleu nuit vers violet en haut a droite
img = np.zeros((H, W, 3), np.float32)
top = np.array([22, 28, 62], np.float32)
bot = np.array([8, 10, 24], np.float32)
img[:] = top * (1 - v[..., None]) + bot * v[..., None]
glow = np.exp(-(((u - 0.78) / 0.35) ** 2 + ((v - 0.12) / 0.30) ** 2))
img += np.array([70, 40, 120], np.float32) * glow[..., None]

def wave(c0, amp, freq, phase, tilt, col_hi, col_lo, soft):
    """une colline : remplie sous une courbe, degrade du sommet vers le bas, bord adouci"""
    global img
    cy = c0 + amp * np.sin(freq * u * np.pi * 2 + phase) + tilt * (u - 0.5)
    d = v - cy                                   # > 0 sous la courbe
    m = 1 / (1 + np.exp(-d / soft))              # masque doux
    depth = np.clip(d / 0.45, 0, 1)
    col = np.array(col_hi, np.float32) * (1 - depth[..., None]) + np.array(col_lo, np.float32) * depth[..., None]
    rim = np.exp(-((d / 0.006) ** 2)) * 0.35      # liseré clair sur la crete
    img = img * (1 - m[..., None]) + col * m[..., None] + np.array([255, 230, 210]) * rim[..., None] * 0.25

wave(0.42, 0.06, 0.55, 0.3, -0.10, (240, 120, 80), (110, 40, 70), 0.010)
wave(0.52, 0.07, 0.48, 1.6, 0.05, (190, 80, 150), (70, 25, 80), 0.010)
wave(0.63, 0.06, 0.62, 2.7, -0.06, (110, 80, 210), (35, 25, 90), 0.010)
wave(0.75, 0.05, 0.70, 0.9, 0.08, (60, 110, 230), (15, 30, 90), 0.010)
wave(0.87, 0.04, 0.80, 2.1, -0.04, (30, 80, 170), (8, 14, 45), 0.010)

# vignette legere
vig = 1 - 0.45 * (((u - 0.5) / 0.8) ** 2 + ((v - 0.5) / 0.8) ** 2)
img *= vig.clip(0.3, 1)[..., None]
out = Image.fromarray(img.clip(0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(1.5))
out.save('fond_mac.jpg', quality=90)
print('ok')
