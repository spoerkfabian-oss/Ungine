# Colors and surfaces

A **material** says what a surface looks like: red like paint, dull like chalk or shiny like gold.

## Your own material

1. In `Content` click `Add` and then `Material`. A new window opens.
@show content > Add >> Material
2. Set the color and the values under `Parameters`. The ball shows at once what it looks like.
3. Save with {key:save|Ctrl+S}.
4. Drag the material from `Content` onto a thing in the `Viewport`.

Here is a golden ball, ready-made:
@do asset_write {"file":"Content/Materials/BookGold.umat","force":true,"content":{"version":1,"nextId":5,"settings":{"blendMode":"Opaque","shadingModel":"Lit"},"nodes":[{"id":1,"position":[420,0],"type":"Material.Output"},{"id":2,"param":"BaseColor","position":[80,-120],"type":"Param.Vector"},{"id":3,"param":"Metallic","position":[80,60],"type":"Param.Scalar"},{"id":4,"param":"Roughness","position":[80,140],"type":"Param.Scalar"}],"links":[{"from":[2,"RGB"],"to":[1,"BaseColor"]},{"from":[3,"Value"],"to":[1,"Metallic"]},{"from":[4,"Value"],"to":[1,"Roughness"]}],"parameters":[{"name":"BaseColor","type":"Vector","value":[1.0,0.68,0.2,1.0]},{"name":"Roughness","range":[0,1],"type":"Scalar","value":[0.22,0,0,0]},{"name":"Metallic","range":[0,1],"type":"Scalar","value":[1.0,0,0,0]}]}}
@do entity_create {"kind":"sphere","name":"Golden ball","position":[0,1,0],"components":{"materialOverrides":{"materials":["Content/Materials/BookGold.umat"]}}}
@do camera {"lookAt":[0,1,0],"position":[1.5,1.8,3]}

![A golden ball](materials.png)

## The three most important values

- `BaseColor` is the color.
- `Metallic` is 0 for wood, stone and plastic, and 1 for metal.
- `Roughness` is 0 for smooth as a mirror and 1 for completely dull.

## Pictures on surfaces

Bring a picture into your project with `Import`. In the window of the material a node puts it on the color. The right mouse button finds the nodes.
@show content > Import

> Do you need the same material in other colors? Right-click it in `Content` and take `Create instance`. The copy only changes what you change.

## Sound and grip

A `Physics material` says how smooth and how bouncy something is and what it is called, for example "ice". You choose it in the `Inspector` at the `Collider`.
@show content > Add >> Physics material

@see content
