# Ungine
[English](README.md) · Deutsch

Eine Spiele-Engine mit Editor: Du baust Welten, Spiele in 3D und in 2D und fertige Programme zum Weitergeben. Sie ist für
alle, die Spiele machen wollen, auch ohne zu programmieren, und läuft unter Windows 10/11 und Linux.

![Der Editor: ein Fuchs am Lagerfeuer im Abendlicht, dahinter Bäume und Berge, links die Objekte der Szene, rechts die Einstellungen des gewählten Zelts](docs/images/editor.png)

## Download
Am einfachsten geht es mit dem [Creative Hub](https://github.com/spoerkfabian-oss/Creative-Hub): Er installiert und
aktualisiert alle Apps der Suite. Oder nimm die neueste Datei von der
[Release-Seite](https://github.com/spoerkfabian-oss/Ungine/releases/latest):

| System | Datei |
|---|---|
| Windows 10/11 | `Ungine-…-windows-x64.exe` (Setup), oder `Ungine-…-windows-x64.zip` zum Entpacken an einem beliebigen Ort |
| Ubuntu 24.04 oder neuer, Zorin OS 18, Mint 22, Debian 13 | `Ungine-…-linux-amd64.deb` |
| Fedora und andere Linux-Systeme | `Ungine-…-linux-x64.tar.gz`: entpacken und `bin/UngineEditor` starten |

Ungine braucht eine Grafikkarte mit aktuellem Treiber (Vulkan 1.3). Nach Updates sucht es selbst; Projekte und
Einstellungen bleiben erhalten.

> Die Windows-Dateien sind nicht signiert, deshalb warnt Windows vielleicht: „Weitere Informationen“, dann „Trotzdem
> ausführen“. Mach das nur mit Dateien von der Release-Seite dieses Repositorys. GitHub Actions baut sie aus dem
> Quellcode hier; wenn du sichergehen willst, vergleiche die SHA-256 auf der Release-Seite.

## Highlights
- **Landschaften, die sich selbst bauen.** Wähle Hügel, Berge, eine Insel, Tafelberge oder Dünen. Wasser formt sie, Gras und Schnee liegen da, wo sie hingehören, und du machst mit dem Pinsel weiter.

  ![Eine Berglandschaft aus dem Generator, rechts die Liste ihrer Schritte](docs/images/landscape.png)
- **Regeln ohne Programmieren.** In Blueprints verbindest du Kästchen: Wenn der Spieler die Münze berührt, erklingt ein
  Ton und die Münze verschwindet.

  ![Ein Blueprint: fünf verbundene Kästchen, mit denen man eine Münze einsammeln kann](docs/images/blueprint.png)
- **Auch 2D und 2.5D.** Male Level aus Kacheln, bewege Bilder und beginne mit einem fertigen Hüpfspiel.

  ![Ein 2D-Hüpfspiel im Editor: eine Figur, Münzen und Plattformen vor blauen Hügeln](docs/images/2d.png)
- **Licht und Materialien wie in großen Spielen.** Weiche Schatten, Spiegelungen, Nebel mit Lichtstrahlen und
  Oberflächen, die du aus Kästchen zusammensetzt.

  ![Das Materialfenster: links verbundene Kästchen, rechts als Vorschau eine leuchtende blaue Kugel](docs/images/material.png)
- **Ein Buch, das hilft.** Das Lernbuch im Editor zeigt dir, wo du klicken musst, und macht auf Wunsch jeden Schritt für
  dich, auf Deutsch und Englisch.

  ![Das Lernbuch im Editor mit den Knöpfen „Show me“ und „Do it for me“](docs/images/book.png)

Physik, 3D-Klang, Animation, Partikel, Gegner, die sehen und hören, Menüs, Spielstände und große Welten sind auch dabei.

## Benutzen
Die Oberfläche ist auf Englisch, das Lernbuch gibt es auch auf Deutsch.

1. Starte Ungine und lege ein Projekt an, zum Beispiel aus der Vorlage „Basic Scene“.
2. Klicke oben rechts auf den Hut: Das Lernbuch beginnt mit einer Tour durch den Editor.
3. Setze mit „Add“ etwas in die Welt und drücke „Play“, um dein Spiel auszuprobieren.
4. „Build > Package project...“ macht daraus einen Ordner, der ohne Ungine läuft.

Alle Funktionen stehen in der [Anleitung](docs/GUIDE.md) (auf Englisch).

## Aus dem Quellcode bauen
Du brauchst CMake 3.25 oder neuer, Visual Studio 2022 (unter Linux GCC 13 oder Clang) und das Vulkan SDK. Alle
Bibliotheken lädt CMake herunter.

```bash
cmake -B build -G "Visual Studio 17 2022"
cmake --build build --config Release
```

Das Startprojekt in Visual Studio ist `UngineEditor`. Die Dokumente für Entwickler sind auf Englisch:

- [docs/build-and-test.md](docs/build-and-test.md): Linux, Optionen, Pakete, Tests und Releases
- [docs/](docs/README.md): wie jeder Teil funktioniert
- [ROADMAP.md](ROADMAP.md) und [MEMORY.md](MEMORY.md): Plan, Entscheidungen und Erfahrungen
- [CLAUDE.md](CLAUDE.md): Regeln für die Arbeit an diesem Repository

## Timesaver
In Ungine ist [Timesaver](https://github.com/spoerkfabian-oss/Timesaver) eingebaut: Es zeigt, was jeder Teil eines Bildes
kostet und warum ein Spiel ruckelt. Wie man es einschaltet, steht in der
[Anleitung](docs/GUIDE.md#monitoring-with-timesaver). Für einen schnellen Blick zeigt „View > Load“ Prozessor und
Grafikkarte direkt im Editor.

## Die Suite
| App | Was sie ist | Systeme |
|---|---|---|
| [Creative Hub](https://github.com/spoerkfabian-oss/Creative-Hub) | Installiert, aktualisiert und startet die Suite | Windows, Linux |
| [Ungine](https://github.com/spoerkfabian-oss/Ungine) | Spiele-Engine mit Editor | Windows, Linux |
| [Musiton](https://github.com/spoerkfabian-oss/Musiton) | Digitales Tonstudio (DAW) | Windows, Linux |
| [Soundify](https://github.com/spoerkfabian-oss/Soundify) | Wavetable-Synthesizer, App und Plugin | Windows, Linux |
| [Ambiton](https://github.com/spoerkfabian-oss/Ambiton) | Synthesizer für Geräusche und Soundeffekte | Windows, Linux |
| [Timesaver](https://github.com/spoerkfabian-oss/Timesaver) | Profiler für Code und Frames | Windows, Linux |
| [Knowlify](https://github.com/spoerkfabian-oss/Knowlify) | Notizen und Canvas | Windows, Linux |
| [SysMon](https://github.com/spoerkfabian-oss/SysMon) | Systemmonitor | Linux |
| [Vaultiton](https://github.com/spoerkfabian-oss/Vaultiton) | Archiv für Presets und Assets | Windows, Linux |

## Lizenz
Eine von beiden, wie du möchtest: [Apache License, Version 2.0](LICENSE-APACHE) oder [MIT-Lizenz](LICENSE-MIT).
Beiträge werden unter denselben zwei Lizenzen angenommen, ohne weitere Bedingungen.

Die Lizenzen der benutzten Bibliotheken werden in `licenses/` mitinstalliert. Der Editor enthält die Schriften Roboto und
Material Icons ([Apache License 2.0](resources/fonts/)). Die Beispielmodelle sind aus den Khronos glTF Sample Assets
([CC0 oder CC-BY 4.0](assets/models/LICENSE.md)), auch der Fuchs auf den Bildern: Modell von PixelMannen (CC0), Bewegung
von tomkranis (CC-BY 4.0), glTF-Umwandlung von @AsoboStudio und @scurest (CC-BY 4.0). Die Beispielklänge sind
[CC0](assets/sounds/LICENSE.md).
