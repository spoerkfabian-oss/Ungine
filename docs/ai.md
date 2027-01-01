# AI: behavior trees and senses

Enemies, animals and followers without code: an entity with an **AI Controller** notices others with its
senses, remembers them for a while and does what its behavior file (`.ubt`) says. Walking goes through
[navigation](navigation.md). Code: `engine/include/Engine/Ai/`, `engine/src/Ai/`, the window
`editor/src/BehaviorEditor.cpp`.

## Quick start

1. Hierarchy → *Add* → **Guard (AI)**. That creates the guard, a patrol route with four points, walkable
   ground (*Nav Mesh Bounds*, when the scene has none) and `Content/AI/Guard.ubt`. One undo step.
2. Drag the points of *Patrol Route* to where it should walk.
3. Play. The guard patrols, chases the player figure when it sees it, hits it, searches at the last known
   place when it lost it, looks around and goes back.

A hit raises **On Damage** in the Blueprint of whoever is hit and takes the amount from its **Health**. The figure hits
back (left mouse button or F): four hits bring the guard down. Without a `Health` component nothing is subtracted and a
game can count for itself.

## Health (`Health`, `engine/src/Ai/Lives.cpp`)

`Health{max, current, respawnAfter, removeAfter, fallOver}`, JSON key `health`. Any entity can have it, a crate as well.

- **Damage** comes from the *Attack* box, *Apply Damage* and the figure's attack. A hit on a part counts for the nearest
  parent with `Health`. The dead take no more damage.
