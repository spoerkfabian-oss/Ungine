#!/usr/bin/env python3
"""Draws the pictures of the 2D templates (Side25D, Platformer2D, Above2D) and writes their Blueprints and scenes.

Everything is generated here (no third-party art). Needs Pillow: python3 tools/MakeTemplateArt.py
"""
import json
import math
import random
import shutil
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent / "templates"
SCALE = 4  # drawn larger, then scaled down: smooth edges


def smooth(size, draw):
    image = Image.new("RGBA", (size[0] * SCALE, size[1] * SCALE), (0, 0, 0, 0))
    draw(ImageDraw.Draw(image), SCALE)
    # Transparent pixels take the color of their surroundings: no dark fringe.
    return image.resize(size, Image.LANCZOS)


def hills(path, size, color, top, waves, trees, seed):
    """A strip that can be laid side by side without a seam."""
    rng = random.Random(seed)
    w, h = size

    def height(x):
        a = 2.0 * math.pi * x / w
        return top * h + sum(s * h * math.sin(k * a + p) for k, s, p in waves)

    places = [rng.uniform(0.0, w) for _ in range(trees)]
    sizes = [rng.uniform(0.14, 0.26) * h for _ in range(trees)]

    def draw(d, s):
        d.polygon([(0, h * s)] + [(x * s, height(x) * s) for x in range(w + 1)] + [(w * s, h * s)], fill=color)
        for x, size_ in zip(places, sizes):
            y = height(x) + 4
            for shift in (-w, 0, w):  # over the edges, too
                for k in range(3):
                    half = size_ * (0.32 - 0.07 * k)
                    base = y - size_ * 0.28 * k
                    d.polygon([((x + shift - half) * s, base * s), ((x + shift + half) * s, base * s),
                               ((x + shift) * s, (base - size_ * 0.45) * s)], fill=color)

    image = smooth(size, draw)
    alpha = image.getchannel("A")
    image = Image.merge("RGBA", (*Image.new("RGB", size, color[:3]).split(), alpha))
    image.save(path)


