# 2D- und 2.5D-Spiele
@part 2D und Bild

Nicht jedes Spiel braucht drei Richtungen. In 2D ist alles flach wie ein Bild. Bei 2.5D ist die Welt räumlich, aber die Figur läuft nur nach links und rechts.

> Am schnellsten geht es mit einer Vorlage. Wähl beim Start ein neues Projekt aus **2D Platformer**, **2D from Above** oder **2.5D from the Side**.

## Die Ansicht umstellen

Oben rechts im `Viewport` wechselst du auf die Ansicht von der Seite, von oben oder schräg von oben. Mit rechts ziehst du das Bild, mit dem Rad gehst du näher heran.
@show viewport > 3D >> 2D from the side

## Bilder aufstellen

Ein **Sprite** ist ein Bild in der Welt. Zieh ein Bild aus `Content` in den `Viewport`, oder nimm `Sprite (picture)`.
@show hierarchy > Add >> Sprite (picture)

Mehrere Bilder in einer Datei ergeben eine Bewegung. Dafür gibt es die Component `Sprite Animator`.

## Level malen

1. Nimm `Tile Map (2D level)`.
@show hierarchy > Add >> Tile Map (2D level)
2. Wähl im `Inspector` ein Bild mit Kacheln aus und sag, wie viele es in einer Reihe und übereinander sind.
3. Klick eine Kachel an und male damit im `Viewport`.
4. Kreuz an, welche Kacheln fest sind. Darauf kann die Figur stehen.

## Die Figur

Stell bei der Figur unter `Player Controller` ein, dass man sie von der Seite, von oben oder schräg sieht. Dann bleibt sie von selbst in der Ebene.

@see performance
