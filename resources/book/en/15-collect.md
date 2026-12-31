# Something to collect

Almost every game has something to collect: coins, keys, hearts. It shows you how your game notices that two things touch.

1. Place a ball, about as high as your chest.
@show hierarchy > Add >> Sphere
2. In the `Inspector`, switch on `Trigger` under `Collider`. Now you can walk through it, but the game notices the touch.
3. Make a new Blueprint and search for the node `On Collision Begin`. It runs when something comes in.
@show content > Add >> Blueprint
4. Add `Print String` with the text "Got it!", and after it `Destroy Entity`.
5. Drag the Blueprint onto the ball, add a figure and play.

This is what it looks like when it is done. Press play and walk into the golden balls:
@do asset_write {"file":"Content/Scripts/BookCoin.ugraph","force":true,"content":{"version":2,"nextId":4,"comments":[],"variables":[],"nodes":[{"id":1,"type":"Event.CollisionBegin","position":[0,0]},{"id":2,"type":"Debug.Print","position":[280,0],"defaults":{"Text":{"type":"string","value":"Got it!"},"Duration":{"type":"float","value":2.0}}},{"id":3,"type":"Entity.Destroy","position":[560,0]}],"links":[{"from":[1,"Out"],"to":[2,"In"]},{"from":[2,"Then"],"to":[3,"In"]}]}}
@do entity_create {"kind":"plane","name":"Coin floor","position":[0,0.02,0],"scale":[20,1,20]}
@do entity_create {"name":"Book coins","children":[{"kind":"sphere","name":"Coin 1","position":[-1.5,1,-1],"scale":[0.5,0.5,0.5],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[1,0.7,0.15,1],"metallic":1,"roughness":0.3}}},"collider":{"trigger":true},"script":{"graph":"Content/Scripts/BookCoin.ugraph"}}},{"kind":"sphere","name":"Coin 2","position":[0.0,1,-2],"scale":[0.5,0.5,0.5],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[1,0.7,0.15,1],"metallic":1,"roughness":0.3}}},"collider":{"trigger":true},"script":{"graph":"Content/Scripts/BookCoin.ugraph"}}},{"kind":"sphere","name":"Coin 3","position":[1.5,1,-3],"scale":[0.5,0.5,0.5],"components":{"mesh":{"model":{"primitive":{"shape":"sphere","baseColor":[1,0.7,0.15,1],"metallic":1,"roughness":0.3}}},"collider":{"trigger":true},"script":{"graph":"Content/Scripts/BookCoin.ugraph"}}}]}
@do entity_create {"kind":"player","name":"Collector","position":[0,0.1,3]}
@do camera {"lookAt":[0,1,0],"position":[3.5,3,7]}

![Three golden balls and a figure](collect.png)

## Remembering something

A **variable** is a note on which your Blueprint remembers something: a number, a text, yes or no. Click `+ Variable` on the left of the `Blueprint` window. `Get` reads it, `Set` writes it.

The check mark next to the variable shows it in the `Inspector`. Then every thing can have its own value, for example each door its own key.

## Deciding

The node `Branch` asks: yes or no? This way a door only opens when the key is there.

@see enemies
