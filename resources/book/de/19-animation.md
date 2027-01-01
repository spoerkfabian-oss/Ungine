# Figuren bewegen

Eine **Animation** ist eine fertige Bewegung: stehen, gehen, winken. Sie steckt meist schon im 3D-Modell.

## Eine Bewegung abspielen

1. Hol ein Modell mit Animationen in dein Projekt und zieh es in den `Viewport`. Die erste Bewegung läuft von selbst.
@show content > Import
2. Im `Inspector` unter `Animator` wählst du eine andere Bewegung und wie schnell sie läuft.

## Von einer Bewegung zur anderen

Eine Spielfigur steht, geht und rennt, und der Wechsel soll weich sein. Dafür gibt es den **Animation graph**.

1. Klick in `Content` auf `Add` und dann auf `Animation graph`.
@show content > Add >> Animation graph
2. Jeder Kasten ist ein Zustand, zum Beispiel „Stehen“ mit seiner Bewegung.
3. Ein Pfeil zwischen zwei Kästen sagt, wann gewechselt wird, zum Beispiel „wenn `Speed` größer als 0,1 ist“.
4. Klick die Datei in `Content` mit rechts an und nimm `Assign to selection`, um sie dem Modell zu geben.

In deinem Blueprint sagt der Node `Set Anim Float`, wie schnell die Figur gerade ist. Den Rest macht der Graph.

> Im Beispielprojekt **Physics Playground** läuft ein Fuchs mit so einem Graphen herum. Schau ihn dir an.

## Umfallen wie eine Puppe

Mit `Ragdoll (from skeleton)` unter `Add component` fällt eine Figur, als hätte sie keine Muskeln mehr. Das passt, wenn ein Gegner besiegt ist.

@see screen
