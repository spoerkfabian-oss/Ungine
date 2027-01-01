# Deine erste Szene

Eine **Szene** ist ein Ort in deinem Spiel, zum Beispiel ein Level oder ein Menü. Ein Projekt kann viele Szenen haben. Wir bauen jetzt eine ganz einfache.

1. Leg einen Boden an: Klick in `Hierarchy` auf `Add` und dann auf `Plane`.
@show hierarchy > Add >> Plane
@do entity_create {"kind":"plane","name":"Book floor","position":[0,0.02,0],"scale":[10,1,10]}
@do camera {"lookAt":[0,0.5,0],"position":[2.2,1.9,3.4]}
2. Stell einen Würfel darauf: wieder `Add`, dann `Cube`.
@show hierarchy > Add >> Cube
@do entity_create {"kind":"cube","name":"Book cube","position":[0,0.52,0]}
@do camera {"lookAt":[0,0.5,0],"position":[2.2,1.9,3.4]}
3. Klick den Würfel im `Viewport` an. Er bekommt bunte Pfeile, und `Inspector` zeigt seine Einstellungen.
4. Speichere mit {key:save|Ctrl+S}. Bei einer neuen Szene fragt der Editor nach einem Namen.
@show toolbar > save

![Ein Würfel auf einem Boden](first-scene.png)

> Steht oben rechts ein Stern hinter dem Namen der Szene, gibt es Änderungen, die noch nicht gespeichert sind.

## Neue Szene oder andere Szene

Im Menü `File` legst du eine neue Szene an oder öffnest eine andere. Du kannst eine Szene auch in `Content` doppelt anklicken.
@show menu > File > New scene
@show menu > File > Open scene...

@see camera
