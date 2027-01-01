# Gegner, die dich suchen

Ungine hat einen fertigen Wächter. Er geht seine Runde, sieht und hört dich, jagt dich und sucht weiter, wenn du dich versteckst.

1. Bau einen Boden und stell eine Figur auf.

@see figure
2. Klick in `Hierarchy` auf `Add` und dann auf `Guard (AI)`.
@show hierarchy > Add >> Guard (AI)
3. Verschieb die Punkte unter `Patrol Route` dorthin, wo er laufen soll.
4. Drück {key:play|Ctrl+P} und lass dich nicht erwischen.
@show toolbar > play

Hier ist alles zusammen: Boden, Mauer, Figur und Wächter.
@do asset_write {"file":"Content/AI/BookGuard.ubt","force":true,"content":{"root":{"children":[{"children":[{"id":3,"type":"seesTarget"},{"id":4,"type":"chase"},{"id":5,"type":"attack"}],"id":2,"note":"Fight","type":"sequence"},{"children":[{"id":7,"type":"remembersTarget"},{"children":[{"id":9,"settings":{"speed":3.5},"type":"moveTo"}],"id":8,"type":"succeed"},{"id":10,"type":"lookAround"},{"id":11,"type":"forget"}],"id":6,"note":"Search","type":"sequence"},{"children":[{"id":13,"type":"heardNoise"},{"id":14,"settings":{"place":"noise"},"type":"face"},{"id":15,"settings":{"seconds":0.6000000238418579},"type":"wait"},{"children":[{"id":17,"settings":{"place":"noise","speed":2.5},"type":"moveTo"}],"id":16,"type":"succeed"},{"id":18,"settings":{"seconds":3.0},"type":"lookAround"},{"id":19,"type":"forget"}],"id":12,"note":"Check a noise","type":"sequence"},{"children":[{"id":21,"type":"suspicious"},{"id":22,"type":"face"},{"id":23,"settings":{"seconds":1.0},"type":"wait"}],"id":20,"note":"Look closer","type":"sequence"},{"id":24,"settings":{"speed":1.7999999523162842},"type":"patrol"}],"id":1,"note":"Start","type":"selector"},"version":1}}
@do entity_create {"kind":"plane","name":"Guard floor","position":[0,0.02,0],"scale":[24,1,24]}
@do entity_create {"kind":"cube","name":"Hiding wall","position":[0,1,1],"scale":[4,2,0.4]}
@do entity_create {"name":"Walking area","position":[0,1,0],"components":{"navMeshBounds":{"halfExtents":[12,4,12]}}}
@do entity_create {"kind":"player","name":"Sneaker","position":[0,0.1,6]}
@do entity_create {"name":"Book route","position":[0,0,-4],"children":[{"name":"Point 1","position":[-5,0,-3]},{"name":"Point 2","position":[5,0,-3]},{"name":"Point 3","position":[5,0,3]},{"name":"Point 4","position":[-5,0,3]}]}
@do entity_create {"kind":"guard","name":"Book guard","position":[-5,0.1,-7],"components":{"aiController":{"behavior":"Content/AI/BookGuard.ubt","patrolRoute":"$new"}}}
@do camera {"lookAt":[0,0.5,-1],"position":[8,8,12]}

![Ein Wächter, eine Mauer und eine Figur](enemies.png)

## Kämpfen

Du und der Wächter habt beide 100 Leben. Sein Schlag nimmt dir 10, deiner nimmt ihm 25: Geh nah heran und drück die linke Maustaste oder F. Nach vier Treffern fällt er um und verschwindet. Verlierst du, fängst du nach drei Sekunden wieder an.

Im `Inspector` unter `Health` stellst du ein, wie viel etwas aushält, ob es wieder aufsteht und ob es umfällt. Auch andere Dinge können Leben haben, zum Beispiel eine Kiste, die kaputtgeht:
@show inspector > Add component >> Health
@do entity_create {"kind":"cube","name":"Weak crate","position":[2,0.5,6],"components":{"health":{"max":50,"removeAfter":0.1}}}

In einem Blueprint sagen dir `On Damage` und `On Death`, wann es passiert, zum Beispiel um Punkte zu geben. `Heal` gibt Leben zurück.

## Woher weiß er, wo er laufen kann?

Ungine zeichnet eine unsichtbare Karte aller Wege. Sie gilt in dem Kasten `Nav Mesh Bounds`. Für den Wächter legt der Editor ihn von selbst an. Im Fenster `Navigation` machst du die Karte sichtbar.
@show navigation > Show navmesh

## Wie gut er sieht und hört

Im `Inspector` unter `AI Controller` stellst du ein, wie weit er sieht und wie gut er hört. Im Dunkeln und geduckt sieht er dich schlechter. Rennen ist laut.

## Was er tut

Klick die Datei des Wächters in `Content/AI` doppelt an. Dort steht sein Verhalten als Liste oder als Kästen. Beim Spielen siehst du, welcher Kasten gerade dran ist.

@see animation
