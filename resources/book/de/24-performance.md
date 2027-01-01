# Schönes Bild, flüssiges Spiel

Ein Spiel soll gut aussehen und flüssig laufen. **FPS** sagt, wie viele Bilder dein Computer in jeder Sekunde schafft. 60 ist gut, unter 30 ruckelt es. Die Zahl steht unten rechts im Editor.

## Der Editor ist langsam?

In `Renderer` unter `Performance (this editor)` stellst du die Qualität ein. Das ändert nur, wie der Editor zeichnet. Deine Szene bleibt, wie sie ist.
@show renderer > Performance (this editor)

Noch schneller geht es mit dem Blitz oben im `Viewport`. Er schaltet ein einfaches, gröberes Bild ein und wieder aus.
@show viewport > fast

## Was kostet am meisten?

Das Fenster `Load` zeigt, womit dein Computer beschäftigt ist: blau der Prozessor, orange die Grafikkarte. Je höher die Linie, desto länger dauert ein Bild. Bleibt sie unter der gestrichelten Linie, schaffst du 60 Bilder in der Sekunde.
@show menu > View > Load
- Ruckelt es, steht das Bild danach unter `Stutters`. Klick es an, und du siehst, was so lange gedauert hat.
- `Pause` hält die Anzeige an. `Save as table` speichert alle Werte für ein Tabellenprogramm.
- `Own window` stellt das Fenster neben Ungine, zum Beispiel auf einen zweiten Bildschirm.
- Im fertigen Spiel zeigt die Taste F3 eine kleine Anzeige. In den Projekteinstellungen schaltest du sie ab.

Das hilft meistens:
- Viele Lampen mit Schatten kosten viel. Schalte den Schatten bei kleinen Lampen aus.
- Sehr feine Modelle kosten viel, wenn sie überall stehen.
- Blueprints, die in jedem Bild etwas suchen, bremsen. Besser ist ein Ereignis, das nur manchmal kommt.

## Schöner machen

- `Ambient occlusion` macht Ecken etwas dunkler. Dadurch wirken Dinge schwerer.
@show renderer > Ambient occlusion
- `Reflections (SSR)` spiegelt die Umgebung auf glatten Böden.
@show renderer > Reflections (SSR)
- `Anti-aliasing (TAA)` macht Kanten glatt.
@show renderer > Anti-aliasing (TAA)
- Ein `Decal` klebt ein Bild auf eine Wand, zum Beispiel Schmutz, Risse oder ein Plakat.
@show hierarchy > Add >> Decal

## Ganz genau nachsehen

**Timesaver** ist ein Programm, das zeigt, was dein Spiel in jeder Tausendstelsekunde tut. Ist es offen, verbindet sich Ungine von selbst damit. Stürzt der Editor einmal ab, siehst du dort unter „Recordings“, was er zuletzt getan hat.
@show menu > Edit > Timesaver monitoring

@see finish
