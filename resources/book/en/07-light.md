# Light and sky
@part Your world

Light makes the mood. The same scene is cheerful at noon and spooky at night.

## The sun

In `Renderer`, `Lighting` sets the sun. `Sun elevation` is its height: a small value gives evening light with long shadows. `Sun azimuth` turns it around the scene.
@show renderer > Lighting
@do scene_set {"renderer":{"lighting":{"sunDirection":[-0.8,-0.18,-0.55],"sunColor":[1.0,0.62,0.35]}}}

The sky and the light from all sides follow by themselves.

## Lamps

- `Point Light` shines in all directions, like a light bulb.
@show hierarchy > Add >> Point Light
@do entity_create {"kind":"plane","name":"Lamp floor","position":[0,0.02,0],"scale":[10,1,10]}
@do entity_create {"kind":"empty","name":"Book lamp","position":[0,1.5,0],"components":{"light":{"type":"point","color":[1,0.6,0.25],"intensity":30}},"children":[{"kind":"cube","name":"Wall","position":[-0.9,-1,-0.8],"scale":[0.5,1,0.5]},{"kind":"sphere","name":"Pearl","position":[0.9,-1.1,-0.2],"scale":[0.8,0.8,0.8]}]}
@do camera {"lookAt":[0,0.6,0],"position":[2.2,1.8,3.8]}
- `Spot Light` shines in one direction, like a torch.
@show hierarchy > Add >> Spot Light

Color and strength are in the `Inspector` under `Light`. You also switch its shadows on and off there.

![A warm lamp above a floor in the evening](light.png)

## Fog

Fog for the whole world is in `Renderer` under `Fog`. For fog in one place only, take a `Fog Volume`.
@show renderer > Fog
@show hierarchy > Add >> Fog Volume

## Brighter, darker, glowing

`Post processing` changes the finished picture: `Exposure` makes it brighter or darker, `Bloom` makes bright places glow.
@show renderer > Post processing

## Only the colors, or only the light

The button with the light bulb at the top of the `Viewport` shows your world differently. `Without light` shows only the colors, also where it is dark. With `Only light` everything is gray, and you see exactly what your lamps do. This changes nothing in the game.
@show viewport > look

@see physics
