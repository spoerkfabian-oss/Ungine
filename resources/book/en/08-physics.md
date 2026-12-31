# Letting things fall and roll

Ungine works out how things fall, roll, hit and tip over. You only say what may move.

## Fixed or movable

A new cube is **fixed**: you can stand on it, but it does not fall. This makes it movable:

1. Select the cube and move it up into the air.
2. In the `Inspector` click `Add component` and then `Dynamic body`.
@show inspector > Add component >> Dynamic body
3. Press {key:play|Ctrl+P}. It falls.
@show toolbar > play

Here is a whole stack and a ball that knocks it over. Let the book build it, then press play:
@do entity_create {"kind":"plane","name":"Stack floor","position":[0,0.02,0],"scale":[20,1,20]}
@do entity_create {"name":"Book stack","position":[0,0,0],"children":[{"kind":"cube","name":"Crate 1","position":[-1.05,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 2","position":[0.0,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 3","position":[1.05,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 4","position":[-1.05,1.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 5","position":[0.0,1.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 6","position":[1.05,1.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 7","position":[-1.05,2.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 8","position":[0.0,2.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 9","position":[1.05,2.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}}]}
@do entity_create {"kind":"sphere","name":"Heavy ball","position":[0,6,0.3],"scale":[1.6,1.6,1.6],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[0.7,0.05,0.04,1]}}},"rigidBody":{"type":"dynamic","mass":80}}}
@do camera {"lookAt":[0,3.2,0],"position":[4.5,3.5,8]}

![A ball above a stack of crates](physics.png)

## Heavy, smooth, bouncy

- `Rigid Body` sets the weight (`Mass`) and how strongly gravity pulls.
- `Collider` is the invisible shape that other things hit. How smooth and how bouncy it is, is set there too.

`Show` in the `Viewport` makes these shapes visible.
@show viewport > Show >> Colliders

## Gravity as on the moon

Gravity counts for the whole scene. It is in `Renderer` under `Physics`. On the moon it is 1.6 instead of 9.8.
@show renderer > Physics
@do scene_set {"physics":{"gravity":[0,-1.6,0]}}

@see materials
