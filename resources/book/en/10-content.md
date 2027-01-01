# Models, pictures and prefabs

Everything your game needs is in your project under `Content`: models, pictures, sounds, scenes and Blueprints.
@show content

## Bringing in your own files

1. In `Content`, open the folder for the file. `Add` and `Folder` make a new folder.
@show content > Add >> Folder
2. Click `Import` and choose the file.
@show content > Import
3. Drag a model into the `Viewport` to place it.
- 3D models: `.glb` and `.gltf`. Programs such as Blender can save them.
- Pictures: `.png`, `.jpg` and `.ktx2`.
- Sounds: `.wav`, `.ogg`, `.mp3` and `.flac`.

> Only use files that you are allowed to use. For things from the internet the license says so.

## Renaming and moving

Right-click a file. When you rename or move it there, Ungine updates everything that uses it. The file program of your computer does not.

## Build once, use often

A **prefab** is a master copy. You build a lantern, make it a prefab and place it a hundred times. When you change the master, all of them change.

1. Right-click the finished thing in `Hierarchy` and take `Create prefab...`.
2. Drag the new file from `Content` into the `Viewport`, as often as you like.

This makes a lantern as a prefab and places it two more times:
@do entity_create {"name":"Book lantern","position":[-2,0,0],"children":[{"kind":"cube","name":"Post","position":[0,0.9,0],"scale":[0.12,1.8,0.12]},{"kind":"sphere","name":"Lamp","position":[0,1.95,0],"scale":[0.35,0.35,0.35],"components":{"light":{"type":"point","color":[1,0.75,0.4],"intensity":8,"castShadows":false}}}]}
@do prefab_create {"entity":"$new","file":"Content/Prefabs/BookLantern.uprefab","overwrite":true}
@do prefab_place {"file":"Content/Prefabs/BookLantern.uprefab","position":[0,0,0]}
@do prefab_place {"file":"Content/Prefabs/BookLantern.uprefab","position":[2,0,0]}
@do camera {"lookAt":[0,1,0],"position":[2.5,2.5,6]}

![Three lanterns from one prefab](content.png)

> Should one lantern be almost the same, only bigger or red? Right-click the prefab in `Content` and choose `Create variant`. The **variant** changes only what you change and follows in everything else.

@see terrain
