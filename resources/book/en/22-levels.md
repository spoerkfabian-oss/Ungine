# Several levels and large worlds

## From level to level

1. In `Content`, make a new scene for the second level.
@show content > Add >> Scene
2. In the first level place a goal, for example a door with `Trigger`, as in the chapter about collecting.

@see collect
3. In its Blueprint, after `On Collision Begin`, take the node `Open Level` and enter the new scene.

While the new scene loads, your game shows a loading screen. You can choose your own in the project settings.
@show menu > File > Project settings...

## A large world without a break

If your world is too large, split it into several scenes. A `Streaming Volume` is an invisible box: when the player comes in, Ungine loads that part. When they leave, it goes away again. In the `Inspector`, `Browse...` chooses which scene that is.
@show hierarchy > Add >> Streaming Volume

The window `Levels` shows all parts and loads them for a preview.
@show levels > Load level...

@see flat
