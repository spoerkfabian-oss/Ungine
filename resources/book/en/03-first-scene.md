# Your first scene

A **scene** is one place in your game, for example a level or a menu. A project can have many scenes. Now we build a very simple one.

1. Make a floor: in `Hierarchy` click `Add` and then `Plane`.
@show hierarchy > Add >> Plane
@do entity_create {"kind":"plane","name":"Book floor","position":[0,0.02,0],"scale":[10,1,10]}
@do camera {"lookAt":[0,0.5,0],"position":[2.2,1.9,3.4]}
2. Put a cube on it: `Add` again, then `Cube`.
@show hierarchy > Add >> Cube
@do entity_create {"kind":"cube","name":"Book cube","position":[0,0.52,0]}
@do camera {"lookAt":[0,0.5,0],"position":[2.2,1.9,3.4]}
3. Click the cube in the `Viewport`. It gets colored arrows, and `Inspector` shows its settings.
4. Save with {key:save|Ctrl+S}. For a new scene the editor asks for a name.
@show toolbar > save

![A cube on a floor](first-scene.png)

> A star behind the name of the scene at the top right means that there are changes you have not saved yet.

## A new scene or another one

The menu `File` makes a new scene or opens another one. You can also double-click a scene in `Content`.
@show menu > File > New scene
@show menu > File > Open scene...

@see camera
