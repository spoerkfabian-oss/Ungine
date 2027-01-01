# Eine Figur zum Spielen

Jetzt gehst du selbst in deine Welt. Dafür gibt es eine fertige Figur, die laufen, rennen, springen und sich ducken kann.

1. Klick in `Hierarchy` auf `Add` und dann auf `Player Character`. Achte darauf, dass ein Boden da ist.
@show hierarchy > Add >> Player Character
@do entity_create {"kind":"plane","name":"Book ground","position":[0,0.02,0],"scale":[20,1,20]}
@do entity_create {"kind":"player","name":"Book player","position":[0,0.1,3]}
@do camera {"lookAt":[0,1,3],"position":[4,3,9]}
2. Klick auf den grünen Pfeil oder drück {key:play|Ctrl+P}.
@show toolbar > play
@do play
3. Lauf mit W A S D, schau mit der Maus, spring mit der Leertaste. Umschalt rennt, C duckt sich.
4. Drück Escape, damit die Maus wieder frei ist, und stopp mit {key:play|Ctrl+P}. Deine Szene ist dann wieder genau wie vorher.
@show toolbar > stop
@do stop

> Was sich beim Spielen ändert, wird nicht gespeichert. Stopp also erst, bevor du weiterbaust.

## Genau hier anfangen

Willst du eine Stelle weit hinten ausprobieren? Flieg mit der Kamera dorthin und drück {key:play-here|Ctrl+Shift+P} oder klick auf das Fadenkreuz neben dem grünen Pfeil. Die Figur startet dann unter der Kamera und schaut in dieselbe Richtung. Nach dem Stoppen steht sie wieder an ihrem alten Platz.
@show toolbar > play-here

## Von wo sieht man die Figur?

Wähl die Figur aus. Im `Inspector` unter `Player Controller` entscheidest du, ob der Spieler durch ihre Augen schaut oder ob die Kamera hinter ihr ist. Auch die Ansichten für 2D-Spiele sind dort, und wie schnell sie läuft.

## Leben und Zuschlagen

Die Figur hat 100 Leben; der Balken unten links zeigt sie an. Mit der linken Maustaste oder F schlägt sie nach dem, was direkt vor ihr ist. Sind die Leben aufgebraucht, fängt sie nach drei Sekunden dort wieder an, wo sie am Anfang stand. Das alles stellst du im `Inspector` unter `Health` und `Player Controller` ein. Bei `Attack takes` 0 schlägt die Figur nicht.

@see enemies

## Andere Tasten für dein Spiel

Welche Tasten die Figur steuern, stellst du in den Projekteinstellungen ein. Klapp dort `Input` auf und klick auf `+ Figure keys`. Dort gibst du auch Knöpfe vom Gamepad an.
@show menu > File > Project settings...

@see light
