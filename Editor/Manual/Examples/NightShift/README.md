# Night Shift

A freight cart is waiting at Dock 07. Three sockets share one fuse. Load the red container and send the cart through the barrier.

Open [NightShift.fndoc](NightShift.fndoc) in the Foundation Editor, press **F5** and click the Game view. Keep Game gizmos enabled for the prompts. The project includes all geometry and audio.

| Action | Keyboard | Gamepad |
| --- | --- | --- |
| Select the next socket | A / D or left / right | D-pad left / right |
| Pull or insert the fuse | E or Space | South face button |
| Restart | R | Back |

Try opening the gate with an empty cart. Pull the fuse halfway through lowering the container and watch the counterweight lift it. Once the load is secured the clamp releases, so you can move the fuse again. The gate stays powered during dispatch.

## How the scripts cooperate

[Console.lua](Assets/Console.lua) finds the [Socket](Assets/Socket.lua) instances at startup and sorts them left to right. It holds a reference to the [Freight](Assets/Freight.lua) instance for the HUD. Each socket loads [Shift.Grid](Assets/Modules/Shift/Grid.lua). The module remembers which **instance** holds the fuse, so two sockets with the same label remain distinct.

[Light fixtures](Assets/Lamp.lua), the [hoist](Assets/Hoist.lua) and the [gate](Assets/Gate.lua) resolve a socket on their assigned node with `game.get_component`. They sample the circuit in `fixed_update`. The freight cart checks the machines in `late_update` and only departs when the load is secured, the lifting head has returned and the gate is clear. [Shift.Motion](Assets/Modules/Shift/Motion.lua) supplies the shared easing functions.

To experiment, change **Lifting head → Hoist → seconds** and play again. The interlock checks travel, so a slower lift still works. To make both work lights follow the gate, change their **feed** fields to **Gate socket**. Neither change requires editing the console script.

## Regenerate the assets

[NightShift.py](NightShift.py) uses the Python 3 standard library and the built Editor. The command below replaces the document, GLB and sound clips. Run it on a working copy from this directory with the Editor on PATH.

```text
python NightShift.py Editor
```
