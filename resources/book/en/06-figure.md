# A figure to play

Now you walk into your world yourself. There is a ready-made figure that can walk, run, jump and crouch.

1. In `Hierarchy` click `Add` and then `Player Character`. Make sure there is a floor.
@show hierarchy > Add >> Player Character
@do entity_create {"kind":"plane","name":"Book ground","position":[0,0.02,0],"scale":[20,1,20]}
@do entity_create {"kind":"player","name":"Book player","position":[0,0.1,3]}
@do camera {"lookAt":[0,1,3],"position":[4,3,9]}
2. Click the green arrow or press {key:play|Ctrl+P}.
@show toolbar > play
@do play
3. Walk with W A S D, look with the mouse, jump with Space. Shift runs, C crouches.
4. Press Escape to free the mouse, and stop with {key:play|Ctrl+P}. Your scene is then exactly as it was before.
@show toolbar > stop
@do stop

> What changes while you play is not kept. So **stop** first, then go on building.

## Where do you see the figure from?

Select the figure. In the `Inspector`, `Player Controller` decides whether the player looks through its eyes or the camera is behind it. The views for 2D games are there too, and how fast it walks.

## Other keys for your game

The keys of the figure are in the project settings. Open `Input` there and click `+ Figure keys`. You also set the buttons of a gamepad there.
@show menu > File > Project settings...

@see light
