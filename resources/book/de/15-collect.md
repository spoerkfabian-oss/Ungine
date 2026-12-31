# Etwas zum Einsammeln

Fast jedes Spiel hat etwas zum Einsammeln: Münzen, Schlüssel, Herzen. Daran lernst du, wie dein Spiel merkt, dass sich zwei Dinge berühren.

1. Stell eine Kugel auf, etwa auf Brusthöhe.
@show hierarchy > Add >> Sphere
2. Schalte im `Inspector` unter `Collider` den Haken `Trigger` ein. Jetzt kann man hindurchgehen, aber das Spiel merkt die Berührung.
3. Mach einen neuen Blueprint und such den Node `On Collision Begin`. Er läuft, wenn etwas hereinkommt.
@show content > Add >> Blueprint
4. Häng `Print String` daran, mit dem Text „Got it!“, und danach `Destroy Entity`.
5. Zieh den Blueprint auf die Kugel, stell eine Figur dazu und spiel.

Fertig gebaut sieht das so aus. Lauf nach dem Abspielen in die goldenen Kugeln:
@do asset_write {"file":"Content/Scripts/BookCoin.ugraph","force":true,"content":{"version":2,"nextId":4,"comments":[],"variables":[],"nodes":[{"id":1,"type":"Event.CollisionBegin","position":[0,0]},{"id":2,"type":"Debug.Print","position":[280,0],"defaults":{"Text":{"type":"string","value":"Got it!"},"Duration":{"type":"float","value":2.0}}},{"id":3,"type":"Entity.Destroy","position":[560,0]}],"links":[{"from":[1,"Out"],"to":[2,"In"]},{"from":[2,"Then"],"to":[3,"In"]}]}}
@do entity_create {"kind":"plane","name":"Coin floor","position":[0,0.02,0],"scale":[20,1,20]}
@do entity_create {"name":"Book coins","children":[{"kind":"sphere","name":"Coin 1","position":[-1.5,1,-1],"scale":[0.5,0.5,0.5],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[1,0.7,0.15,1],"metallic":1,"roughness":0.3}}},"collider":{"trigger":true},"script":{"graph":"Content/Scripts/BookCoin.ugraph"}}},{"kind":"sphere","name":"Coin 2","position":[0.0,1,-2],"scale":[0.5,0.5,0.5],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[1,0.7,0.15,1],"metallic":1,"roughness":0.3}}},"collider":{"trigger":true},"script":{"graph":"Content/Scripts/BookCoin.ugraph"}}},{"kind":"sphere","name":"Coin 3","position":[1.5,1,-3],"scale":[0.5,0.5,0.5],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[1,0.7,0.15,1],"metallic":1,"roughness":0.3}}},"collider":{"trigger":true},"script":{"graph":"Content/Scripts/BookCoin.ugraph"}}}]}
@do entity_create {"kind":"player","name":"Collector","position":[0,0.1,3]}
@do camera {"lookAt":[0,1,0],"position":[3.5,3,7]}

![Drei goldene Kugeln und eine Figur](collect.png)

## Sich etwas merken

Eine **Variable** ist ein Zettel, auf dem sich dein Blueprint etwas merkt: eine Zahl, einen Text, ja oder nein. Im `Blueprint`-Fenster links klickst du auf `+ Variable`. Mit `Get` liest du sie, mit `Set` schreibst du hinein.

Der Haken neben der Variablen macht sie im `Inspector` sichtbar. Dann kann jedes Ding seinen eigenen Wert haben, zum Beispiel jede Tür ihren Schlüssel.

## Entscheiden

Der Node `Branch` fragt: ja oder nein? So öffnet sich eine Tür nur, wenn der Schlüssel da ist.

@see enemies
