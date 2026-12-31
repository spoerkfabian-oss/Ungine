# Feuer, Rauch und Funken

Feuer, Regen, Staub und Zauber bestehen aus vielen kleinen Bildchen, den **Particles**. Du legst fest, wie sie entstehen, fliegen und verschwinden.

1. Klick in `Content` auf `Add` und dann auf `Particle effect`. Das Fenster dafür geht auf.
@show content > Add >> Particle effect
2. Ändere die Werte. Die Vorschau zeigt es sofort.
3. Speichere und zieh die Datei aus `Content` in den `Viewport`.

Hier ist ein fertiges Feuer:
@do asset_write {"file":"Content/Effects/BookFire.uparticle","force":true,"content":{"version":1,"warmup":2.0,"emitters":[{"name":"Flames","maxParticles":400,"modules":[{"type":"SpawnRate","rate":60},{"type":"Shape","shape":"sphere","radius":0.25},{"type":"Velocity","direction":[0,1,0],"speed":[0.8,1.6],"spread":12},{"type":"Lifetime","seconds":[0.6,1.2]},{"type":"Size","size":[0.25,0.5]},{"type":"Color","colorA":[1,0.45,0.1,1],"colorB":[1,0.25,0.05,1],"intensity":3},{"type":"ColorOverLife","gradient":[[0,1,1,1,0],[0.2,1,1,1,1],[1,1,0.3,0.1,0]]}],"render":{"type":"sprite","blend":"additive"}},{"name":"Sparks","maxParticles":200,"modules":[{"type":"SpawnRate","rate":14},{"type":"Shape","shape":"sphere","radius":0.2},{"type":"Velocity","direction":[0,1,0],"speed":[2,3.5],"spread":25},{"type":"Lifetime","seconds":[0.8,1.6]},{"type":"Size","size":[0.03,0.06]},{"type":"Color","colorA":[1,0.7,0.2,1],"colorB":[1,0.5,0.1,1],"intensity":6},{"type":"Gravity","acceleration":[0,-1.5,0]}],"render":{"type":"sprite","blend":"additive"}}]}}
@do entity_create {"name":"Book fire","position":[0,0.3,0],"components":{"particleSystem":{"effect":"Content/Effects/BookFire.uparticle"},"light":{"type":"point","color":[1,0.45,0.15],"intensity":12}}}
@do camera {"lookAt":[0,0.8,0],"position":[2,1.4,3.2]}

![Ein Feuer mit Funken](particles.png)

## Die wichtigsten Bausteine

- `Spawn Rate`: wie viele Teilchen in jeder Sekunde entstehen.
- `Shape Location`: wo sie entstehen, zum Beispiel in einer Kugel.
- `Initial Velocity` und `Gravity`: wohin sie fliegen und wie sie fallen.
- `Lifetime`: wie lange jedes Teilchen lebt.
- `Color over Life`: wie sich die Farbe ändert, zum Beispiel von Gelb zu Rot.

Ein Blueprint kann einen Effekt auch genau dann zeigen, wenn etwas passiert. Der Node heißt `Spawn Emitter at Location`.

@see sound
