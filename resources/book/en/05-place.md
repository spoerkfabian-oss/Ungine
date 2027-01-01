# Placing things

Everything in your world has a place, a rotation and a size. You change them with three tools or with numbers.

## The three tools

1. Take a cube to practice with.
@show hierarchy > Add >> Cube
@do entity_create {"kind":"cube","name":"Practice cube","position":[0,0.5,0]}
@do select {"entities":["$new"]}
@do camera {"lookAt":[0,0.5,0],"position":[3,2.5,5]}
2. **Move** with {key:tool-move|1}: drag one of the three colored arrows.
@show viewport > move
3. **Rotate** with {key:tool-rotate|2}: drag one of the rings. You need not hit it exactly: the yellow ring is the one you take.
@show viewport > rotate
4. **Scale** with {key:tool-scale|3}: drag one of the handles.
@show viewport > scale

![A selected cube with the arrows for moving](place.png)

## Exactly, with numbers

In the `Inspector`, `Transform` shows the exact place in meters. Drag the mouse over a number, or double-click it and type a new one.
@show inspector > Transform

`More` holds values you rarely need. What you fold in the `Inspector` stays folded, also after a restart. A right click on a heading folds or unfolds everything at once.

## Copying and deleting

- {key:duplicate|Ctrl+D} makes a copy. This builds a wall or stairs quickly.
- {key:delete|Del} deletes what is selected.
- Ctrl or Shift and a click select several things at once.

Here are small stairs made of five cubes:
@do entity_create {"name":"Book stairs","position":[0,0,0],"children":[{"kind":"cube","name":"Step 1","position":[0,0.15,-0.0],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 2","position":[0,0.44999999999999996,-0.6],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 3","position":[0,0.75,-1.2],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 4","position":[0,1.0499999999999998,-1.7999999999999998],"scale":[2,0.3,0.6]},{"kind":"cube","name":"Step 5","position":[0,1.3499999999999999,-2.4],"scale":[2,0.3,0.6]}]}
@do camera {"lookAt":[0,0.7,-1],"position":[4,3,5]}

## Keeping things together

In `Hierarchy`, drag a thing onto another one. Now it belongs to it and moves along. This keeps all steps together when you move the stairs.

## Giving new abilities

A thing can do more when you give it a **component**, for example a light, a sound or a weight. This is at the bottom of the `Inspector`.
@show inspector > Add component

@see figure
