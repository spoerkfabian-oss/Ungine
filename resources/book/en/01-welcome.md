# Welcome
@part First steps

With Ungine you make your own games: in 3D, in 2D or in between. This book shows you how, step by step. You do not need to know how to program.

## How to use this book

The chapters are on the left. Start at the top, or jump to what you need right now. At the top you can search for a word and change the language.

Many steps have two buttons below them:

- **Show me** opens the right window and draws an orange frame around the place to click. When you click it, the frame moves on to the next one.
- **Do it for me** does the step for you. Afterwards **Undo** takes it back.

Try it now:
@show menu > Help > Learning book
@do entity_create {"kind":"sphere","name":"Book ball","position":[0,1,0]}
@do camera {"lookAt":[0,1,0],"position":[3,2.5,6]}

The second button put a ball into the world. **Undo** makes it disappear again.

> Words that you see on the screen look like this in the book: `Hierarchy`.

## Do not be afraid of mistakes

Almost everything can be undone with {key:undo|Ctrl+Z}. Ungine also makes backups by itself. If the computer crashes, the editor offers you your work again at the next start.

@see editor
