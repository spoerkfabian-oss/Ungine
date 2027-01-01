# Speichern und weitergeben
@part Dein fertiges Spiel

Am Ende soll dein Spiel auch bei anderen laufen, ohne Ungine.

## Was habe ich geändert?

Steht oben rechts ein Stern hinter dem Namen der Szene, ist noch nicht alles gespeichert. Klick auf den Namen: Das Fenster `Changes` zeigt, was neu, weg oder anders ist. Ein Klick auf ein Ding wählt es aus.
@show menu > View > Changes since saving

## Schnell testen

`Build & Run` speichert alles und startet dein Spiel in einem eigenen Fenster, so wie es später aussieht. Die Taste dafür ist {key:build-and-run|Ctrl+B}.
@show menu > Build > Build & Run

## Welche Szene kommt zuerst?

In den Projekteinstellungen steht, mit welcher Szene das Spiel beginnt. Du kannst eine Szene auch in `Content` mit rechts anklicken und `Set as start scene` nehmen.
@show menu > File > Project settings...

> Der Spieler braucht etwas, durch das er schaut: eine Figur mit `Player Controller` oder ein Ding mit der Component `Camera`.

## Das Spiel verpacken

1. Klick auf `Package project...` und such einen Ordner aus.
@show menu > Build > Package project...
2. Warte, bis der Bericht erscheint. Er sagt dir, ob etwas fehlt.
3. Gib den ganzen Ordner weiter, am besten als ZIP-Datei. Dein Spiel startet mit der Datei, die so heißt wie dein Projekt.

## Später etwas ändern

Mit `Package patch...` machst du eine kleine Datei, in der nur die Änderungen stecken. Leute, die dein Spiel schon haben, legen sie einfach dazu.
@show menu > Build > Package patch...

## Mehr zum Dazulegen

Ein **DLC** ist ein Stück Spiel, das man später dazulegt, zum Beispiel neue Level.

1. Leg in `Content` den Ordner `DLC` an und darin einen Ordner mit dem Namen deiner Erweiterung.
2. Alles, was dort liegt, bleibt aus dem normalen Spiel heraus. `Package DLC` macht daraus eine eigene Datei.
@show menu > Build > Package DLC
3. In einem Blueprint fragst du mit `Is DLC Installed`, ob sie da ist.

@see comfort
