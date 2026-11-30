# XPLORER + - (c) 2026 cedsaill
# XPLORER + : icones des deux themes (Windows 11 et macOS), dessinees en grand puis reduites
# (contours lisses). Une planche par theme : NB icones de 192 px cote a cote.
# Lancer depuis assets/ : python3 gen_icones.py   ->  icones_windows.png, icones_mac.png
from PIL import Image, ImageDraw, ImageFilter, ImageChops

S = 192            # taille finale d'une icone
K = 4              # sur-echantillonnage
B = S * K          # taille de travail
# ordre des icones (le meme dans main.c)
NAMES = ["dossier", "console", "data", "usb", "externe", "disque", "jeu", "fichier", "texte", "image",
         "audio", "video", "archive", "programme", "paquet", "reglages", "base", "peripherique"]

def rgb(h, a=255): return ((h >> 16) & 255, (h >> 8) & 255, h & 255, a)

def grad(w, h, top, bot):
    """degrade vertical"""
    g = Image.new("RGBA", (w, h))
    t, b = rgb(top), rgb(bot)
    px = g.load()
    for y in range(h):
        k = y / max(1, h - 1)
        c = tuple(int(t[i] + (b[i] - t[i]) * k) for i in range(4))
        for x in range(w):
            px[x, y] = c
    return g

def shape(box, r, fill_img, base):
    """colle fill_img (degrade) dans un rectangle arrondi"""
    m = Image.new("L", base.size, 0)
    ImageDraw.Draw(m).rounded_rectangle(box, r, fill=255)
    layer = Image.new("RGBA", base.size)
    x0, y0, x1, y1 = [int(v) for v in box]
    layer.paste(fill_img.resize((x1 - x0, y1 - y0)), (x0, y0))
    base.paste(layer, (0, 0), ImageChops.multiply(m, layer.split()[3]))

def shadow(base, box, r, alpha=90, blur=10, dy=10):
    sh = Image.new("RGBA", base.size)
    d = ImageDraw.Draw(sh)
    x0, y0, x1, y1 = box
    d.rounded_rectangle((x0, y0 + dy * K, x1, y1 + dy * K), r, fill=(0, 0, 0, alpha))
    sh = sh.filter(ImageFilter.GaussianBlur(blur * K))
    base.alpha_composite(sh)

def u(v): return v * B / 100.0       # coordonnees en pourcentage de l'icone

# ---------------------------------------------------------------- briques communes
def folder(im, mac, game=False):
    d = ImageDraw.Draw(im)
    if mac:   # dossier macOS : bleu clair, onglet sombre
        shadow(im, (u(8), u(22), u(92), u(86)), u(7), 70, 6, 3)
        shape((u(8), u(18), u(50), u(40)), u(6), grad(10, 10, 0x4aa8ec, 0x2f8be0), im)
        shape((u(8), u(26), u(92), u(86)), u(7), grad(10, 64, 0x6cc4ff, 0x2f97f0), im)
        d.rounded_rectangle((u(8), u(32), u(92), u(36)), u(2), fill=rgb(0xa5dcff, 160))
        if game:
            gx, gy = u(50), u(60)
            d.rounded_rectangle((gx - u(17), gy - u(9), gx + u(17), gy + u(9)), u(9), fill=rgb(0xffffff, 230))
            d.rectangle((gx - u(12), gy - u(1.5), gx - u(5), gy + u(1.5)), fill=rgb(0x2f97f0))
            d.rectangle((gx - u(10), gy - u(3.5), gx - u(7), gy + u(3.5)), fill=rgb(0x2f97f0))
            d.ellipse((gx + u(6), gy - u(4), gx + u(10), gy), fill=rgb(0x2f97f0))
            d.ellipse((gx + u(9), gy, gx + u(13), gy + u(4)), fill=rgb(0x2f97f0))
    else:     # dossier Windows 11 : jaune, dos plus fonce, devant clair
        shadow(im, (u(6), u(24), u(94), u(88)), u(6), 70, 6, 3)
        shape((u(6), u(16), u(46), u(36)), u(5), grad(10, 10, 0xf2b43a, 0xe39f1f), im)
        shape((u(6), u(22), u(94), u(84)), u(6), grad(10, 10, 0xe8a628, 0xd8921a), im)
        shape((u(6), u(32), u(94), u(88)), u(6), grad(10, 64, 0xffdc6e, 0xfbc33c), im)
        d.rounded_rectangle((u(6), u(32), u(94), u(35)), u(2), fill=rgb(0xfff1b8, 170))
        if game:
            gx, gy = u(50), u(61)
            d.rounded_rectangle((gx - u(17), gy - u(9), gx + u(17), gy + u(9)), u(9), fill=rgb(0x3a3a3a, 230))
            d.rectangle((gx - u(12), gy - u(1.5), gx - u(5), gy + u(1.5)), fill=rgb(0xffffff))
            d.rectangle((gx - u(10), gy - u(3.5), gx - u(7), gy + u(3.5)), fill=rgb(0xffffff))
            d.ellipse((gx + u(6), gy - u(4), gx + u(10), gy), fill=rgb(0x4dff7a))
            d.ellipse((gx + u(9), gy, gx + u(13), gy + u(4)), fill=rgb(0xffd664))

