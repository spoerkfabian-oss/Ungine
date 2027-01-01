# Dinge fallen und rollen lassen

Ungine rechnet aus, wie Dinge fallen, rollen, stoßen und umkippen. Du sagst nur, was sich bewegen darf.

## Fest oder beweglich

Ein neuer Würfel ist **fest**: Man kann daraufstehen, aber er fällt nicht. So wird er beweglich:

1. Wähl den Würfel aus und setz ihn ein Stück in die Luft.
2. Klick im `Inspector` auf `Add component` und dann auf `Dynamic body`.
@show inspector > Add component >> Dynamic body
3. Drück {key:play|Ctrl+P}. Er fällt.
@show toolbar > play

Hier ist ein ganzer Stapel mit einer Kugel, die ihn umwirft. Lass ihn aufbauen und drück dann auf Abspielen:
@do entity_create {"kind":"plane","name":"Stack floor","position":[0,0.02,0],"scale":[20,1,20]}
@do entity_create {"name":"Book stack","position":[0,0,0],"children":[{"kind":"cube","name":"Crate 1","position":[-1.05,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 2","position":[0.0,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 3","position":[1.05,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 4","position":[-1.05,1.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 5","position":[0.0,1.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 6","position":[1.05,1.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 7","position":[-1.05,2.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 8","position":[0.0,2.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":2}}},{"kind":"cube","name":"Crate 9","position":[1.05,2.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.75,0.48,0.2,1]}}},"rigidBody":{"type":"dynamic","mass":2}}}]}
@do entity_create {"kind":"sphere","name":"Heavy ball","position":[0,6,0.3],"scale":[1.6,1.6,1.6],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[0.7,0.05,0.04,1]}}},"rigidBody":{"type":"dynamic","mass":80}}}
@do camera {"lookAt":[0,3.2,0],"position":[4.5,3.5,8]}

![Eine Kugel über einem Stapel Kisten](physics.png)

## Schwer, glatt, federnd

- `Rigid Body` bestimmt das Gewicht (`Mass`) und wie stark die Schwerkraft zieht.
- `Collider` ist die unsichtbare Form, gegen die andere Dinge stoßen. Dort stellst du auch ein, wie glatt und wie federnd sie ist.

Mit `Show` im `Viewport` machst du diese Formen sichtbar.
@show viewport > Show >> Colliders

## Türen und Pendel

Ein **Joint** verbindet zwei Dinge: eine Tür mit ihrem Rahmen, ein Pendel mit der Decke, ein Rad mit dem Wagen.

1. Gib der Tür einen `Dynamic body` und dann einen `Joint`.
@show inspector > Add component >> Joint
2. Unter `Type` nimmst du `Hinge`, das ist ein Scharnier. Ohne zweites Ding hängt es fest in der Luft.
3. `Min angle` und `Max angle` sagen, wie weit die Tür aufgeht. Mit `Motor` auf `Position` fällt sie von selbst zu.

Hier rollt eine Kugel gegen eine Tür:
@do entity_create {"kind":"plane","name":"Door floor","position":[0,0.02,0],"scale":[12,1,12]}
@do entity_create {"kind":"cube","name":"Swing door","position":[0,1.1,0],"scale":[1.4,2.1,0.12],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.55,0.3,0.12,1]}}},"rigidBody":{"type":"dynamic","mass":8},"joint":{"type":"hinge","anchor":[-0.5,0,0],"anchorRotation":[0,0,0.7071068,0.7071068],"minLimit":-1.9,"maxLimit":1.9,"motor":{"mode":"position","target":0,"frequency":0.4,"damping":0.5}}}}
@do entity_create {"kind":"cube","name":"Ramp","position":[0.2,0.75,3.6],"rotationDegrees":[-25,0,0],"scale":[1.4,0.1,3.2],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.3,0.32,0.36,1]}}}}}
@do entity_create {"kind":"sphere","name":"Door ball","position":[0.2,2.0,4.5],"scale":[0.8,0.8,0.8],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[0.7,0.05,0.04,1]}}},"rigidBody":{"type":"dynamic","mass":15}}}
@do camera {"lookAt":[0,0.9,0.8],"position":[5,3.2,5.5]}
@show toolbar > play

![Eine Kugel auf einer Rampe vor einer Tür](door.png)

## Schwerkraft wie auf dem Mond

Die Schwerkraft gilt für die ganze Szene. Du findest sie in `Renderer` unter `Physics`. Auf dem Mond sind es 1,6 statt 9,8.
@show renderer > Physics
@do scene_set {"physics":{"gravity":[0,-1.6,0]}}

@see materials
