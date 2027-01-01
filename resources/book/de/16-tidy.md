# Ordnung in deinen Blueprints

Mit jeder Regel wird ein Blueprint größer. Mit ein paar Handgriffen findest du dich trotzdem zurecht.

## Einmal bauen, oft benutzen

Brauchst du dieselben Nodes an zwei Stellen, mach eine **Funktion** daraus. Sie ist eine eigene kleine Fläche mit einem Namen. Änderst du sie, ändert sie sich überall.

1. Öffne einen Blueprint und klick links auf `+ Function`.
2. Bau auf der neuen Fläche, was passieren soll, und gib der Funktion einen Namen.
3. Geh zurück zum `Event Graph` und such mit der rechten Maustaste den Namen deiner Funktion.

Dieser Würfel hüpft, wenn das Spiel beginnt und wenn du die Leertaste drückst. Beide Male läuft dieselbe Funktion `Hop`:
@do asset_write {"file":"Content/Scripts/BookHop.ugraph","force":true,"content":{"version":2,"nextId":9,"comments":[],"functions":[{"name":"Hop","inputs":[],"outputs":[],"locals":[],"pure":false}],"nodes":[{"id":1,"type":"Function.Entry","position":[0,0],"function":"Hop","param":"Hop"},{"id":2,"type":"Physics.AddImpulse","position":[420,0],"function":"Hop"},{"id":3,"type":"Variable.Get","position":[0,160],"function":"Hop","param":"Strength"},{"id":4,"type":"Vector.Make","position":[210,120],"function":"Hop"},{"id":5,"type":"Event.BeginPlay","position":[0,0]},{"id":6,"type":"Event.KeyPressed","position":[0,160],"param":"Space"},{"id":7,"type":"Function.Call","position":[300,0],"param":"Hop"},{"id":8,"type":"Function.Call","position":[300,160],"param":"Hop"}],"links":[{"from":[1,"Then"],"to":[2,"In"]},{"from":[3,"Value"],"to":[4,"Y"]},{"from":[4,"Vector"],"to":[2,"Impulse"]},{"from":[5,"Out"],"to":[7,"In"]},{"from":[6,"Out"],"to":[8,"In"]}],"variables":[{"name":"Strength","type":"float","value":6.0,"exposed":true}]}}
@do entity_create {"kind":"plane","name":"Hop floor","position":[0,0.02,0],"scale":[8,1,8]}
@do entity_create {"kind":"cube","name":"Hopper","position":[0,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.2,0.65,0.3,1]}}},"rigidBody":{"type":"dynamic","mass":1},"script":{"graph":"Content/Scripts/BookHop.ugraph"}}}
@do camera {"lookAt":[0,1,0],"position":[2.5,2.2,5]}
@show toolbar > play

Sieh dir an, wie er aufgebaut ist. Links steht `Hop`, ein Klick öffnet sie:
@do asset_open {"file":"Content/Scripts/BookHop.ugraph"}

> Hast du die Nodes schon? Wähl sie aus, klick mit rechts auf einen davon und nimm `Collapse to function`.

## Übersichtlich bleiben

- {key:comment|C} legt einen Rahmen mit einer Überschrift um die ausgewählten Nodes.
- Mit der rechten Maustaste und `Align` stellst du mehrere Nodes in eine Reihe.
- `Find in Blueprints` durchsucht alle Blueprints deines Projekts. `Find references` zeigt, wo etwas benutzt wird.
@show menu > View > Find in Blueprints

## Fast gleiche Dinge

Ein Gegner und ein stärkerer Gegner haben fast dieselben Regeln. Klick den Blueprint in `Content` mit rechts an und nimm `Create child blueprint`. Das **Kind** kann alles, was sein Vorbild kann, und du änderst nur, was anders ist.

## Eigene Auswahl

Ein **Enum** ist eine Liste von Möglichkeiten mit Namen, zum Beispiel „leicht, mittel, schwer“. Ein **Struct** hält mehrere Werte zusammen, zum Beispiel Name, Preis und Gewicht eines Gegenstands.
@show content > Add >> Enum
@show content > Add >> Struct

@see enemies
