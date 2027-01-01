# Fire, smoke and sparks

Fire, rain, dust and magic are made of many small pictures, the **particles**. You decide how they start, fly and disappear.

1. In `Content` click `Add` and then `Particle effect`. Its window opens.
@show content > Add >> Particle effect
2. Change the values. The preview shows it at once.
3. Save, and drag the file from `Content` into the `Viewport`.

Here is a fire, ready-made:
@do asset_write {"file":"Content/Effects/BookFire.uparticle","force":true,"content":{"version":1,"warmup":2.0,"emitters":[{"name":"Flames","maxParticles":400,"modules":[{"type":"SpawnRate","rate":60},{"type":"Shape","shape":"sphere","radius":0.25},{"type":"Velocity","direction":[0,1,0],"speed":[0.8,1.6],"spread":12},{"type":"Lifetime","seconds":[0.6,1.2]},{"type":"Size","size":[0.25,0.5]},{"type":"Color","colorA":[1,0.45,0.1,1],"colorB":[1,0.25,0.05,1],"intensity":3},{"type":"ColorOverLife","gradient":[[0,1,1,1,0],[0.2,1,1,1,1],[1,1,0.3,0.1,0]]}],"render":{"type":"sprite","blend":"additive"}},{"name":"Sparks","maxParticles":200,"modules":[{"type":"SpawnRate","rate":14},{"type":"Shape","shape":"sphere","radius":0.2},{"type":"Velocity","direction":[0,1,0],"speed":[2,3.5],"spread":25},{"type":"Lifetime","seconds":[0.8,1.6]},{"type":"Size","size":[0.03,0.06]},{"type":"Color","colorA":[1,0.7,0.2,1],"colorB":[1,0.5,0.1,1],"intensity":6},{"type":"Gravity","acceleration":[0,-1.5,0]}],"render":{"type":"sprite","blend":"additive"}}]}}
@do entity_create {"name":"Book fire","position":[0,0.3,0],"components":{"particleSystem":{"effect":"Content/Effects/BookFire.uparticle"},"light":{"type":"point","color":[1,0.45,0.15],"intensity":12}}}
@do camera {"lookAt":[0,0.8,0],"position":[2,1.4,3.2]}

![A fire with sparks](particles.png)

## The most important parts

- `Spawn Rate`: how many particles start every second.
- `Shape Location`: where they start, for example inside a ball.
- `Initial Velocity` and `Gravity`: where they fly and how they fall.
- `Lifetime`: how long each particle lives.
- `Color over Life`: how the color changes, for example from yellow to red.

A Blueprint can also show an effect just when something happens. The node is `Spawn Emitter at Location`.

@see sound
