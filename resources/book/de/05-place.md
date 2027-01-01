# Dinge aufstellen

Alles in deiner Welt hat einen Ort, eine Drehung und eine Größe. Die änderst du mit drei Werkzeugen oder mit Zahlen.

## Die drei Werkzeuge

1. Nimm einen Würfel zum Üben.
@show hierarchy > Add >> Cube
@do entity_create {"kind":"cube","name":"Practice cube","position":[0,0.5,0]}
@do select {"entities":["$new"]}
@do camera {"lookAt":[0,0.5,0],"position":[3,2.5,5]}
2. **Verschieben** mit {key:tool-move|1}: Zieh an einem der drei bunten Pfeile.
@show viewport > move
3. **Drehen** mit {key:tool-rotate|2}: Zieh an einem der Ringe. Du musst ihn nicht genau treffen: Der gelbe Ring ist der, den du greifst.
@show viewport > rotate
4. **Größe ändern** mit {key:tool-scale|3}: Zieh an einem der Griffe.
@show viewport > scale

![Ein ausgewählter Würfel mit den Pfeilen zum Verschieben](place.png)

## Genau mit Zahlen

Im `Inspector` steht unter `Transform` der genaue Ort in Metern. Zieh mit der Maus über eine Zahl oder klick sie doppelt an und tipp eine neue ein.
@show inspector > Transform

Unter `More` stehen Werte, die man selten braucht. Was du im `Inspector` zuklappst, bleibt zu, auch beim nächsten Start. Mit der rechten Maustaste auf einer Überschrift klappst du alles auf einmal zu oder auf.

## Kopieren und löschen

- {key:duplicate|Ctrl+D} macht eine Kopie. So baust du schnell eine Mauer oder eine Treppe.
- {key:delete|Del} (auf deutschen Tastaturen Entf) löscht das Ausgewählte.
- Mit Strg oder Umschalt und einem Klick wählst du mehrere Dinge zugleich aus.

Hier ist eine kleine Treppe aus fünf Würfeln:
@do entity_create {"name":"Book stairs","position":[0,0,0],"children":[{"kind":"cube","name":"Step 1","position":[0,0.15,-0.0],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 2","position":[0,0.44999999999999996,-0.6],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 3","position":[0,0.75,-1.2],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 4","position":[0,1.0499999999999998,-1.7999999999999998],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 5","position":[0,1.3499999999999999,-2.4],"scale":[2,0.3,0.6]}]}
@do camera {"lookAt":[0,0.7,-1],"position":[4,3,5]}

## Dinge zusammenfassen

Zieh in `Hierarchy` ein Ding auf ein anderes. Dann gehört es dazu und bewegt sich mit. So bleiben alle Stufen der Treppe zusammen, wenn du sie verschiebst.

## Neue Fähigkeiten geben

Ein Ding kann mehr, wenn du ihm eine **Component** gibst, zum Beispiel ein Licht, einen Klang oder ein Gewicht. Das geht unten im `Inspector`.
@show inspector > Add component

@see figure