def page(im, mac, accent, glyph=None):
    """feuille blanche a coin plie, avec une marque de couleur et un dessin"""
    d = ImageDraw.Draw(im)
    x0, y0, x1, y1 = u(20), u(6), u(80), u(94)
    shadow(im, (x0, y0, x1, y1), u(5), 80, 5, 3)
    shape((x0, y0, x1, y1), u(5 if mac else 4), grad(10, 64, 0xffffff, 0xe9edf2), im)
    f = u(18)                                     # coin plie
    d.polygon([(x1 - f, y0), (x1, y0 + f), (x1 - f, y0 + f)], fill=rgb(0xc9d0da))
    d.polygon([(x1 - f, y0), (x1 + 2, y0 - 2), (x1 + 2, y0 + f)], fill=(0, 0, 0, 0))
    if mac:   # macOS : etiquette de couleur en bas
        d.rounded_rectangle((u(26), u(70), u(74), u(84)), u(3), fill=rgb(accent))
    else:     # Windows : bande de couleur sur le cote
        d.rounded_rectangle((x0, u(56), x0 + u(5), u(86)), u(2), fill=rgb(accent))
    if glyph: glyph(d, accent)

def lines(d, accent, n=4, top=30):
    for k in range(n):
        w = [40, 34, 38, 26][k % 4]
        d.rounded_rectangle((u(30), u(top + k * 9), u(30 + w), u(top + 3 + k * 9)), u(1.5), fill=rgb(0x9aa3ae))

def g_image(d, a):
    d.rounded_rectangle((u(28), u(22), u(72), u(60)), u(3), fill=rgb(0x7fc7ff))
    d.polygon([(u(28), u(60)), (u(44), u(38)), (u(56), u(54)), (u(62), u(46)), (u(72), u(60))], fill=rgb(0x2e9e57))
    d.ellipse((u(58), u(26), u(66), u(34)), fill=rgb(0xffd23f))

def g_audio(d, a):
    d.ellipse((u(33), u(48), u(45), u(60)), fill=rgb(a))
    d.rectangle((u(42), u(24), u(45.5), u(55)), fill=rgb(a))
    d.ellipse((u(55), u(42), u(67), u(54)), fill=rgb(a))
    d.rectangle((u(64), u(18), u(67.5), u(49)), fill=rgb(a))
    d.polygon([(u(42), u(24)), (u(67.5), u(18)), (u(67.5), u(25)), (u(42), u(31))], fill=rgb(a))

def g_video(d, a):
    d.rounded_rectangle((u(27), u(24), u(73), u(58)), u(4), fill=rgb(0x2c2c30))
    d.polygon([(u(45), u(32)), (u(45), u(50)), (u(59), u(41))], fill=rgb(0xffffff))

def g_archive(d, a):
    for k in range(6):
        d.rectangle((u(47), u(8 + k * 7), u(53), u(12 + k * 7)), fill=rgb(0x6b7280))
    d.rounded_rectangle((u(42), u(50), u(58), u(62)), u(2), fill=rgb(a))

def g_program(d, a):
    d.rounded_rectangle((u(27), u(22), u(73), u(60)), u(4), fill=rgb(0x1f2430))
    d.line([(u(33), u(34)), (u(40), u(40)), (u(33), u(46))], fill=rgb(a), width=int(u(3)))
    d.rectangle((u(43), u(45), u(55), u(48)), fill=rgb(0xe5e7eb))

