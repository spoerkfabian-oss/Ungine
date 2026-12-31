# Mehrere Level und große Welten

## Von Level zu Level

1. Mach in `Content` eine neue Szene für das zweite Level.
@show content > Add >> Scene
2. Stell im ersten Level ein Ziel auf, zum Beispiel eine Tür mit `Trigger`, wie im Kapitel über das Einsammeln.

@see collect
3. Nimm in seinem Blueprint nach `On Collision Begin` den Node `Open Level` und trag die neue Szene ein.

Während die neue Szene lädt, zeigt dein Spiel einen Ladebildschirm. In den Projekteinstellungen kannst du einen eigenen auswählen.
@show menu > File > Project settings...

## Eine große Welt ohne Pause

Ist deine Welt zu groß, teil sie in mehrere Szenen. Ein `Streaming Volume` ist ein unsichtbarer Kasten: Kommt der Spieler hinein, lädt Ungine den Teil. Geht er weg, verschwindet er wieder. Welche Szene das ist, wählst du im `Inspector` mit `Browse...` aus.
@show hierarchy > Add >> Streaming Volume

Im Fenster `Levels` siehst du alle Teile und kannst sie zum Anschauen laden.
@show levels > Load level...

@see flat
