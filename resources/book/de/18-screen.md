# Texte, Knöpfe und Menüs

Punkte, Lebensbalken und Menüs liegen flach auf dem Bildschirm. Dafür brauchst du eine Leinwand, den **UI Canvas**, und darauf einzelne Teile, die **UI Widgets**.

1. Mach ein leeres Ding.
@show hierarchy > Add >> Entity
2. Gib ihm im `Inspector` die Component `UI Canvas`.
@show inspector > Add component >> UI Canvas
3. Klick es in `Hierarchy` mit rechts an, nimm `Create child` und gib dem neuen Ding ein `UI Widget`, zum Beispiel `Text`.
@show inspector > Add component >> UI Widget >> Text
4. Schreib im `Inspector` deinen Text und stell Größe und Platz ein.

Hier ist eine kleine Anzeige mit Punkten und Lebensbalken. Du siehst sie beim Spielen und wenn du oben im `Viewport` auf `Game` klickst:
@do entity_create {"name":"Book display","components":{"uiCanvas":{}},"children":[{"name":"Points: 120","components":{"uiWidget":{"type":"text","text":"Points: 120","offsetMin":[40,30],"offsetMax":[500,90],"fontSize":44}}},{"name":"progressBar","components":{"uiWidget":{"type":"progressBar","text":"","offsetMin":[40,110],"offsetMax":[440,140],"value":0.7,"maximum":1.0,"color":[0.9,0.2,0.2,1]}}}]}
@show viewport > Game

![Punkte und ein Lebensbalken im Spiel](screen.png)

## Knöpfe, die etwas tun

Nimm ein `UI Widget` der Art `Button`. In seinem Blueprint läuft der Node `On UI Clicked`, wenn man darauf klickt. Häng daran, was passieren soll, zum Beispiel `Open Level`.

## Passt auf jeden Bildschirm

Jedes Teil hält sich an einer Ecke oder Kante fest, dem **Anchor**. Ein Teil, das rechts oben festhält, bleibt auf jedem Bildschirm rechts oben.

@see saving
