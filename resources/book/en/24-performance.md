# A nice picture, a smooth game

A game should look good and run smoothly. **FPS** says how many pictures your computer makes every second. 60 is good, below 30 it stutters. The number is at the bottom right of the editor.

## The editor is slow?

In `Renderer`, `Performance (this editor)` sets the quality. It only changes how the editor draws. Your scene stays as it is.
@show renderer > Performance (this editor)

The lightning bolt at the top of the `Viewport` is even quicker. It switches a simple, coarser picture on and off.
@show viewport > fast

## What costs the most?

The window `Load` shows what your computer is busy with: blue is the processor, orange the graphics card. The higher the line, the longer a picture takes. While it stays below the dashed line, you get 60 pictures per second.
@show menu > View > Load
- When it stutters, that picture is listed under `Stutters` afterwards. Click it to see what took so long.
- `Pause` stops the display. `Save as table` saves all values for a spreadsheet program.
- `Own window` puts the window beside Ungine, for example onto a second monitor.
- In the finished game the key F3 shows a small display. The project settings can switch it off.

This helps most of the time:
- Many lamps with shadows cost a lot. Switch off the shadow of small lamps.
- Very detailed models cost a lot when they are everywhere.
- Blueprints that search for something in every frame slow things down. An event that only comes sometimes is better.

## Making it nicer

- `Ambient occlusion` darkens corners a little. It gives things weight.
@show renderer > Ambient occlusion
- `Reflections (SSR)` mirrors the surroundings on smooth floors.
@show renderer > Reflections (SSR)
- `Anti-aliasing (TAA)` makes edges smooth.
@show renderer > Anti-aliasing (TAA)
- A `Decal` puts a picture on a wall, for example dirt, cracks or a poster.
@show hierarchy > Add >> Decal

## Looking very closely

**Timesaver** is a program that shows what your game does in every thousandth of a second. When it is open, Ungine connects to it by itself. If the editor ever crashes, "Recordings" there shows what it did last.
@show menu > Edit > Timesaver monitoring

@see finish
