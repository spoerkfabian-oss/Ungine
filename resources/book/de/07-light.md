# Licht und Himmel
@part Deine Welt

Licht macht die Stimmung. Dieselbe Szene wirkt mittags fröhlich und nachts unheimlich.

## Die Sonne

In `Renderer` unter `Lighting` stellst du die Sonne ein. `Sun elevation` ist die Höhe: Ein kleiner Wert gibt Abendlicht mit langen Schatten. `Sun azimuth` dreht sie um die Szene herum.
@show renderer > Lighting
@do scene_set {"renderer":{"lighting":{"sunDirection":[-0.8,-0.18,-0.55],"sunColor":[1.0,0.62,0.35]}}}

Der Himmel und das Licht aus allen Richtungen passen sich von selbst an.

## Lampen

- `Point Light` leuchtet in alle Richtungen, wie eine Glühbirne.
@show hierarchy > Add >> Point Light
@do entity_create {"kind":"plane","name":"Lamp floor","position":[0,0.02,0],"scale":[10,1,10]}
@do entity_create {"kind":"empty","name":"Book lamp","position":[0,1.5,0],"components":{"light":{"type":"point","color":[1,0.6,0.25],"intensity":30}},"children":[{"kind":"cube","name":"Wall","position":[-0.9,-1,-0.8],"scale":[0.5,1,0.5]},{"kind":"sphere","name":"Pearl","position":[0.9,-1.1,-0.2],"scale":[0.8,0.8,0.8]}]}
@do camera {"lookAt":[0,0.6,0],"position":[2.2,1.8,3.8]}
- `Spot Light` leuchtet wie eine Taschenlampe in eine Richtung.
@show hierarchy > Add >> Spot Light

Farbe und Stärke stehen im `Inspector` unter `Light`. Dort schaltest du auch die Schatten ein und aus.

![Eine warme Lampe über einem Boden am Abend](light.png)

## Nebel

Nebel für die ganze Welt ist in `Renderer` unter `Fog`. Für Nebel an nur einer Stelle nimmst du ein `Fog Volume`.
@show renderer > Fog
@show hierarchy > Add >> Fog Volume

## Heller, dunkler, leuchtender

Unter `Post processing` änderst du das fertige Bild: `Exposure` macht es heller oder dunkler, `Bloom` lässt helle Stellen leuchten.
@show renderer > Post processing

## Nur die Farben oder nur das Licht

Der Knopf mit der Glühbirne oben im `Viewport` zeigt deine Welt anders. `Without light` zeigt nur die Farben, auch wo es dunkel ist. Bei `Only light` ist alles grau, und du siehst genau, was deine Lampen tun. Im Spiel ändert das nichts.
@show viewport > look

@see physics
