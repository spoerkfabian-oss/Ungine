# 2D and 2.5D games
@part 2D and the picture

Not every game needs three directions. In 2D everything is flat like a picture. In 2.5D the world is solid, but the figure only walks left and right.

> A template is the quickest way. At the start choose a new project from **2D Platformer**, **2D from Above** or **2.5D from the Side**.

## Changing the view

At the top right of the `Viewport` you switch to the view from the side, from above or from diagonally above. Drag with the right button to move, and use the wheel to go closer.
@show viewport > 3D >> 2D from the side

## Placing pictures

A **sprite** is a picture in the world. Drag a picture from `Content` into the `Viewport`, or take `Sprite (picture)`.
@show hierarchy > Add >> Sprite (picture)

Several pictures in one file make a movement. The component `Sprite Animator` does that.

## Painting levels

1. Take `Tile Map (2D level)`.
@show hierarchy > Add >> Tile Map (2D level)
2. In the `Inspector`, choose a picture with tiles and say how many are in a row and on top of each other.
3. Click a tile and paint with it in the `Viewport`.
4. Mark the tiles that are solid. The figure can stand on them.

## The figure

In the `Player Controller` of the figure, choose whether it is seen from the side, from above or diagonally. It then stays in the plane by itself.

@see performance
