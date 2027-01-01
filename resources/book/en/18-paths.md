# Figures find their way

Villagers, animals, helpers: many figures should walk by themselves and not run into walls. Ungine draws an invisible map of all ways for that.

## Sending a figure

1. Put a box around everything that may be walked on with `Nav Mesh Bounds`.
@show hierarchy > Add >> Nav Mesh Bounds
2. Make the map visible in the window `Navigation`. The colored ground can be walked on.
@show navigation > Show navmesh
3. Give the figure a `Nav Agent` under `Add component`. It says how fast the figure walks.
@show inspector > Add component >> Nav Agent
4. In its Blueprint the node `AI Move To` sends it to a place. At `Success` it has arrived, at `Failed` there is no way.

This figure walks back and forth between two points, around the wall. Press play afterwards:
@do asset_write {"file":"Content/Scripts/BookWalk.ugraph","force":true,"content":{"version":2,"nextId":7,"comments":[],"nodes":[{"id":1,"type":"Event.BeginPlay","position":[0,0]},{"id":2,"type":"Variable.Get","position":[0,140],"param":"First"},{"id":3,"type":"Variable.Get","position":[320,180],"param":"Second"},{"id":4,"type":"AI.MoveTo","position":[260,0]},{"id":5,"type":"AI.MoveTo","position":[600,0]},{"id":6,"type":"Flow.Delay","position":[900,0]}],"links":[{"from":[1,"Out"],"to":[4,"In"]},{"from":[2,"Value"],"to":[4,"Location"]},{"from":[4,"Success"],"to":[5,"In"]},{"from":[3,"Value"],"to":[5,"Location"]},{"from":[5,"Success"],"to":[6,"In"]},{"from":[6,"Completed"],"to":[4,"In"]}],"variables":[{"name":"First","type":"vec3","value":[4,0,0],"exposed":true},{"name":"Second","type":"vec3","value":[-4,0,0],"exposed":true}]}}
@do entity_create {"kind":"plane","name":"Walk floor","position":[0,0.02,0],"scale":[14,1,14]}
@do entity_create {"kind":"cube","name":"Walk wall","position":[0,0.75,-0.8],"scale":[0.5,1.5,5],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[0.5,0.5,0.55,1]}}}}}
@do entity_create {"name":"Walk area","position":[0,1,0],"components":{"navMeshBounds":{"halfExtents":[7,2,7]}}}
@do entity_create {"name":"Walker","position":[-4,0.05,0],"components":{"navAgent":{"maxSpeed":2.5},"script":{"graph":"Content/Scripts/BookWalk.ugraph"}},"children":[{"name":"Body","position":[0,0.9,0],"components":{"mesh":{"model":{"primitive":{"shape":"capsule","baseColor":[0.1,0.45,0.8,1]}}}}},{"name":"Nose","position":[0,1.3,0.45],"scale":[0.18,0.18,0.35],"components":{"mesh":{"model":{"primitive":{"shape":"box","baseColor":[1,0.75,0.1,1]}}}}}]}
@do camera {"lookAt":[0,0.5,0.5],"position":[3,7,9]}
@show toolbar > play

![A figure and a wall on a square](paths.png)

> Move the wall and play again. The map changes with it by itself.

## Obstacles that move

A fixed cube is an obstacle already. For a gate that opens and closes use `Nav Obstacle`: switch it off in the Blueprint and the way is free.
@show hierarchy > Add >> Nav Obstacle

## Jumping and climbing

No ground leads down from a wall or across a ditch. A `Nav Link` connects two places. You set its start and its end in the `Inspector`.
@show hierarchy > Add >> Nav Link

## Rather walk around

Nobody likes to walk through mud. A `Nav Area` makes a place expensive or closes it. What a place costs is in the project settings.
@show hierarchy > Add >> Nav Area

@see animation
