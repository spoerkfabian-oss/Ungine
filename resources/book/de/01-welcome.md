# Willkommen
@part Erste Schritte

Mit Ungine baust du eigene Spiele: in 3D, in 2D oder dazwischen. Dieses Buch zeigt dir Schritt für Schritt, wie das geht. Du musst nicht programmieren können.

## So benutzt du das Buch

Links stehen die Kapitel. Fang oben an, oder spring zu dem, was du gerade brauchst. Oben kannst du nach einem Wort suchen und die Sprache wechseln.

Unter vielen Schritten gibt es zwei Knöpfe:

- **Zeig mir** öffnet das richtige Fenster und malt einen orangen Rahmen um die Stelle, die du anklicken sollst. Klickst du sie an, wandert der Rahmen zur nächsten.
- **Mach es vor** macht den Schritt für dich. Danach kannst du ihn mit **Rückgängig** wieder zurücknehmen.

Probier es gleich aus:
@show menu > Help > Learning book
@do entity_create {"kind":"sphere","name":"Book ball","position":[0,1,0]}
@do camera {"lookAt":[0,1,0],"position":[3,2.5,6]}

Der zweite Knopf hat eine Kugel in die Welt gelegt. Mit **Rückgängig** verschwindet sie wieder.

> Die Wörter im Editor sind im Moment Englisch. Im Buch stehen sie so, wie du sie auf dem Bildschirm siehst, zum Beispiel `Hierarchy`.

## Keine Angst vor Fehlern

Fast alles lässt sich mit {key:undo|Ctrl+Z} rückgängig machen. Außerdem legt Ungine von selbst Sicherungen an. Stürzt der Computer ab, bietet dir der Editor beim nächsten Start deine Arbeit wieder an.

@see editor