def g_package(d, a):
    d.polygon([(u(50), u(20)), (u(72), u(30)), (u(50), u(40)), (u(28), u(30))], fill=rgb(0xd9b07a))
    d.polygon([(u(28), u(30)), (u(50), u(40)), (u(50), u(64)), (u(28), u(54))], fill=rgb(0xb8894f))
    d.polygon([(u(72), u(30)), (u(50), u(40)), (u(50), u(64)), (u(72), u(54))], fill=rgb(0xc99a5e))
    d.polygon([(u(38), u(25)), (u(60), u(35)), (u(60), u(40)), (u(38), u(30))], fill=rgb(0xf1d6a8))

def g_gear(d, a):
    import math
    cx, cy = u(50), u(40)
    pts = []
    for k in range(16):
        r = u(17) if k % 2 == 0 else u(12.5)
        t = k * math.pi / 8
        pts.append((cx + r * math.cos(t), cy + r * math.sin(t)))
    d.polygon(pts, fill=rgb(a))
    d.ellipse((cx - u(6), cy - u(6), cx + u(6), cy + u(6)), fill=rgb(0xffffff))

def g_db(d, a):
    for k in range(3):
        y = u(24 + k * 11)
        d.ellipse((u(32), y, u(68), y + u(10)), fill=rgb(a))
        d.rectangle((u(32), y + u(5), u(68), y + u(12)), fill=rgb(a))
    d.ellipse((u(32), u(22), u(68), u(32)), fill=rgb(0xbfe9ff))

def drive(im, mac, kind):
    """stockages : console (tout le disque), interne (Data), USB, externe, peripherique"""
    d = ImageDraw.Draw(im)
    if kind == "console":       # un ecran (Windows) ou une console stylisee (Mac)
        if mac:
            shadow(im, (u(14), u(10), u(86), u(76)), u(8), 70, 6, 3)
            shape((u(14), u(10), u(86), u(72)), u(8), grad(10, 64, 0x3a3a3e, 0x1c1c1e), im)
            shape((u(19), u(15), u(81), u(67)), u(5), grad(10, 64, 0x2b6cff, 0x7a3cff), im)
            d.rounded_rectangle((u(40), u(76), u(60), u(80)), u(2), fill=rgb(0xb0b4ba))
            d.rounded_rectangle((u(30), u(82), u(70), u(88)), u(3), fill=rgb(0xd5d8dd))
        else:
            shadow(im, (u(10), u(14), u(90), u(74)), u(5), 70, 6, 3)
            shape((u(10), u(14), u(90), u(70)), u(5), grad(10, 64, 0x3d434d, 0x262a31), im)
            shape((u(14), u(18), u(86), u(66)), u(3), grad(64, 64, 0x0f7ad6, 0x5fc3ff), im)
            d.polygon([(u(14), u(66)), (u(52), u(18)), (u(86), u(18)), (u(86), u(28)), (u(30), u(66))], fill=rgb(0xffffff, 40))
            d.rectangle((u(45), u(70), u(55), u(80)), fill=rgb(0x9aa1ab))
            d.rounded_rectangle((u(30), u(80), u(70), u(86)), u(3), fill=rgb(0xc7ccd3))
        return
    if kind == "usb":
        shadow(im, (u(30), u(30), u(70), u(90)), u(6), 70, 5, 3)
        shape((u(36), u(10), u(64), u(36)), u(3), grad(10, 10, 0xe7e9ec, 0xb9bec6), im)
        d.rectangle((u(42), u(18), u(47), u(24)), fill=rgb(0x5b6270))
        d.rectangle((u(53), u(18), u(58), u(24)), fill=rgb(0x5b6270))
        shape((u(30), u(32), u(70), u(90)), u(8), grad(10, 64, 0x3c7bff if mac else 0x2f9e5a, 0x1d4fc4 if mac else 0x1e7a43), im)
        d.rounded_rectangle((u(44), u(60), u(56), u(64)), u(2), fill=rgb(0xffffff, 200))
        return
    if kind == "peripherique":   # puce electronique
        shadow(im, (u(22), u(22), u(78), u(78)), u(6), 70, 5, 3)
        for k in range(5):
            o = u(28 + k * 11)
            for side in (0, 1):
                d.rectangle((o - u(2), u(12) if side == 0 else u(80), o + u(2), u(20) if side == 0 else u(88)), fill=rgb(0xb9bec6))
                d.rectangle((u(12) if side == 0 else u(80), o - u(2), u(20) if side == 0 else u(88), o + u(2)), fill=rgb(0xb9bec6))
        shape((u(20), u(20), u(80), u(80)), u(7), grad(10, 64, 0x737b88, 0x4b5260), im)
        d.rounded_rectangle((u(34), u(34), u(66), u(66)), u(4), fill=rgb(0x2b303a), outline=rgb(0xd1d5db), width=int(u(2)))
        return
    # disque interne / externe : boitier arrondi
    if mac:
        body = (0xeef0f3, 0xc3c8cf) if kind == "data" else (0xffc552, 0xf29a1d)
    else:
        body = (0xd5d9df, 0x9ea5af) if kind == "data" else (0x5c6470, 0x3a4049)
    shadow(im, (u(8), u(30), u(92), u(76)), u(10), 80, 6, 4)
    shape((u(8), u(30), u(92), u(74)), u(10 if mac else 7), grad(10, 64, body[0], body[1]), im)
    d.rounded_rectangle((u(8), u(30), u(92), u(36)), u(4), fill=rgb(0xffffff, 90))
    if mac:
        d.ellipse((u(76), u(58), u(83), u(65)), fill=rgb(0x34c759 if kind == "data" else 0xffffff))
    else:
        d.rounded_rectangle((u(16), u(58), u(62), u(62)), u(2), fill=rgb(0x2f3640 if kind == "data" else 0x9aa1ab))
        d.ellipse((u(76), u(56), u(84), u(64)), fill=rgb(0x4dff7a))

