# XPLORER + - (c) 2026 cedsaill
# XPLORER + : fond d'ecran aux couleurs de l'icone (noir vert, lumieres floues vertes,
# citron et blanches, reflet vert en bas), 1920x1080. Lancer depuis assets/ : python3 gen_fond.py
import numpy as np
from PIL import Image, ImageFilter

W, H = 1920, 1080
rng = np.random.default_rng(81)
y, x = np.mgrid[0:H, 0:W].astype(np.float32)
u, v = x / W, y / H

# fond : noir legerement vert, plus clair au centre
r = np.hypot((u - 0.5) * 1.5, (v - 0.45))
img = np.stack([4 + 8 * (1 - r), 10 + 26 * (1 - r), 7 + 12 * (1 - r)], -1).clip(0, 255)

# lumieres floues (bokeh) : surtout sur les bords, le centre reste calme pour la fenetre
cols = [(40, 230, 110), (60, 255, 140), (170, 255, 60), (25, 160, 80), (225, 240, 230)]
weights = [0.32, 0.22, 0.18, 0.18, 0.10]
for _ in range(60):
    cx, cy = rng.random(), rng.random()
    if abs(cx - 0.5) < 0.28 and abs(cy - 0.5) < 0.30 and rng.random() < 0.8:
        continue
    rad = rng.uniform(0.025, 0.075)
    col = np.array(cols[rng.choice(len(cols), p=weights)], np.float32)
    d = np.hypot((u - cx) * W / H, v - cy) / rad
    disc = np.clip(1.4 - d, 0, 1) ** 1.5 * rng.uniform(0.25, 0.6)
    img = img + col * disc[..., None]

# reflet vert au sol et halo central
floor = np.exp(-((v - 1.0) / 0.12) ** 2) * np.exp(-((u - 0.5) / 0.35) ** 2)
img += np.array([20, 120, 50]) * floor[..., None] * 0.8
g = np.exp(-(((u - 0.5) / 0.30) ** 2 + ((v - 0.48) / 0.26) ** 2))
img += np.array([10, 60, 25]) * g[..., None] * 0.6

# vignette
vig = 1 - 0.6 * (((u - 0.5) / 0.75) ** 2 + ((v - 0.5) / 0.75) ** 2)
img *= vig.clip(0.25, 1)[..., None]
out = Image.fromarray(img.clip(0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(6))
out.save('fond.jpg', quality=90)
print('ok')
