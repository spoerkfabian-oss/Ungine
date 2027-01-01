# Texts, buttons and menus

Points, health bars and menus lie flat on the screen. You need a canvas, the **UI Canvas**, and single parts on it, the **UI Widgets**.

1. Make an empty thing.
@show hierarchy > Add >> Entity
2. In the `Inspector`, give it the component `UI Canvas`.
@show inspector > Add component >> UI Canvas
3. Right-click it in `Hierarchy`, take `Create child` and give the new thing a `UI Widget`, for example `Text`.
@show inspector > Add component >> UI Widget >> Text
4. In the `Inspector`, write your text and set its size and place.

Here is a small display with points and a health bar. You see it while playing and when you click `Game` at the top of the `Viewport`:
@do entity_create {"name":"Book display","components":{"uiCanvas":{}},"children":[{"name":"Points: 120","components":{"uiWidget":{"type":"text","text":"Points: 120","offsetMin":[40,30],"offsetMax":[500,90],"fontSize":44}}},{"name":"progressBar","components":{"uiWidget":{"type":"progressBar","text":"","offsetMin":[40,110],"offsetMax":[440,140],"value":0.7,"maximum":1.0,"color":[0.9,0.2,0.2,1]}}}]}
@show viewport > Game

![Points and a health bar in the game](screen.png)

## Buttons that do something

Take a `UI Widget` of the kind `Button`. In its Blueprint the node `On UI Clicked` runs when it is clicked. Connect what should happen, for example `Open Level`.

## Fits every screen

Each part holds on to a corner or an edge, the **anchor**. A part that holds on to the top right stays there on every screen.

@see saving
