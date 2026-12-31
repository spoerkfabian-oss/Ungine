# Sounds and music

Sound makes at least half of the mood. Ungine works out where you hear something from and whether a wall is in between.

1. Bring a sound file into your project with `Import`.
@show content > Import
2. Double-click it to listen.
3. Drag it into the `Viewport`. Now there is a sound source that you can move like everything else.
@show hierarchy > Add >> Audio Source

## Settings of the sound source

- `Loop` plays the sound again and again, good for a stream or music.
- `3D (spatial)` on: the sound comes from its place. Off: it is the same everywhere, like music.
- `Min distance` and `Max distance` say how far it can be heard.

## Halls and caves

Put a `Reverb Zone` into a cave or a church. Whoever stands in it hears the echo.
@show hierarchy > Add >> Reverb Zone

## Louder and quieter

The mixer is in `Renderer` under `Audio`. There you set music, surroundings and game sounds separately.

> A footstep gets boring when it always sounds the same. A `Sound cue` picks one of several sounds at random each time.
@show content > Add >> Sound cue

@see blueprints