def disc(im, mac):
    d = ImageDraw.Draw(im)
    shadow(im, (u(8), u(8), u(92), u(92)), u(42), 80, 6, 3)
    c = Image.new("RGBA", (64, 64))
    cp = c.load()
    import math
    for yy in range(64):
        for xx in range(64):
            a = math.atan2(yy - 32, xx - 32)
            k = (math.sin(a * 3) + 1) / 2
            r = int(200 + 40 * k); g = int(205 + 30 * math.sin(a * 2 + 1) ** 2); b = int(220 + 35 * (1 - k))
            cp[xx, yy] = (min(r, 255), min(g, 255), min(b, 255), 255)
    m = Image.new("L", im.size, 0)
    ImageDraw.Draw(m).ellipse((u(8), u(8), u(92), u(92)), fill=255)
    layer = Image.new("RGBA", im.size)
    layer.paste(c.resize((int(u(84)), int(u(84)))), (int(u(8)), int(u(8))))
    im.paste(layer, (0, 0), m)
    d.ellipse((u(36), u(36), u(64), u(64)), fill=rgb(0xdfe4ea))
    d.ellipse((u(44), u(44), u(56), u(56)), fill=(0, 0, 0, 0))
    d.ellipse((u(8), u(8), u(92), u(92)), outline=rgb(0xffffff, 120), width=int(u(1)))

# ---------------------------------------------------------------- planches
ACC = {  # couleur de chaque type (Windows, Mac)
    "fichier": (0x6b7280, 0x8e8e93), "texte": (0x4b5563, 0x8e8e93), "image": (0x2e9e57, 0x34c759),
    "audio": (0xe8590c, 0xff375f), "video": (0x7c3aed, 0xbf5af2), "archive": (0xd9a632, 0xff9f0a),
    "programme": (0x4dff7a, 0x0a84ff), "paquet": (0x2563eb, 0x0a84ff), "reglages": (0x6b7280, 0x8e8e93),
    "base": (0x0891b2, 0x64d2ff),
}
GLYPH = {"texte": lambda d, a: lines(d, a), "fichier": lambda d, a: lines(d, a, 3, 34), "image": g_image,
         "audio": g_audio, "video": g_video, "archive": g_archive, "programme": g_program, "paquet": g_package,
         "reglages": g_gear, "base": g_db}

def icon(name, mac):
    im = Image.new("RGBA", (B, B), (0, 0, 0, 0))
    if name == "dossier": folder(im, mac)
    elif name == "jeu": folder(im, mac, game=True)
    elif name in ("console", "data", "usb", "externe", "peripherique"): drive(im, mac, name)
    elif name == "disque": disc(im, mac)
    else: page(im, mac, ACC[name][1 if mac else 0], GLYPH.get(name))
    return im.resize((S, S), Image.LANCZOS)

for mac, out in ((False, "icones_windows.png"), (True, "icones_mac.png")):
    sheet = Image.new("RGBA", (S * len(NAMES), S), (0, 0, 0, 0))
    for i, n in enumerate(NAMES):
        sheet.alpha_composite(icon(n, mac), (i * S, 0))
    sheet.save(out, optimize=True)
    print(out, sheet.size)
