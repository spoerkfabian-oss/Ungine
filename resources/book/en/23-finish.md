# Saving and sharing your game
@part Your finished game

In the end your game should run on other computers too, without Ungine.

## A quick test

`Build & Run` saves everything and starts your game in its own window, just as it will look later. The key is {key:build-and-run|Ctrl+B}.
@show menu > Build > Build & Run

## Which scene comes first?

The project settings say which scene the game starts with. You can also right-click a scene in `Content` and take `Set as start scene`.
@show menu > File > Project settings...

> The player needs something to look through: a figure with a `Player Controller` or a thing with the component `Camera`.

## Packing the game

1. Click `Package project...` and choose a folder.
@show menu > Build > Package project...
2. Wait for the report. It tells you if something is missing.
3. Pass on the whole folder, best as a ZIP file. Your game starts with the file that has the name of your project.

## Changing something later

`Package patch...` makes a small file with only the changes. People who already have your game just put it next to it.
@show menu > Build > Package patch...

@see comfort
