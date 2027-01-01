# When something does not work

## I see nothing

- Click something in `Hierarchy` and press {key:focus|F}. The camera jumps there.
- Is everything black? Then there is no light. In `Renderer`, `Lighting` shows whether the sun is above the ground.
@show renderer > Lighting
- Does the top of the `Viewport` say something other than `3D`? Then the flat view is on.

## My figure falls through the floor

- The floor needs a `Collider`. A floor from `Add` and `Plane` already has one, your own model often does not.
- Give the model a `Static body (mesh)` under `Add component`.
@show viewport > Show >> Colliders

## My changes are gone

- What you change while playing disappears when you stop. Stop first.
- A star behind the name of the scene means: not saved yet. {key:save|Ctrl+S} helps.

## The Blueprint does nothing

- Is it attached to a thing? The `Inspector` must show `Script (Blueprint)`.
- Does it start with an event, and is the white line connected all the way?
- Set a breakpoint on a node with {key:breakpoint|F9}. The game stops there and you see all values.

## The enemy does not move

- It needs a path. Show the map of the paths in the window `Navigation`: the floor must be colored.
@show navigation > Show navmesh

## A window is missing

- Every window is in the menu `View`.
@show menu > View > Inspector

@see welcome
