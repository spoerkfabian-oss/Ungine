# Farben und Oberflächen

Ein **Material** sagt, wie eine Oberfläche aussieht: rot wie Lack, matt wie Kreide oder blank wie Gold.

## Ein eigenes Material

1. Klick in `Content` auf `Add` und dann auf `Material`. Ein neues Fenster geht auf.
@show content > Add >> Material
2. Stell links unter `Parameters` die Farbe und die Werte ein. Die Kugel zeigt sofort, wie es aussieht.
3. Speichere mit {key:save|Ctrl+S}.
4. Zieh das Material aus `Content` auf ein Ding im `Viewport`.

Hier ist eine goldene Kugel, fertig gemacht:
@do asset_write {"file":"Content/Materials/BookGold.umat","force":true,"content":{"version":1,"nextId":5,"settings":{"blendMode":"Opaque","shadingModel":"Lit"},"nodes":[{"id":1,"position":[420,0],"type":"Material.Output"},{"id":2,"param":"BaseColor","position":[80,-120],"type":"Param.Vector"},{"id":3,"param":"Metallic","position":[80,60],"type":"Param.Scalar"},{"id":4,"param":"Roughness","position":[80,140],"type":"Param.Scalar"}],"links":[{"from":[2,"RGB"],"to":[1,"BaseColor"]},{"from":[3,"Value"],"to":[1,"Metallic"]},{"from":[4,"Value"],"to":[1,"Roughness"]}],"parameters":[{"name":"BaseColor","type":"Vector","value":[1.0,0.68,0.2,1.0]},{"name":"Roughness","range":[0,1],"type":"Scalar","value":[0.22,0,0,0]},{"name":"Metallic","range":[0,1],"type":"Scalar","value":[1.0,0,0,0]}]}}
@do entity_create {"kind":"sphere","name":"Golden ball","position":[0,1,0],"components":{"materialOverrides":{"materials":["Content/Materials/BookGold.umat"]}}}
@do camera {"lookAt":[0,1,0],"position":[1.5,1.8,3]}

![Eine goldene Kugel](materials.png)

## Die drei wichtigsten Werte

- `BaseColor` ist die Farbe.
- `Metallic` ist 0 für Holz, Stein und Kunststoff und 1 für Metall.
- `Roughness` ist 0 für spiegelglatt und 1 für ganz matt.

## Bilder auf Oberflächen

Hol ein Bild mit `Import` in dein Projekt. Im Fenster des Materials legst du es mit einem Baustein auf die Farbe. Die Bausteine findest du mit der rechten Maustaste.
@show content > Import

> Brauchst du dasselbe Material in anderen Farben? Klick es in `Content` mit rechts an und nimm `Create instance`. Die Kopie ändert nur, was du änderst.

## Klang und Halt

Ein `Physics material` sagt, wie glatt und wie federnd etwas ist und wie es heißt, zum Beispiel „Eis“. Du wählst es im `Inspector` beim `Collider` aus.
@show content > Add >> Physics material

@see content
