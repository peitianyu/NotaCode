# -*- coding: utf-8 -*-
"""Regenerate res/NotaCode.ico and res/NotaCode_min.ico.

Design: rounded gradient tile (indigo -> violet) with a white "N" and "</>"
below it (the "</>" is dropped for sizes < 48 so the letter stays readable).

Usage:  python res/make_icon.py
Requires Pillow (PIL) and the Segoe UI fonts shipped with Windows.
"""
import os
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONT_BOLD = r'C:\Windows\Fonts\segoeuib.ttf'
FONT_SEMI = r'C:\Windows\Fonts\seguisb.ttf'

TOP = (86, 110, 255)      # indigo
BOTTOM = (124, 58, 237)   # violet
WHITE = (255, 255, 255, 255)


def gradient(w, h):
    img = Image.new('RGB', (w, h))
    px = img.load()
    for y in range(h):
        t = y / float(h - 1)
        r = int(round(TOP[0] + (BOTTOM[0] - TOP[0]) * t))
        g = int(round(TOP[1] + (BOTTOM[1] - TOP[1]) * t))
        b = int(round(TOP[2] + (BOTTOM[2] - TOP[2]) * t))
        for x in range(w):
            px[x, y] = (r, g, b)
    return img


def text_center(draw, box, text, font, fill):
    l, t, r, b = draw.textbbox((0, 0), text, font=font)
    tw, th = r - l, b - t
    x = box[0] + (box[2] - box[0] - tw) / 2 - l
    y = box[1] + (box[3] - box[1] - th) / 2 - t
    draw.text((x, y), text, font=font, fill=fill)


def render(size):
    ss = 4 if size < 128 else 2
    S = size * ss
    pad = int(S * 0.045)
    radius = int(S * 0.20)

    tile = gradient(S, S).convert('RGBA')
    mask = Image.new('L', (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle((pad, pad, S - pad - 1, S - pad - 1), radius=radius, fill=255)
    img = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    img.paste(tile, (0, 0), mask)

    draw = ImageDraw.Draw(img)
    if size >= 48:
        # big N above, "</>" below, both white
        f_n = ImageFont.truetype(FONT_BOLD, int(S * 0.50))
        text_center(draw, (0, int(S * 0.10), S, int(S * 0.66)), 'N', f_n, WHITE)
        f_code = ImageFont.truetype(FONT_SEMI, int(S * 0.215))
        text_center(draw, (0, int(S * 0.60), S, int(S * 0.86)), '</>', f_code, WHITE)
    else:
        f_n = ImageFont.truetype(FONT_BOLD, int(S * 0.62))
        text_center(draw, (0, 0, S, S), 'N', f_n, WHITE)
    return img.resize((size, size), Image.LANCZOS)


def main():
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    frames = {s: render(s) for s in sizes}

    frames[256].save(os.path.join(HERE, 'NotaCode.ico'), format='ICO',
                     sizes=[(s, s) for s in sizes],
                     append_images=[frames[s] for s in sizes if s != 256])
    frames[48].save(os.path.join(HERE, 'NotaCode_min.ico'), format='ICO',
                    sizes=[(16, 16), (24, 24), (32, 32), (48, 48)],
                    append_images=[frames[16], frames[24], frames[32]])
    print('wrote res/NotaCode.ico and res/NotaCode_min.ico')


if __name__ == '__main__':
    main()
