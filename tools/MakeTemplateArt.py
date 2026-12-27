#!/usr/bin/env python3
"""Draws the pictures of the 2D templates and writes the scene of templates/Side25D.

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


def on_player(root, name, actions):
    """A Blueprint: when the player touches this entity, `actions` one after the other."""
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
    (root / "Content/Scripts").mkdir(parents=True, exist_ok=True)
    graph = {"version": 2, "nextId": 4 + len(actions), "variables": [], "nodes": nodes,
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


if __name__ == "__main__":
    side_25d()
