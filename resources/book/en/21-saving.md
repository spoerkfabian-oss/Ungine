# Save games and settings

Whoever plays for long wants to go on later. Your game keeps values in a **save game** for that.

## Saving and loading

1. Store a value with the node `Set Save Value`, for example the number 3 under the name "Level".
2. `Save Game to Slot` writes everything to the disk.
3. At the next start `Load Game from Slot` brings everything back, and `Get Save Value` reads the value.
@show blueprint

A **slot** is a place. With the names "Save1" and "Save2" your game has two separate save games.

> Save at quiet moments, for example when a level is done. In the middle of a fight a save game can be a nuisance.

## The pause menu is already there

In the finished game Escape opens a menu. There the player sets the picture, the volume and their own keys, also for the gamepad. You do not have to build anything.

## Your own keys for your game

In the project settings, `Input` holds your actions, for example "Open door" on E and on a gamepad button. Your Blueprint then has a node for this action.
@show project-settings > Input

@see levels
