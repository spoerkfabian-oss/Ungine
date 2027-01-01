# Rules without programming
@part Making things happen

With **Blueprints** you tell your game what should happen. You do not write text, you connect boxes with lines. A box is called a **node**.
@show blueprint

![A Blueprint that makes something turn](blueprints.png)

## How to read it

- **Events** start everything: "when the game begins", "every frame", "when something touches me".
- White lines say what comes next.
- Colored lines carry values: numbers, texts or things of the scene.

## Your first Blueprint

1. In `Content` click `Add` and then `Blueprint`.
@show content > Add >> Blueprint
2. Right-click the empty area and search for `Tick`. It happens in every frame.
3. Drag a line from the white arrow into the empty area, let go and search for `Add World Rotation`.
4. Enter 1 in the middle field of `Degrees` and save with {key:save|Ctrl+S}.
5. Drag the Blueprint from `Content` onto a selected thing, or give the thing the component `Script (Blueprint)` in the `Inspector`.
@show inspector > Add component >> Script (Blueprint)
6. Press {key:play|Ctrl+P}. It turns.
@show toolbar > play

Or let the book build a cube with such a Blueprint. You can change its speed in the `Inspector`:
@do asset_write {"file":"Content/Scripts/BookSpin.ugraph","force":true,"content":{"version":2,"nextId":6,"comments":[],"nodes":[{"id":1,"position":[0,0],"type":"Event.Tick"},{"id":2,"param":"Speed","position":[0,160],"type":"Variable.Get"},{"id":3,"position":[240,140],"type":"Math.MultiplyFloat"},{"id":4,"position":[480,120],"type":"Vector.Make"},{"id":5,"position":[740,0],"type":"Entity.AddRotation"}],"links":[{"from":[1,"Out"],"to":[5,"In"]},{"from":[2,"Value"],"to":[3,"A"]},{"from":[1,"Delta Seconds"],"to":[3,"B"]},{"from":[3,"Result"],"to":[4,"Y"]},{"from":[4,"Vector"],"to":[5,"Degrees"]}],"variables":[{"name":"Speed","type":"float","value":90.0,"exposed":true}]}}
@do entity_create {"kind":"cube","name":"Spinning cube","position":[0,1,0],"components":{"script":{"graph":"Content/Scripts/BookSpin.ugraph"}}}
@do select {"entities":["$new"]}
@do camera {"lookAt":[0,1,0],"position":[2.5,2.2,4]}

Now have a look inside:
@do asset_open {"file":"Content/Scripts/BookSpin.ugraph"}

## When something does not work

- A red sign in the bar of the Blueprint shows mistakes. Click it to read what is missing.
- The node `Print String` writes a text on the screen. It shows whether a place is reached.

@see collect
