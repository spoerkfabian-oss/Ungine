# Figuren finden ihren Weg

Dorfbewohner, Tiere, Helfer: Viele Figuren sollen von selbst laufen und nicht gegen Wände rennen. Dafür zeichnet Ungine eine unsichtbare Karte aller Wege.

## Eine Figur schicken

1. Zieh mit `Nav Mesh Bounds` einen Kasten um alles, wo gelaufen werden darf.
@show hierarchy > Add >> Nav Mesh Bounds
2. Mach die Karte im Fenster `Navigation` sichtbar. Der bunte Boden ist begehbar.
@show navigation > Show navmesh
3. Gib der Figur unter `Add component` einen `Nav Agent`. Dort steht, wie schnell sie läuft.
@show inspector > Add component >> Nav Agent
4. In ihrem Blueprint schickt der Node `AI Move To` sie an eine Stelle. Bei `Success` ist sie da, bei `Failed` gibt es keinen Weg.

Diese Figur läuft zwischen zwei Punkten hin und her, um die Mauer herum. Drück danach auf Abspielen:
@do asset_write {"file":"Content/Scripts/BookWalk.ugraph","force":true,"content":{"version":2,"nextId":7,"comments":[],"nodes":[{"id":1,"type":"Event.BeginPlay","position":[0,0]},{"id":2,"type":"Variable.Get","position":[0,140],"param":"First"},{"id":3,"type":"Variable.Get","position":[320,180],"param":"Second"},{"id":4,"type":"AI.MoveTo","position":[260,0]},{"id":5,"type":"AI.MoveTo","position":[600,0]},{"id":6,"type":"Flow.Delay","position":[900,0]}],"links":[{"from":[1,"Out"],"to":[4,"In"]},{"from":[2,"Value"],"to":[4,"Location"]},{"from":[4,"Success"],"to":[5,"In"]},{"from":[3,"Value"],"to":[5,"Location"]},{"from":[5,"Success"],"to":[6,"In"]},{"from":[6,"Completed"],"to":[4,"In"]}],"variables":[{"name":"First","type":"vec3","value":[4,0,0],"exposed":true},{"name":"Second","type":"vec3","value":[-4,0,0],"exposed":true}]}}
@do entity_create {"kind":"plane","name":"Walk floor","position":[0,0.02,0],"scale":[14,1,14]}
@do entity_create {"kind":"cube","name":"Walk wall","position":[0,0.75,-0.8],"scale":[0.5,1.5,5],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.5,0.5,0.55,1]}}}}}
@do entity_create {"name":"Walk area","position":[0,1,0],"components":{"navMeshBounds":{"halfExtents":[7,2,7]}}}
@do entity_create {"name":"Walker","position":[-4,0.05,0],"components":{"navAgent":{"maxSpeed":2.5},"script":{"graph":"Content/Scripts/BookWalk.ugraph"}},"children":[{"name":"Body","position":[0,0.9,0],"components":{"mesh":{"model":{"primitive":{"shape":"capsule","baseColor":[0.1,0.45,0.8,1]}}}}},{"name":"Nose","position":[0,1.3,0.45],"scale":[0.18,0.18,0.35],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[1,0.75,0.1,1]}}}}}]}
@do camera {"lookAt":[0,0.5,0.5],"position":[3,7,9]}
@show toolbar > play

![Eine Figur und eine Mauer auf einem Platz](paths.png)

> Verschieb die Mauer und spiel noch einmal. Die Karte ändert sich von selbst mit.

## Hindernisse, die sich bewegen

Ein fester Würfel ist schon ein Hindernis. Für ein Tor, das auf- und zugeht, nimm `Nav Obstacle`: Im Blueprint schaltest du es aus, dann ist der Weg frei.
@show hierarchy > Add >> Nav Obstacle

## Springen und klettern

Von einer Mauer herunter oder über einen Graben führt kein Boden. Ein `Nav Link` verbindet zwei Stellen. Den Anfang und das Ende stellst du im `Inspector` ein.
@show hierarchy > Add >> Nav Link

## Lieber außen herum

Durch Matsch geht niemand gern. Ein `Nav Area` macht eine Stelle teuer oder sperrt sie ganz. Was eine Stelle kostet, steht in den Projekteinstellungen.
@show hierarchy > Add >> Nav Area

@see animation
