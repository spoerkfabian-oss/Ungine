# Klänge und Musik

Klang macht mindestens die Hälfte der Stimmung aus. Ungine rechnet aus, von wo du etwas hörst und ob eine Wand dazwischen ist.

1. Hol eine Klangdatei mit `Import` in dein Projekt.
@show content > Import
2. Klick sie doppelt an, um sie zu hören.
3. Zieh sie in den `Viewport`. Dort steht jetzt eine Klangquelle, die du verschieben kannst wie alles andere.
@show hierarchy > Add >> Audio Source

## Einstellungen der Klangquelle

- `Loop` spielt den Klang immer wieder, gut für einen Bach oder Musik.
- `3D (spatial)` an: Der Klang kommt von seinem Ort. Aus: Man hört ihn überall gleich, so wie Musik.
- `Min distance` und `Max distance` sagen, wie weit man ihn hört.

## Hallen und Höhlen

Stell eine `Reverb Zone` in eine Höhle oder Kirche. Wer darin steht, hört den Hall.
@show hierarchy > Add >> Reverb Zone

## Lauter und leiser

In `Renderer` unter `Audio` ist das Mischpult. Dort stellst du Musik, Umgebung und Spielgeräusche getrennt ein.

> Ein Schritt klingt langweilig, wenn er immer gleich klingt. Eine `Sound cue` wählt jedes Mal zufällig einen von mehreren Klängen.
@show content > Add >> Sound cue

@see blueprints