- **Dead** at 0: *On Death* (By, Location) runs once. The AI stops thinking, nobody looks for it any longer, a figure
  cannot be moved. `fallOver` turns a character into a falling body away from the last attacker (not the player's figure).
- **Afterwards:** `respawnAfter` > 0 s puts it back to where it stood at first with full health (*On Respawn*); otherwise
  `removeAfter` > 0 s removes it with its children; otherwise it stays. *Set Health* brings it back on the spot (*Heal* only
  helps the living).
- **The figure's attack** (`PlayerController{attackDamage, attackReach}`, action *Figure Attack*; 0 = none): hits the
  nearest one in front of it within reach that is not in its team and has `Health`, is an AI or a target; walls block it
  (`AiSystem::Strike`). `showHealth` draws a bar and a short red flash when hurt.
- Ready-made: *Player Character* (100, lives again after 3 s, takes 25), *Guard* (100, falls over, gone after 4 s). Scenes
  from before have neither health nor an attack until it is added.

## Components

- `AiController{behavior, enabled, team, patrolRoute, sightRange, sightAngle, eyeHeight, noticeTime,
  lightEffect, crouchEffect, hearing, feelsTouch, feelsDamage, memory, alarmRadius}`. `patrolRoute` is the UUID
  of an entity whose children are the points, in their order.
- `AiTarget{team, visibility, height, stepNoise}`: what others notice. Figures with a `PlayerController`
  (team "Player") and enabled AI Controllers (their team) are targets without it. An AI keeps the team of its controller. An empty team: nobody minds it.
- Members of one team never go for each other; everybody else is a target.

## Senses

Each AI thinks ten times a second, spread over the frames.

| Sense | How it works |
|---|---|
| Sight | Range, angle and free line to the head or the middle of the body (colliders block). *Awareness* rises from 0 to 1, faster up close; at 1 it is sure. It falls when nothing is seen |
| Light | Darkness slows noticing down or stops it (`lightEffect`): sky (a roof takes most of it), sun with a shadow ray, point and spot lights with walls. Within 2 m it does not help |
| Crouching | The same with `crouchEffect` |
| Hearing | Noises within their radius × `hearing`; through walls only half as far. Steps make noise by themselves (speed × `stepNoise`, a quarter crouching); *Make Noise* adds others |
| Touch | A figure of another team right next to it, also from behind |
| Damage | *Apply Damage* or an *Attack* box: it knows who did it |
| Team | Who notices a target tells the team within `alarmRadius`, again every second while seeing it |
| Memory | The last known place stays for `memory` seconds, then it forgets (*On AI Target Lost*) |

## Behavior trees (`BehaviorTree.h`)

A tree of boxes, read from the top. The root is a flow box and starts again when it ends.

- **Flow:** *First that works* (selector), *One after the other* (sequence), *At the same time* (parallel),
  *One at random*.
- **Wrappers** (one child): *Not*, *Always fine*, *Repeat*, *Not again for a while* (cooldown), *Time limit*.
- **Questions:** sees / remembers a target, is suspicious, heard a noise, was hurt, was touched, was alarmed,
  target near, its health is low, compare a value, by chance.
- **Actions:** go to a place, chase, run away, patrol, walk around, look around, turn, attack, wait, stand still,
  alarm the team, make a noise, forget, Blueprint event, set a value, remember a place, set an animation value.

Rules of the runtime (`AiSystem.cpp`):

- While a later child of a selector runs, earlier ones that start with a question are asked again every step; when
  one becomes true the running branch is aborted. A sequence keeps asking the questions it already passed.
- A branch that failed at something it tried (an *action*, a time limit), not at a question, is not taken over by
  again for 1 s, so nothing flickers.
- *Not again for a while* starts its pause only when an action below ran.
- A walking box sets the agent's speed and gives the old one back when it ends. Aborting it stops the walk only
  when no newer box walks already (`mover`).
- Values (truth value, number, text, place, entity) belong to the instance; an edit of the tree while playing starts
  it again and keeps values whose name and type stayed.
- `BehaviorNodeTypes()` describes every box with its settings; the file, the editor, validation and `node_list` all
  read it. A new box needs an entry there and its case in `AiSystem.cpp`.

File: JSON, `version` 1, `values` and nested `root`; settings only when they differ from the default. Unknown boxes
are left out with a warning, at most 1000 boxes and 32 levels. The cooker checks the files and packs them unchanged.

## Editor

- **Behavior** window (double-click a `.ubt`; content browser → *New* → *Behavior (AI)* with ready-made ones: guard,
  timid animal, follower, empty): the same tree as an indented list and as connected boxes, each can be hidden.
  The boxes arrange themselves. Drag a box onto another (inside), or to its upper / lower edge (before / after); right
  click for the menu; Delete, Ctrl+D, Ctrl+Z / Y / S, F shows everything. The right side has the settings of the
  selected box and the values. Renaming a value changes every box that uses it. Problems are listed under the list.
- While playing the window shows the selected AI (or the first one with this file): blue is running, green worked,
  red did not. Edits run at once, also unsaved.
- Viewport, *Show → AI*: sight and route of the selected AI; while playing, for all: awareness bar and action over the
  head, last known place and heard noise.

## Blueprint nodes (category AI)

Events *On AI Target Spotted*, *On AI Target Lost*, *On AI Heard Noise*, *On Damage* (also on the parents of the entity
that was hit), *On Death*, *On Respawn*. Nodes *Make Noise*, *Make Noise at Location*, *Apply Damage*, *Heal*, *Set Health*, *Get Health* (now, maximum,
part, alive), *AI Alarm Team*, *AI Forget Target*, *Set AI
Enabled*, *Get AI Target*, *Set / Get AI Bool, Number, Text, Place, Entity*. The box *Blueprint event* runs a custom event.

## Order in a frame

Scripts, then `AiSystem::Update` (first who died, lives again or goes), then `NavigationWorld::Update`. `GameSystems::UpdateAi` passes the light of the
scene renderer's sky (`AiLightingOf`). `Reset` on Play, Stop and level changes. Events go out through the `EventBus`
as `AiEvent`. `PhysicsWorld::SetCharacterFacing` turns a standing character with rotation *Movement*.