def cloud(path):
    size = (512, 192)

    def draw(d, s):
        for x, y, r in ((130, 120, 48), (200, 92, 66), (285, 86, 74), (365, 112, 54), (415, 128, 38), (90, 134, 32)):
            d.ellipse([(x - r) * s, (y - r) * s, (x + r) * s, (y + r) * s], fill=(255, 255, 255, 255))
        d.rectangle([0, 160 * s, size[0] * s, size[1] * s], fill=(0, 0, 0, 0))

    alpha = smooth(size, draw).getchannel("A").point(lambda a: a * 4 // 5)
    white = Image.new("L", size, 255)
    Image.merge("RGBA", (white, white, white, alpha)).save(path)


def coin(path, frames=8, cell=64):
    sheet = Image.new("RGBA", (cell * frames, cell), (255, 190, 40, 0))
    for i in range(frames):
        width = max(abs(math.cos(math.pi * i / frames)), 0.12)

        def draw(d, s, width=width):
            c = cell * s / 2
            for r, color in ((28, (214, 130, 20, 255)), (24, (255, 200, 50, 255)), (15, (255, 228, 120, 255))):
                d.ellipse([c - r * s * width, c - r * s, c + r * s * width, c + r * s], fill=color)

        sheet.paste(smooth((cell, cell), draw), (i * cell, 0))
    sheet.save(path)


def on_player(root, name, actions, pure=()):
    """A Blueprint: when the player touches this entity, `actions` one after the other. `pure` nodes have ids from 100."""
    nodes = [{"id": 1, "type": "Event.CollisionBegin", "position": [0, 0]},
             {"id": 2, "type": "Entity.HasTag", "position": [240, 160], "defaults": {"Tag": {"type": "string", "value": "Player"}}},
             {"id": 3, "type": "Flow.Branch", "position": [480, 0]}]
    links = [([1, "Out"], [3, "In"]), ([1, "Other"], [2, "Target"]), ([2, "Result"], [3, "Condition"])]
    before = [3, "True"]
    for i, (kind, defaults, inputs) in enumerate(actions):
        node = {"id": 4 + i, "type": kind, "position": [720 + 300 * i, 0]}
        if defaults:
            node["defaults"] = defaults
        nodes.append(node)
        links.append((before, [4 + i, "In"]))
        links += [(source, [4 + i, pin]) for pin, source in inputs.items()]
        before = [4 + i, "Then"]
    for i, (kind, defaults) in enumerate(pure):
        nodes.append({"id": 100 + i, "type": kind, "position": [240 + 260 * i, 340], "defaults": defaults})
    (root / "Content/Scripts").mkdir(parents=True, exist_ok=True)
    graph = {"version": 2, "nextId": 100 + len(pure) if pure else 4 + len(actions), "variables": [], "nodes": nodes,
             "links": [{"from": a, "to": b} for a, b in links], "comments": []}
    (root / "Content/Scripts" / name).write_text(json.dumps(graph, indent=2) + "\n")


class SceneFile:
    def __init__(self):
        self.entities, self.uuid = [], 1000

    def add(self, name, position=(0, 0, 0), scale=(1, 1, 1), parent=0, rotation=(0, 0, 0, 1), **components):
        self.uuid += 1
        self.entities.append({"uuid": self.uuid, "parent": parent, "name": name,
                              "transform": {"position": list(position), "rotation": list(rotation),
                                            "scale": list(scale)},
                              **components})
        return self.uuid


def primitive(shape, size, color, roughness=0.85, metallic=0.0):
    return {"model": {"primitive": {"shape": shape, "size": size, "baseColor": [*color, 1.0], "metallic": metallic,
                                    "roughness": roughness}}, "index": 0}


def side_25d():
    root = ROOT / "Side25D"
    textures = root / "Content/Textures"
    textures.mkdir(parents=True, exist_ok=True)
    (root / "Content/Scenes").mkdir(parents=True, exist_ok=True)
    hills(textures / "hills_far.png", (1024, 384), (146, 184, 214, 255), 0.45, ((1, 0.10, 0.3), (3, 0.05, 1.0)), 0, 1)
    hills(textures / "hills_middle.png", (1024, 384), (96, 150, 160, 255), 0.55, ((2, 0.08, 1.2), (5, 0.03, 0.0)), 22, 2)
    hills(textures / "hills_near.png", (1024, 384), (52, 104, 100, 255), 0.62, ((1, 0.05, 2.0), (4, 0.04, 0.5)), 30, 3)
    cloud(textures / "cloud.png")
    coin(textures / "coin.png")
    (root / "Content/Sounds").mkdir(parents=True, exist_ok=True)
    shutil.copy(ROOT.parent / "assets/sounds/chime.wav", root / "Content/Sounds/chime.wav")
    on_player(root, "Coin.ugraph", [
        ("Audio.PlaySound", {"Sound": {"type": "string", "value": "Content/Sounds/chime.wav"},
                             "Volume": {"type": "float", "value": 0.4}}, {}),
        ("Entity.Destroy", {}, {})])
    on_player(root, "BackToStart.ugraph", [
        ("Entity.SetPosition", {"Position": {"type": "vec3", "value": [-1.0, 0.1, 0.0]}}, {"Target": [1, "Other"]})])

    s = SceneFile()
    block = lambda name, x, y, w, h, color: s.add(
        name, (x, y, 0), (w, h, 3), mesh=primitive("box", 1.0, color), rigidBody={"type": "static"},
        collider={"shape": "box", "halfExtents": [0.5, 0.5, 0.5]})
    grass, earth, stone = (0.33, 0.55, 0.24), (0.42, 0.29, 0.19), (0.55, 0.55, 0.6)
    for name, x, w in (("Ground", -2.0, 24.0), ("Ground 2", 24.0, 22.0)):
        block(name, x, -0.25, w, 0.5, grass)
        block(name + " Earth", x, -2.5, w - 0.4, 4.0, earth)
    for i, (x, y, w) in enumerate(((4.0, 0.9, 2.5), (7.5, 2.0, 2.5), (18.5, 0.8, 2.5), (22.0, 2.0, 2.5),
                                   (25.5, 3.0, 2.5))):
        block(f"Platform {i + 1}", x, y, w, 0.3, stone)
    for i, (x, y) in enumerate(((-5.0, 0.4), (-5.0, 1.2), (-4.1, 0.4), (14.8, 0.4))):
        s.add(f"Crate {i + 1}", (x, y, 0), mesh=primitive("box", 0.8, (0.72, 0.5, 0.28)),
              rigidBody={"type": "dynamic", "mass": 8.0, "keepInPlane": True},
              collider={"shape": "box", "halfExtents": [0.4, 0.4, 0.4]})

    picture = lambda image, ppm, **extra: {"image": f"../Textures/{image}.png", "pixelsPerMeter": ppm, **extra}
    s.add("Hills Far", (0, 2.6, -40), sprite=picture("hills_far", 48, order=-30, repeat=[6, 1], parallax=[0.85, 0.6]))
    s.add("Hills Middle", (0, 1.4, -30), sprite=picture("hills_middle", 56, order=-20, repeat=[8, 1], parallax=[0.6, 0.4]))
    s.add("Hills Near", (0, 0.2, -20), sprite=picture("hills_near", 72, order=-10, repeat=[12, 1], parallax=[0.3, 0.2]))
    for i, (x, y, ppm) in enumerate(((-9, 7.8, 60), (1, 8.8, 80), (9, 7.6, 52), (19, 8.4, 70), (30, 7.9, 58))):
        s.add(f"Cloud {i + 1}", (x, y, -45), sprite=picture("cloud", ppm, order=-40, parallax=[0.7, 0.5]))
    for i, (x, y) in enumerate(((4.0, 1.7), (7.5, 2.8), (11.5, 2.2), (18.5, 1.6), (22.0, 2.8), (25.5, 3.8))):
        s.add(f"Coin {i + 1}", (x, y, 0), sprite=picture("coin", 100, columns=8),
              spriteAnimator={"clips": [{"name": "Turn", "first": 0, "count": 8, "fps": 10, "loop": True}], "clip": "Turn"},
              rigidBody={"type": "static"}, collider={"shape": "sphere", "radius": 0.35, "trigger": True},
              script={"graph": "../Scripts/Coin.ugraph"})
    s.add("Below", (12, -7, 0), rigidBody={"type": "static"},
          collider={"shape": "box", "halfExtents": [60, 1, 5], "trigger": True}, script={"graph": "../Scripts/BackToStart.ugraph"})

    player = s.add("Player", (-1, 0.05, 0), rotation=(0, -0.70710678, 0, 0.70710678), character={"height": 1.6, "radius": 0.3, "jumpSpeed": 6.5,
                                                                "keepInPlane": True, "rotation": "movement"},
                   tags=["Player"], player={"walkSpeed": 3.5, "sprintSpeed": 6.0, "view": "side", "viewHeight": 8.0, "parallel": False,
                                     "fovY": 0.7})
    s.add("Body", (0, 0.8, 0), (1, 1.6 / 1.2, 1), player, mesh=primitive("capsule", 0.6, (0.93, 0.5, 0.18)))
    s.add("Visor", (0, 1.3, -0.24), (0.36, 0.13, 0.2), player, mesh=primitive("box", 1.0, (0.05, 0.2, 0.5), 0.25))

    scene = {"version": 1, "entities": s.entities,
             "camera": {"position": [2, 2.5, 30], "yaw": 0.0, "pitch": 0.0, "fovY": 0.7, "nearPlane": 0.05, "moveSpeed": 4.0,
                        "viewHeight": 9.0},
             "renderer": {"lighting": {"plainBackground": True, "background": [0.42, 0.66, 0.86],
                                       "sunIntensity": 2.2, "skyIntensity": 0.7, "iblIntensity": 0.7},
                          "post": {"autoExposure": False, "exposure": 1.0, "bloom": False, "tonemapper": "None"}}}
    (root / "Content/Scenes/Main.scene.json").write_text(json.dumps(scene, indent=2) + "\n")
    (root / "template.json").write_text(json.dumps(
        {"name": "2.5D from the Side",
         "description": "A 3D figure that runs and jumps from left to right in front of painted hills. Play, then A / D and Space.",
         "startScene": "Content/Scenes/Main.scene.json"}, indent=2) + "\n")


# --- Pixel art: 16 pixels are a meter ---

OUTLINE = (38, 30, 48, 255)


class Pixels:
    """A small picture drawn with whole pixels."""

    def __init__(self, width, height):
        self.image = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        self.width, self.height = width, height

    def box(self, x, y, w, h, color):
        for j in range(y, y + h):
            for i in range(x, x + w):
                if 0 <= i < self.width and 0 <= j < self.height:
                    self.image.putpixel((i, j), (*color, 255) if len(color) == 3 else color)
        return self

    def dots(self, color, *points):
        for x, y in points:
            self.box(x, y, 1, 1, color)
        return self

    def disc(self, cx, cy, r, color):
        for j in range(self.height):
            for i in range(self.width):
                if (i + 0.5 - cx) ** 2 + (j + 0.5 - cy) ** 2 <= r * r:
                    self.box(i, j, 1, 1, color)
        return self

    def outline(self, color=OUTLINE):
        solid = self.image.copy()
        for j in range(self.height):
            for i in range(self.width):
                if solid.getpixel((i, j))[3] == 0 and any(
                        0 <= i + a < self.width and 0 <= j + b < self.height and solid.getpixel((i + a, j + b))[3] > 0
                        for a, b in ((1, 0), (-1, 0), (0, 1), (0, -1))):
                    self.image.putpixel((i, j), color)
        return self


def sheet(path, columns, rows, cell, pictures):
    image = Image.new("RGBA", (columns * cell[0], rows * cell[1]), (0, 0, 0, 0))
    for index, picture in pictures.items():
        image.paste(picture.image, (index % columns * cell[0], index // columns * cell[1]))
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(path)


SKIN, HAIR, SHIRT, SHIRT_DARK, TROUSERS, SHOES = (240, 190, 150), (120, 66, 40), (214, 66, 58), (166, 42, 48), (62, 82, 140), (70, 48, 44)


def figure_side(step=0, lift=0, arms=0):
    """24 x 24 pixels, looks to the right. step: legs apart (-3..3), lift: body up, arms: -1 back, 1 forward, 2 up."""
    p = Pixels(24, 24)
    top = 3 - lift
    for shift, color in ((-step, (48, 64, 112)), (step, TROUSERS)):  # the far leg first
        p.box(10 + shift // 2, 15 - lift, 3, 3, color).box(10 + shift, 18 - lift, 3, 3, color)
        p.box(10 + shift, 21 - lift, 4, 2, SHOES)
    p.box(9, top + 7, 6, 6, SHIRT).box(9, top + 7, 2, 6, SHIRT_DARK)
    p.box(8, top, 8, 7, SKIN).box(8, top - 1, 8, 3, HAIR).box(7, top, 2, 5, HAIR).dots((40, 40, 60), (13, top + 3), (13, top + 4))
    if arms == 2:
        p.box(13, top + 3, 2, 6, SHIRT_DARK).box(13, top + 2, 2, 2, SKIN)
    else:
        x = 11 + 2 * arms
        p.box(x, top + 8, 2, 4, SHIRT_DARK).box(x, top + 12, 2, 1, SKIN)
    return p.outline()


def figure_front(step=0, back=False):
    p = Pixels(24, 24)
    for x, up in ((9, step > 0), (12, step < 0)):
        p.box(x, 15, 3, 7 - up, TROUSERS).box(x, 21 - up, 3, 2, SHOES)
    p.box(8, 9, 8, 7, SHIRT).box(8, 14, 8, 2, SHIRT_DARK)
    for x, up in ((6, step < 0), (16, step > 0)):
        p.box(x, 10 - up, 2, 4, SHIRT_DARK).box(x, 14 - up, 2, 1, SKIN)
    p.box(8, 2, 8, 7, HAIR if back else SKIN).box(8, 1, 8, 3, HAIR).box(7, 2, 1, 5, HAIR).box(16, 2, 1, 5, HAIR)
    if not back:
        p.dots((40, 40, 60), (10, 5), (10, 6), (13, 5), (13, 6))
    return p.outline()


def player_sheet(path):
    side = [figure_side(), figure_side(lift=1), *(figure_side(step, lift, arms) for step, lift, arms in
                                                 ((3, 0, -1), (1, 1, 0), (-2, 0, 1), (-3, 0, 1), (-1, 1, 0), (2, 0, -1)))]
    others = [figure_side(2, 1, 2), figure_side(-2, 0, 2), figure_side(3, 0, 2)]
    front = [figure_front(), figure_front(1), figure_front(), figure_front(-1)]
    back = [figure_front(back=True), figure_front(1, True), figure_front(back=True), figure_front(-1, True)]
    sheet(path, 8, 3, (24, 24), dict(enumerate(side + others[:2] + [others[2]])) | {16 + i: p for i, p in enumerate(front + back)})


PLAYER_CLIPS = [{"name": name, "first": first, "count": count, "fps": fps, "loop": True} for name, first, count, fps in
                (("Idle", 0, 2, 2), ("Walk", 2, 6, 10), ("Run", 2, 6, 15), ("Jump", 8, 1, 1), ("Fall", 9, 1, 1),
                 ("Idle Down", 16, 1, 1), ("Walk Down", 16, 4, 8), ("Idle Up", 20, 1, 1), ("Walk Up", 20, 4, 8))]


def speckle(p, rng, colors, count, y0=0, y1=16):
    for _ in range(count):
        p.box(rng.randrange(16), rng.randrange(y0, y1), rng.choice((1, 1, 2)), 1, rng.choice(colors))
    return p


GRASS, GRASS_LIGHT, GRASS_DARK = (94, 176, 72), (134, 208, 92), (62, 134, 62)
EARTH, EARTH_LIGHT, EARTH_DARK = (134, 92, 62), (160, 114, 78), (104, 70, 52)
STONE, STONE_LIGHT, STONE_DARK = (132, 136, 152), (168, 172, 186), (94, 96, 114)


def platform_tiles(path):
    rng = random.Random(7)
    tiles = {}

    def ground(top, left, right):
        p = speckle(Pixels(16, 16).box(0, 0, 16, 16, EARTH), rng, (EARTH_LIGHT, EARTH_DARK), 12)
        if top:
            p.box(0, 0, 16, 4, GRASS).box(0, 0, 16, 1, GRASS_LIGHT)
            for x in range(0, 16, 2):
                p.box(x, 4, 1, rng.randrange(1, 4), GRASS_DARK if x % 4 else GRASS)
        if left:
            p.box(0, 3 if top else 0, 1, 16, EARTH_DARK)
        if right:
            p.box(15, 3 if top else 0, 1, 16, EARTH_DARK)
        return p

    tiles[0], tiles[1], tiles[2] = ground(True, True, False), ground(True, False, False), ground(True, False, True)
    tiles[8], tiles[9], tiles[10] = ground(False, True, False), ground(False, False, False), ground(False, False, True)
    for i, (left, right) in enumerate(((True, False), (False, False), (False, True))):  # wooden platform
        dark = (116, 76, 48)
        p = Pixels(16, 16).box(0, 0, 16, 14, (176, 122, 70)).box(0, 0, 16, 2, (212, 158, 96)).box(0, 6, 16, 1, dark).box(0, 13, 16, 1, dark)
        p.box(7, 2, 1, 4, dark).box(12, 7, 1, 6, dark).box(2, 7, 1, 6, dark)
        if left:
            p.box(0, 0, 1, 14, dark)
        if right:
            p.box(15, 0, 1, 14, dark)
        tiles[3 + i] = p
    brick = Pixels(16, 16).box(0, 0, 16, 16, (182, 92, 66))
    for y in range(0, 16, 4):
        brick.box(0, y + 3, 16, 1, (128, 62, 52)).box(4 if y % 8 else 12, y, 1, 4, (128, 62, 52)).box(0, y, 16, 1, (206, 118, 86))
    tiles[6] = brick
    crate = Pixels(16, 16).box(0, 0, 16, 16, (120, 78, 46)).box(1, 1, 14, 14, (190, 134, 78))
    for i in range(1, 15):
        crate.box(i, i, 2, 1, (150, 100, 58))
    tiles[7] = crate.box(0, 0, 16, 2, (150, 100, 58)).box(0, 14, 16, 2, (150, 100, 58))
    spikes = Pixels(16, 16)
    for x in (0, 5, 10):
        for k in range(8):
            spikes.box(x + 2 - k // 4 - (k > 6), 8 + k, 1 + 2 * (k // 4) + 2 * (k > 6), 1, STONE_LIGHT).box(x + 3, 9 + k, 1, 1, STONE_DARK)
    tiles[11] = spikes
    tuft = Pixels(16, 16)
    for x, h in ((2, 4), (4, 6), (6, 3), (9, 5), (11, 7), (13, 4)):
        tuft.box(x, 16 - h, 1, h, GRASS_DARK if x % 4 else GRASS)
    tiles[12] = tuft
    for index, petal in ((13, (236, 92, 110)), (14, (246, 206, 80))):
        tiles[index] = Pixels(16, 16).box(7, 9, 1, 7, GRASS_DARK).box(8, 12, 2, 1, GRASS).box(5, 5, 5, 5, petal).box(7, 7, 1, 1, (255, 246, 200))
    tiles[15] = Pixels(16, 16).disc(5, 11, 4.6, GRASS_DARK).disc(11, 10, 5.4, GRASS_DARK).disc(10, 9, 3.4, GRASS).box(0, 14, 16, 2, GRASS_DARK)
    tiles[16] = speckle(Pixels(16, 16).box(0, 0, 16, 16, STONE).box(0, 0, 16, 1, STONE_LIGHT).box(0, 15, 16, 1, STONE_DARK), rng, (STONE_LIGHT, STONE_DARK), 10)
    tiles[17] = Pixels(16, 16).box(7, 6, 2, 10, (116, 76, 48)).box(1, 2, 14, 7, (190, 134, 78)).box(3, 4, 10, 1, (116, 76, 48)).box(3, 6, 7, 1, (116, 76, 48))
    tiles[18] = Pixels(16, 16).box(2, 3, 2, 13, (190, 134, 78)).box(12, 3, 2, 13, (190, 134, 78)).box(0, 6, 16, 2, (160, 108, 64)).box(0, 11, 16, 2, (160, 108, 64))
    tiles[19] = Pixels(16, 16).box(6, 10, 4, 6, (240, 226, 200)).disc(8, 9, 6, (206, 60, 60)).box(0, 10, 16, 1, (0, 0, 0, 0)).box(5, 5, 2, 2, (255, 240, 230)).box(10, 7, 2, 2, (255, 240, 230)).box(6, 10, 4, 6, (240, 226, 200))
    sheet(path, 8, 3, (16, 16), tiles)


def above_tiles(path):
    rng = random.Random(11)
    grass = lambda: speckle(Pixels(16, 16).box(0, 0, 16, 16, GRASS), rng, (GRASS_LIGHT, (84, 162, 68)), 9)
    path_tile = lambda: speckle(Pixels(16, 16).box(0, 0, 16, 16, (214, 184, 132)), rng, ((228, 202, 152), (190, 158, 110)), 12)
    water = Pixels(16, 16).box(0, 0, 16, 16, (70, 140, 206))
    for x, y in ((2, 3), (9, 6), (4, 10), (11, 13)):
        water.box(x, y, 4, 1, (130, 190, 232))
    tiles = {0: grass(), 1: grass(), 2: grass(), 3: path_tile(), 4: water}
    for x, y, color in ((4, 4, (250, 240, 250)), (10, 9, (246, 206, 80)), (5, 12, (236, 120, 140))):
        tiles[2].box(x - 1, y, 3, 1, color).box(x, y - 1, 1, 3, color).box(x, y, 1, 1, (255, 250, 210))
    bridge = Pixels(16, 16).box(0, 0, 16, 16, (176, 122, 70))
    for x in range(0, 16, 4):
        bridge.box(x + 3, 0, 1, 16, (116, 76, 48)).box(x, 2, 3, 1, (212, 158, 96))
    tiles[5] = bridge.box(0, 0, 16, 1, (92, 60, 42)).box(0, 15, 16, 1, (92, 60, 42))
    floor = Pixels(16, 16).box(0, 0, 16, 16, (150, 104, 72))
    for y in range(0, 16, 4):
        floor.box(0, y + 3, 16, 1, (118, 80, 58)).box((y * 3) % 13, y, 1, 3, (118, 80, 58))
    tiles[6] = floor
    # Second row: things that stand on the ground (transparent around them).
    tiles[8] = Pixels(16, 16).box(7, 11, 3, 5, (110, 72, 48)).disc(8, 7, 7.2, (40, 104, 62)).disc(7, 6, 5.0, (62, 138, 72)).disc(6, 5, 2.4, (98, 172, 88))
    tiles[9] = Pixels(16, 16).disc(8, 9.5, 6.4, STONE_DARK).disc(7.5, 8.5, 5.4, STONE).disc(6, 7, 2.4, STONE_LIGHT)
    wall = Pixels(16, 16).box(0, 0, 16, 16, STONE)
    for y in range(0, 16, 5):
        wall.box(0, y + 4, 16, 1, STONE_DARK).box(5 if y % 2 else 11, y, 1, 4, STONE_DARK).box(0, y, 16, 1, STONE_LIGHT)
    tiles[10] = wall
    tiles[11] = Pixels(16, 16).box(0, 0, 16, 16, (128, 84, 52)).box(1, 1, 6, 14, (176, 122, 70)).box(9, 1, 6, 14, (176, 122, 70)).box(6, 6, 4, 4, (244, 204, 84)).box(7, 8, 2, 1, OUTLINE)
    tiles[12] = Pixels(16, 16).box(2, 4, 2, 11, (190, 134, 78)).box(12, 4, 2, 11, (190, 134, 78)).box(0, 6, 16, 2, (160, 108, 64)).box(0, 11, 16, 2, (160, 108, 64))
    tiles[13] = Pixels(16, 16).disc(5, 10, 4.8, (52, 120, 62)).disc(11, 9, 5.0, (52, 120, 62)).disc(9, 7, 3.4, (84, 160, 80)).dots((226, 70, 80), (5, 9), (11, 11), (12, 6), (8, 12))
    sheet(path, 8, 2, (16, 16), tiles)


def pickups(root):
    coins = {}
    for i, half in enumerate((5, 4, 2, 1, 2, 4)):
        coins[i] = Pixels(16, 16).box(8 - half, 4, 2 * half, 8, (246, 196, 60)).box(8 - max(half - 1, 1), 3, 2 * max(half - 1, 1), 10, (246, 196, 60))
        coins[i].box(8 - max(half - 2, 0), 5, max(half - 2, 0), 6, (255, 236, 150)).outline((130, 80, 30, 255))
    sheet(root / "Content/Textures/coin.png", 6, 1, (16, 16), coins)
    (root / "Content/Sounds").mkdir(parents=True, exist_ok=True)
    shutil.copy(ROOT.parent / "assets/sounds/chime.wav", root / "Content/Sounds/chime.wav")


def pixel_hills(path, size, color, light, base, waves):
    w, h = size
    image = Image.new("RGBA", size, (*color, 0))
    for x in range(w):
        a = 2.0 * math.pi * x / w
        top = int(h * base + sum(s * h * math.sin(k * a + p) for k, s, p in waves))
        for y in range(max(top, 0), h):
            image.putpixel((x, y), (*(light if y < top + 2 + (x * 7 % 5 == 0) else color), 255))
    image.save(path)


def tile_map(cells, **settings):
    """cells: {(x, y): tile}, tiles numbered from 1. As TileMapToJson writes it."""
    chunks = {}
    for (x, y), tile in cells.items():
        if tile:
            chunks.setdefault((y // 16, x // 16), [0] * 256)[y % 16 * 16 + x % 16] = tile
    out = []
    for (cy, cx), tiles in sorted(chunks.items()):
        runs = []
        for tile in tiles:
            if runs and runs[-1][1] == tile:
                runs[-1][0] += 1
            else:
                runs.append([1, tile])
        out.append({"at": [cx, cy], "tiles": " ".join(f"{n}x{t}" if n > 1 else str(t) for n, t in runs)})
    return {**settings, "chunks": out}


SOUND = ("Audio.PlaySound", {"Sound": {"type": "string", "value": "Content/Sounds/chime.wav"}, "Volume": {"type": "float", "value": 0.4}}, {})
SAY = lambda text: ("Debug.Print", {"Text": {"type": "string", "value": text}, "Duration": {"type": "float", "value": 6.0}}, {})
picture_16 = lambda image, **extra: {"image": f"../Textures/{image}.png", "pixelsPerMeter": 16, "smooth": False, **extra}


def coin_entity(s, i, position):
    s.add(f"Coin {i + 1}", position, sprite=picture_16("coin", columns=6, facing="camera"),
          spriteAnimator={"clips": [{"name": "Turn", "first": 0, "count": 6, "fps": 9, "loop": True}], "clip": "Turn"},
          rigidBody={"type": "static"}, collider={"shape": "sphere", "radius": 0.4, "trigger": True},
          script={"graph": "../Scripts/Coin.ugraph"})


def save_template(root, scene, name, description):
    (root / "Content/Scenes").mkdir(parents=True, exist_ok=True)
    (root / "Content/Scenes/Main.scene.json").write_text(json.dumps(scene, indent=2) + "\n")
    (root / "template.json").write_text(json.dumps(
        {"name": name, "description": description, "startScene": "Content/Scenes/Main.scene.json"}, indent=2) + "\n")


def flat_renderer(background):
    return {"lighting": {"plainBackground": True, "background": background},
            "post": {"autoExposure": False, "exposure": 1.0, "bloom": False, "tonemapper": "None"}, "taa": {"enabled": False}}


def platformer_2d():
    root = ROOT / "Platformer2D"
    textures = root / "Content/Textures"
    textures.mkdir(parents=True, exist_ok=True)
    platform_tiles(textures / "tiles.png")
    player_sheet(textures / "player.png")
    pickups(root)
    pixel_hills(textures / "hills_far.png", (384, 128), (150, 190, 222), (172, 208, 234), 0.45, ((1, 0.12, 0.3), (3, 0.08, 1.0)))
    pixel_hills(textures / "hills_near.png", (384, 128), (108, 168, 150), (130, 190, 162), 0.6, ((2, 0.10, 1.2), (5, 0.04, 0.0)))
    flag = {}
    for i in range(4):
        p = Pixels(24, 32).box(3, 1, 2, 31, (190, 190, 200))
        for x in range(15):
            p.box(5 + x, 3 + round(1.4 * math.sin(x * 0.55 + i * math.pi / 2)), 1, 9, (230, 70, 80) if x % 8 < 4 else (250, 236, 230))
        flag[i] = p.outline()
    sheet(textures / "flag.png", 4, 1, (24, 32), flag)

    on_player(root, "Coin.ugraph", [SOUND, ("Entity.Destroy", {}, {})])
    on_player(root, "BackToStart.ugraph", [
        ("Entity.SetPosition", {"Position": {"type": "vec3", "value": [-4.0, 0.1, 0.0]}}, {"Target": [1, "Other"]})])
    on_player(root, "Goal.ugraph", [SOUND, SAY("You made it!")])

    # The surface of every column; None: a gap.
    surface = {}
    for first, last, top in ((-14, -9, 5), (-8, 6, 0), (7, 10, 1), (11, 15, 2), (19, 30, 0), (34, 41, 1), (42, 60, 0), (61, 68, 6)):
        surface.update({x: top for x in range(first, last + 1)})
    level, plants = {}, {}
    for x, top in surface.items():
        left, right = surface.get(x - 1, -99), surface.get(x + 1, -99)
        for y in range(-7, top):
            grass = y == top - 1
            edge = 0 if left <= y and x > -14 else 2 if right <= y and x < 68 else 1
            level[x, y] = (1 if grass else 9) + edge
    for first, last, y in ((3, 5, 2), (21, 23, 2), (26, 29, 2), (45, 47, 2), (50, 52, 4)):
        for x in range(first, last + 1):
            level[x, y] = 4 if x == first else 6 if x == last else 5
    for x, y in ((13, 5), (14, 5), (55, 2), (56, 2), (57, 2)):
        level[x, y] = 7
    for x, y in ((-6, 0), (38, 1), (39, 1), (39, 2)):
        level[x, y] = 8
    for x in (26, 27, 28):
        plants[x, 0] = 12
    for x, tile in ((-7, 16), (-3, 14), (-1, 13), (1, 13), (2, 15), (8, 13), (9, 20), (12, 16), (19, 13), (22, 14), (24, 13), (30, 16),
                    (35, 15), (41, 13), (43, 14), (46, 13), (49, 16), (51, 20), (54, 13), (59, 15)):
        plants[x, surface[x]] = tile
    plants[-5, 0] = 18

    s = SceneFile()
    s.add("Level", tileMap=tile_map(level, image="../Textures/tiles.png", columns=8, rows=3, order=-2,
                                    solid=[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 17]))
    s.add("Plants and Spikes", tileMap=tile_map(plants, image="../Textures/tiles.png", columns=8, rows=3, order=-1))
    s.add("Hills Far", (0, 3.5, -40), sprite=picture_16("hills_far", order=-30, repeat=[8, 1], parallax=[0.8, 0.7]))
    s.add("Hills Near", (0, 1.0, -30), sprite=picture_16("hills_near", order=-20, repeat=[10, 1], parallax=[0.5, 0.4]))
    for i, (x, y) in enumerate(((3.5, 3.8), (5.5, 3.8), (13.5, 3.0), (17.5, 4.2), (22.5, 3.8), (27.5, 3.8), (32.5, 3.0), (39.5, 4.0),
                                (46.5, 3.8), (51.5, 5.8), (56.5, 3.8))):
        coin_entity(s, i, (x, y, 0))
    trigger = lambda name, x, y, w, h, graph: s.add(
        name, (x, y, 0), rigidBody={"type": "static"}, collider={"shape": "box", "halfExtents": [w / 2, h / 2, 2], "trigger": True},
        script={"graph": f"../Scripts/{graph}.ugraph"})
    trigger("Below", 27, -11, 120, 2, "BackToStart")
    trigger("Spikes", 27.5, 0.2, 2.6, 0.4, "BackToStart")
    s.add("Goal", (58.5, 0, 0), sprite=picture_16("flag", columns=4, pivot=[0.2, 0.0], order=-1),
          spriteAnimator={"clips": [{"name": "Wave", "first": 0, "count": 4, "fps": 6, "loop": True}], "clip": "Wave"},
          rigidBody={"type": "static"}, collider={"shape": "box", "halfExtents": [0.4, 1, 1], "center": [0, 1, 0], "trigger": True},
          script={"graph": "../Scripts/Goal.ugraph"})
    player = s.add("Player", (-4, 0.05, 0), character={"height": 1.35, "radius": 0.3, "jumpSpeed": 12.5, "keepInPlane": True,
                                                       "rotation": "movement"},
                   tags=["Player"], player={"walkSpeed": 4.5, "sprintSpeed": 7.0, "view": "side", "viewHeight": 11.0})
    s.add("Picture", parent=player, sprite=picture_16("player", columns=8, rows=3, pivot=[0.5, 0.04], facing="camera"),
          spriteAnimator={"clips": PLAYER_CLIPS[:5], "clip": "Idle", "automatic": True})
    save_template(root, {"version": 1, "entities": s.entities, "physics": {"gravity": [0, -23, 0]},
                         "camera": {"position": [4, 3, 40], "yaw": 0.0, "pitch": 0.0, "fovY": 0.9, "nearPlane": 0.05, "moveSpeed": 4.0,
                                    "viewHeight": 14.0},
                         "renderer": flat_renderer([0.62, 0.82, 0.95])},
                  "2D Platformer", "Run and jump through a level made of tiles: coins, spikes, a goal. Play, then A / D and Space. "
                                   "Select 'Level' to paint it.")


def above_2d():
    root = ROOT / "Above2D"
    textures = root / "Content/Textures"
    textures.mkdir(parents=True, exist_ok=True)
    above_tiles(textures / "tiles.png")
    player_sheet(textures / "player.png")
    pickups(root)
    key = Pixels(16, 16).disc(5, 6, 3.6, (246, 206, 80)).disc(5, 6, 1.5, (0, 0, 0, 0)).box(8, 5, 6, 2, (246, 206, 80)).box(11, 7, 1, 2, (246, 206, 80)).box(13, 7, 1, 3, (246, 206, 80))
    chest = Pixels(16, 16).box(2, 4, 12, 10, (150, 92, 52)).box(2, 4, 12, 4, (186, 120, 66)).box(2, 8, 12, 1, (92, 58, 42)).box(7, 7, 2, 3, (246, 206, 80))
    sheet(textures / "key.png", 1, 1, (16, 16), {0: key.outline()})
    sheet(textures / "chest.png", 1, 1, (16, 16), {0: chest.outline()})

    rng = random.Random(5)
    width, height = 40, 26
    ground = {(x, y): rng.choice((1, 1, 1, 2, 2, 3)) for x in range(width) for y in range(height)}
    walls = {}
    for x in range(width):  # the border of the forest
        for y in range(height):
            if x < 2 or y < 2 or x >= width - 2 or y >= height - 2:
                walls[x, y] = 9
    river = lambda y: 20 + round(1.6 * math.sin(y * 0.45))
    for y in range(height):
        for x in range(river(y), river(y) + 3):
            ground[x, y], walls[x, y] = 5, 0
    keep = set()
    def walk(x0, y0, x1, y1):  # paths: first along x, then along y
        for x in range(min(x0, x1), max(x0, x1) + 1):
            keep.update({(x, y0), (x, y0 + 1)})
        for y in range(min(y0, y1), max(y0, y1) + 2):
            keep.update({(x1, y), (x1 + 1, y)})
    walk(5, 12, 30, 12)
    walk(30, 12, 31, 15)
    walk(8, 12, 9, 20)
    for cell in keep:
        ground[cell] = 6 if ground[cell] == 5 else 4
        walls.pop(cell, None)
    water = [c for c, tile in ground.items() if tile == 5]
    for x in range(27, 36):  # the house
        for y in range(16, 22):
            ground[x, y] = 7
            if x in (27, 35) or y in (16, 21):
                walls[x, y] = 11
    walls[31, 16] = 12  # its door
    for x in range(10, 17):  # a garden
        walls[x, 5] = walls[x, 9] = 13
    for y in range(6, 9):
        walls[16, y] = 13
    for x, y in ((12, 7), (14, 6), (14, 8)):
        walls[x, y] = 14
    coins = ((13, 13), (18, 12), (26, 13), (11, 7), (13, 6), (13, 8), (25, 5), (29, 19), (33, 19))
    free = {(x + a, y + b) for x, y in (*coins, (9, 21)) for a in (-1, 0, 1) for b in (-1, 0, 1)}
    inside = lambda x, y: 26 <= x <= 36 and 15 <= y <= 22 or 9 <= x <= 17 and 4 <= y <= 10
    for _ in range(90):
        x, y = rng.randrange(2, width - 2), rng.randrange(2, height - 2)
        if ground[x, y] <= 3 and (x, y) not in walls and not inside(x, y) and (x, y) not in free:
            walls[x, y] = rng.choice((9, 9, 9, 10, 14))

    # The middle of the map is the origin; lying on the ground its up is away from the viewer.
    place = lambda x, y, up=0.0: (x + 0.5 - width / 2, up, -(y + 0.5 - height / 2))
    shift = lambda cells: {(x - width // 2, y - height // 2): t for (x, y), t in cells.items()}
    lying = (-0.70710678, 0, 0, 0.70710678)

    vec = lambda v: {"type": "vec3", "value": list(v)}
    tile = lambda n: {"type": "int", "value": n}
    text = lambda t: {"type": "string", "value": t}
    on_player(root, "Coin.ugraph", [SOUND, ("Entity.Destroy", {}, {})])
    on_player(root, "Key.ugraph", [
        SOUND, SAY("The door of the house is open now."),
        ("TileMap.SetTile", {"Location": vec(place(31, 16)), "Tile": tile(0)}, {"Target": [100, "Entity"]}),
        ("Entity.Destroy", {}, {})], pure=[("Entity.FindByName", {"Name": text("Walls and Trees")})])
    on_player(root, "Chest.ugraph", [SOUND, SAY("You found the treasure!")])

    s = SceneFile()
    s.add("Ground", rotation=lying, tileMap=tile_map(shift(ground), image="../Textures/tiles.png", columns=8, rows=2, order=-2, ground=True,
                                                     solid=[5]))
    s.add("Walls and Trees", rotation=lying, tileMap=tile_map(shift(walls), image="../Textures/tiles.png", columns=8, rows=2, order=-1,
                                                              solid=[9, 10, 11, 12, 13, 14]))
    for i, (x, y) in enumerate(coins):
        if (x, y) in walls or (x, y) in water:
            raise SystemExit(f"coin {i + 1} is inside of something")
        coin_entity(s, i, place(x, y, 0.5))
    thing = lambda name, x, y, graph: s.add(
        name, place(x, y, 0.5), sprite=picture_16(name.lower(), facing="camera"), rigidBody={"type": "static"},
        collider={"shape": "box", "halfExtents": [0.45, 0.5, 0.45], "trigger": True}, script={"graph": f"../Scripts/{graph}.ugraph"})
    thing("Key", 9, 21, "Key")
    thing("Chest", 31, 20, "Chest")
    player = s.add("Player", (place(5, 12)[0], 0.05, place(5, 12)[2]), character={"height": 1.2, "radius": 0.3, "rotation": "movement"},
                   tags=["Player"], player={"walkSpeed": 4.0, "sprintSpeed": 6.5, "view": "above", "viewHeight": 13.0})
    s.add("Picture", (0, 0.6, 0), parent=player, sprite=picture_16("player", columns=8, rows=3, pivot=[0.5, 0.25], facing="camera"),
          spriteAnimator={"clips": PLAYER_CLIPS, "clip": "Idle Down", "automatic": True})
    save_template(root, {"version": 1, "entities": s.entities,
                         "camera": {"position": [0, 40, 0], "yaw": 0.0, "pitch": -1.55, "fovY": 0.9, "nearPlane": 0.05, "moveSpeed": 4.0,
                                    "viewHeight": 20.0},
                         "renderer": flat_renderer([0.02, 0.14, 0.05])},
                  "2D from Above", "Explore a small world of tiles: find the key, open the house. Play, then W A S D. "
                                   "Select 'Ground' or 'Walls and Trees' to paint.")


if __name__ == "__main__":
    side_25d()
    platformer_2d()
    above_2d()
