# Animating figures

An **animation** is a finished movement: standing, walking, waving. It is usually already inside the 3D model.

## Playing a movement

1. Bring a model with animations into your project and drag it into the `Viewport`. The first movement plays by itself.
@show content > Import
2. In the `Inspector`, `Animator` lets you choose another movement and its speed.

## From one movement to another

A figure stands, walks and runs, and the change should be smooth. The **animation graph** does that.

1. In `Content` click `Add` and then `Animation graph`.
@show content > Add >> Animation graph
2. Each box is a state, for example "Standing" with its movement.
3. An arrow between two boxes says when to change, for example "when `Speed` is above 0.1".
4. Right-click the file in `Content` and take `Assign to selection` to give it to the model.

In your Blueprint the node `Set Anim Float` tells how fast the figure is. The graph does the rest.

> In the example project **Physics Playground** a fox walks around with such a graph. Have a look at it.

## Falling like a doll

With `Ragdoll (from skeleton)` under `Add component` a figure falls as if it had no muscles. That fits when an enemy is beaten.

@see screen
