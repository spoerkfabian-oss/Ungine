# Enemies that look for you

Ungine has a ready-made guard. It walks its round, sees and hears you, chases you and keeps searching when you hide.

1. Build a floor and place a figure.

@see figure
2. In `Hierarchy` click `Add` and then `Guard (AI)`.
@show hierarchy > Add >> Guard (AI)
3. Move the points below `Patrol Route` to where it should walk.
4. Press {key:play|Ctrl+P} and do not get caught.
@show toolbar > play

Here is everything together: floor, wall, figure and guard.
@do asset_write {"file":"Content/AI/BookGuard.ubt","force":true,"content":{"root":{"children":[{"children":[{"id":3,"type":"seesTarget"},{"id":4,"type":"chase"},{"id":5,"type":"attack"}],"id":2,"note":"Fight","type":"sequence"},{"children":[{"id":7,"type":"remembersTarget"},{"children":[{"id":9,"settings":{"speed":3.5},"type":"moveTo"}],"id":8,"type":"succeed"},{"id":10,"type":"lookAround"},{"id":11,"type":"forget"}],"id":6,"note":"Search","type":"sequence"},{"children":[{"id":13,"type":"heardNoise"},{"id":14,"settings":{"place":"noise"},"type":"face"},{"id":15,"settings":{"seconds":0.6000000238418579},"type":"wait"},{"children":[{"id":17,"settings":{"place":"noise","speed":2.5},"type":"moveTo"}],"id":16,"type":"succeed"},{"id":18,"settings":{"seconds":3.0},"type":"lookAround"},{"id":19,"type":"forget"}],"id":12,"note":"Check a noise","type":"sequence"},{"children":[{"id":21,"type":"suspicious"},{"id":22,"type":"face"},{"id":23,"settings":{"seconds":1.0},"type":"wait"}],"id":20,"note":"Look closer","type":"sequence"},{"id":24,"settings":{"speed":1.7999999523162842},"type":"patrol"}],"id":1,"note":"Start","type":"selector"},"version":1}}
@do entity_create {"kind":"plane","name":"Guard floor","position":[0,0.02,0],"scale":[24,1,24]}
@do entity_create {"kind":"cube","name":"Hiding wall","position":[0,1,1],"scale":[4,2,0.4]}
@do entity_create {"name":"Walking area","position":[0,1,0],"components":{"navMeshBounds":{"halfExtents":[12,4,12]}}}
@do entity_create {"kind":"player","name":"Sneaker","position":[0,0.1,6]}
@do entity_create {"name":"Book route","position":[0,0,-4],"children":[{"name":"Point 1","position":[-5,0,-3]},{"name":"Point 2","position":[5,0,-3]},{"name":"Point 3","position":[5,0,3]},{"name":"Point 4","position":[-5,0,3]}]}
@do entity_create {"kind":"guard","name":"Book guard","position":[-5,0.1,-7],"components":{"aiController":{"behavior":"Content/AI/BookGuard.ubt","patrolRoute":"$new"}}}
@do camera {"lookAt":[0,0.5,-1],"position":[8,8,12]}

![A guard, a wall and a figure](enemies.png)

## Fighting

You and the guard both have 100 health. Its hit takes 10 from you, yours takes 25 from it: walk close and press the left mouse button or F. After four hits it falls over and disappears. When you lose, you start again after three seconds.

In the `Inspector` under `Health` you set how much something can take, whether it lives again and whether it falls over. Other things can have health too, for example a crate that breaks:
@show inspector > Add component >> Health
@do entity_create {"kind":"cube","name":"Weak crate","position":[2,0.5,6],"components":{"health":{"max":50,"removeAfter":0.1}}}

In a Blueprint `On Damage` and `On Death` tell you when it happens, for example to give points. `Heal` gives health back.

## How does it know where it can walk?

Ungine draws an invisible map of all paths. It covers the box `Nav Mesh Bounds`. For the guard the editor makes it by itself. The window `Navigation` shows the map.
@show navigation > Show navmesh

## How well it sees and hears

In the `Inspector`, `AI Controller` sets how far it sees and how well it hears. In the dark and when you crouch, it sees you worse. Running is loud.

## What it does

Double-click the file of the guard in `Content/AI`. It shows its behavior as a list or as boxes. While you play you see which box is active.

@see animation
