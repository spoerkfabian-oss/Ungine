# Spielstände und Einstellungen

Wer lange spielt, will später weitermachen. Dein Spiel merkt sich dafür Werte in einem **Spielstand**.

## Speichern und laden

1. Leg mit dem Node `Set Save Value` einen Wert ab, zum Beispiel unter dem Namen „Level“ die Zahl 3.
2. `Save Game to Slot` schreibt alles auf die Festplatte.
3. Beim nächsten Start holt `Load Game from Slot` alles zurück, und `Get Save Value` liest den Wert.
@show blueprint

Ein **Slot** ist ein Platz. Mit den Namen „Save1“ und „Save2“ hat dein Spiel zwei getrennte Spielstände.

> Speichere an ruhigen Stellen, zum Beispiel wenn ein Level geschafft ist. Mitten im Kampf ärgert man sich sonst über den eigenen Spielstand.

## Das Pausenmenü ist schon da

Im fertigen Spiel öffnet Escape ein Menü. Dort stellt der Spieler Bild, Lautstärke und seine eigenen Tasten ein, auch für das Gamepad. Du musst dafür nichts bauen.

## Eigene Tasten für dein Spiel

In den Projekteinstellungen unter `Input` legst du Aktionen an, zum Beispiel „Türe öffnen“ auf E und auf einen Gamepad-Knopf. In deinem Blueprint gibt es dann einen Node für diese Aktion.
@show project-settings > Input

@see levels
