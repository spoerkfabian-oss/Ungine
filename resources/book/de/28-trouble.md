# Wenn etwas nicht klappt

## Ich sehe nichts

- Klick etwas in `Hierarchy` an und drück {key:focus|F}. Die Kamera springt dorthin.
- Ist alles schwarz? Dann fehlt Licht. Schau in `Renderer` unter `Lighting`, ob die Sonne über dem Boden steht.
@show renderer > Lighting
- Steht oben im `Viewport` etwas anderes als `3D`? Dann ist die flache Ansicht an.

## Meine Figur fällt durch den Boden

- Der Boden braucht einen `Collider`. Ein Boden aus `Add` und `Plane` hat ihn schon, ein eigenes Modell oft nicht.
- Gib dem Modell unter `Add component` einen `Static body (mesh)`.
@show viewport > Show >> Colliders

## Meine Änderungen sind weg

- Was du beim Spielen änderst, verschwindet beim Stoppen. Stopp zuerst.
- Ein Stern hinter dem Namen der Szene heißt: noch nicht gespeichert. {key:save|Ctrl+S} hilft.

## Der Blueprint tut nichts

- Hängt er an einem Ding? Im `Inspector` muss `Script (Blueprint)` stehen.
- Fängt er mit einem Ereignis an, und ist die weiße Linie durchgehend?
- Setz mit {key:breakpoint|F9} einen Haltepunkt auf einen Node. Das Spiel hält dort an, und du siehst alle Werte.

## Der Gegner bleibt stehen

- Er braucht einen Weg. Mach im Fenster `Navigation` die Karte der Wege sichtbar: Der Boden muss bunt sein.
@show navigation > Show navmesh

## Ein Fenster fehlt

- Im Menü `View` steht jedes Fenster.
@show menu > View > Inspector

@see welcome
