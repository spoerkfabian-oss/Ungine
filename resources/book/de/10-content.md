# Modelle, Bilder und Vorlagen

Alles, was dein Spiel braucht, liegt in deinem Projekt unter `Content`: Modelle, Bilder, Klänge, Szenen und Blueprints.
@show content

## Eigene Dateien hereinholen

1. Öffne in `Content` den Ordner, in den die Datei soll. Neue Ordner machst du mit `Add` und `Folder`.
@show content > Add >> Folder
2. Klick auf `Import` und such die Datei aus.
@show content > Import
3. Zieh ein Modell in den `Viewport`, um es aufzustellen.
- 3D-Modelle: `.glb` und `.gltf`. Programme wie Blender können das speichern.
- Bilder: `.png`, `.jpg` und `.ktx2`.
- Klänge: `.wav`, `.ogg`, `.mp3` und `.flac`.

> Benutz nur Dateien, die du auch benutzen darfst. Bei Sachen aus dem Internet steht das in der Lizenz.

## Umbenennen und verschieben

Klick eine Datei mit rechts an. Benennst du sie dort um oder verschiebst sie, passt Ungine alles an, was sie benutzt. Im Datei-Programm deines Computers passiert das nicht.

## Einmal bauen, oft benutzen

Ein **Prefab** ist eine Vorlage. Du baust eine Laterne, machst daraus ein Prefab und stellst sie hundertmal auf. Änderst du die Vorlage, ändern sich alle.

1. Klick das fertige Ding in `Hierarchy` mit rechts an und nimm `Create prefab...`.
2. Zieh die neue Datei aus `Content` in den `Viewport`, so oft du willst.

Hier entsteht eine Laterne als Vorlage und wird noch zweimal aufgestellt:
@do entity_create {"name":"Book lantern","position":[-2,0,0],"children":[{"kind":"cube","name":"Post","position":[0,0.9,0],"scale":[0.12,1.8,0.12]},{"kind":"sphere","name":"Lamp","position":[0,1.95,0],"scale":[0.35,0.35,0.35],"components":{"light":{"type":"point","color":[1,0.75,0.4],"intensity":8,"castShadows":false}}}]}
@do prefab_create {"entity":"$new","file":"Content/Prefabs/BookLantern.uprefab","overwrite":true}
@do prefab_place {"file":"Content/Prefabs/BookLantern.uprefab","position":[0,0,0]}
@do prefab_place {"file":"Content/Prefabs/BookLantern.uprefab","position":[2,0,0]}
@do camera {"lookAt":[0,1,0],"position":[2.5,2.5,6]}

![Drei Laternen aus einer Vorlage](content.png)

> Soll eine Laterne fast gleich sein, nur größer oder rot? Klick das Prefab in `Content` mit rechts an und nimm `Create variant`. Die **Variante** ändert nur, was du änderst, und macht alles andere mit.

@see terrain
