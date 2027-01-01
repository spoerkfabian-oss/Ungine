# Regeln ohne Programmieren
@part Es passiert etwas

Mit **Blueprints** sagst du deinem Spiel, was passieren soll. Du schreibst keinen Text, sondern verbindest Kästen mit Linien. Ein Kasten heißt **Node**.
@show blueprint

![Ein Blueprint, der etwas drehen lässt](blueprints.png)

## So liest man es

- Mit **Ereignissen** fängt alles an: „wenn das Spiel beginnt“, „in jedem Bild“, „wenn mich etwas berührt“.
- Die weißen Linien sagen, in welcher Reihenfolge es weitergeht.
- Die bunten Linien tragen Werte: Zahlen, Texte oder Dinge aus der Szene.

## Dein erster Blueprint

1. Klick in `Content` auf `Add` und dann auf `Blueprint`.
@show content > Add >> Blueprint
2. Klick mit der rechten Maustaste auf die leere Fläche und such `Tick`. Das passiert in jedem Bild.
3. Zieh vom weißen Pfeil eine Linie ins Leere, lass los und such `Add World Rotation`.
4. Trag bei `Degrees` in der Mitte eine 1 ein und speichere mit {key:save|Ctrl+S}.
5. Zieh den Blueprint aus `Content` auf ein ausgewähltes Ding, oder gib ihm im `Inspector` die Component `Script (Blueprint)`.
@show inspector > Add component >> Script (Blueprint)
6. Drück {key:play|Ctrl+P}. Es dreht sich.
@show toolbar > play

Oder lass das Buch einen Würfel mit so einem Blueprint bauen. Seine Geschwindigkeit kannst du im `Inspector` ändern:
@do asset_write {"file":"Content/Scripts/BookSpin.ugraph","force":true,"content":{"version":2,"nextId":6,"comments":[],"nodes":[{"id":1,"position":[0,0],"type":"Event.Tick"},{"id":2,"param":"Speed","position":[0,160],"type":"Variable.Get"},{"id":3,"position":[240,140],"type":"Math.MultiplyFloat"},{"id":4,"position":[480,120],"type":"Vector.Make"},{"id":5,"position":[740,0],"type":"Entity.AddRotation"}],"links":[{"from":[1,"Out"],"to":[5,"In"]},{"from":[2,"Value"],"to":[3,"A"]},{"from":[1,"Delta Seconds"],"to":[3,"B"]},{"from":[3,"Result"],"to":[4,"Y"]},{"from":[4,"Vector"],"to":[5,"Degrees"]}],"variables":[{"name":"Speed","type":"float","value":90.0,"exposed":true}]}}
@do entity_create {"kind":"cube","name":"Spinning cube","position":[0,1,0],"components":{"script":{"graph":"Content/Scripts/BookSpin.ugraph"}}}
@do select {"entities":["$new"]}
@do camera {"lookAt":[0,1,0],"position":[2.5,2.2,4]}

Sieh dir jetzt an, wie er aufgebaut ist:
@do asset_open {"file":"Content/Scripts/BookSpin.ugraph"}

## Wenn etwas nicht geht

- Ein rotes Zeichen in der Leiste des Blueprints zeigt Fehler. Klick darauf, dann steht da, was fehlt.
- Der Node `Print String` schreibt einen Text auf den Bildschirm. So siehst du, ob eine Stelle erreicht wird.

@see collect
