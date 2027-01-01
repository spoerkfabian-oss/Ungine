# Keeping your Blueprints tidy

Every rule makes a Blueprint bigger. A few habits keep it easy to read.

## Build once, use often

If you need the same nodes in two places, turn them into a **function**. It is a small area of its own with a name. When you change it, it changes everywhere.

1. Open a Blueprint and click `+ Function` on the left.
2. Build what should happen in the new area and give the function a name.
3. Go back to the `Event Graph` and search for the name of your function with the right mouse button.

This cube hops when the game starts and when you press the space bar. Both times the same function `Hop` runs:
@do asset_write {"file":"Content/Scripts/BookHop.ugraph","force":true,"content":{"version":2,"nextId":9,"comments":[],"functions":[{"name":"Hop","inputs":[],"outputs":[],"locals":[],"pure":false}],"nodes":[{"id":1,"type":"Function.Entry","position":[0,0],"function":"Hop","param":"Hop"},{"id":2,"type":"Physics.AddImpulse","position":[420,0],"function":"Hop"},{"id":3,"type":"Variable.Get","position":[0,160],"function":"Hop","param":"Strength"},{"id":4,"type":"Vector.Make","position":[210,120],"function":"Hop"},{"id":5,"type":"Event.BeginPlay","position":[0,0]},{"id":6,"type":"Event.KeyPressed","position":[0,160],"param":"Space"},{"id":7,"type":"Function.Call","position":[300,0],"param":"Hop"},{"id":8,"type":"Function.Call","position":[300,160],"param":"Hop"}],"links":[{"from":[1,"Then"],"to":[2,"In"]},{"from":[3,"Value"],"to":[4,"Y"]},{"from":[4,"Vector"],"to":[2,"Impulse"]},{"from":[5,"Out"],"to":[7,"In"]},{"from":[6,"Out"],"to":[8,"In"]}],"variables":[{"name":"Strength","type":"float","value":6.0,"exposed":true}]}}
@do entity_create {"kind":"plane","name":"Hop floor","position":[0,0.02,0],"scale":[8,1,8]}
@do entity_create {"kind":"cube","name":"Hopper","position":[0,0.52,0],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.2,0.65,0.3,1]}}},"rigidBody":{"type":"dynamic","mass":1},"script":{"graph":"Content/Scripts/BookHop.ugraph"}}}
@do camera {"lookAt":[0,1,0],"position":[2.5,2.2,5]}
@show toolbar > play

Look at how it is made. `Hop` is on the left, one click opens it:
@do asset_open {"file":"Content/Scripts/BookHop.ugraph"}

> Do you have the nodes already? Select them, right-click one of them and choose `Collapse to function`.

## Staying on top of things

- {key:comment|C} puts a frame with a title around the selected nodes.
- With the right mouse button and `Align` you put several nodes in a row.
- `Find in Blueprints` searches all Blueprints of your project. `Find references` shows where something is used.
@show menu > View > Find in Blueprints

## Things that are almost the same

An enemy and a stronger enemy have almost the same rules. Right-click the Blueprint in `Content` and choose `Create child blueprint`. The **child** can do everything its model can, and you change only what is different.

## Choices of your own

An **enum** is a list of possibilities with names, for example "easy, medium, hard". A **struct** keeps several values together, for example the name, price and weight of an item.
@show content > Add >> Enum
@show content > Add >> Struct

@see enemies
