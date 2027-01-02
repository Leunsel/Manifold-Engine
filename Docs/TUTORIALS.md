# Tutorials

Two programs to practise on. They lie next to `Manifold-Engine.exe` and start from its Help menu:

| Program | Teaches |
| --- | --- |
| `Manifold-Tutorial.exe` | one technique per step: scanning, code finding, pointers, code injection, shared code |
| `Manifold-Tutorial-Game.exe` | the same techniques and harder ones in six small levels that cannot be won fairly |

Both are 64-bit. `Tutorials/Common` holds what they share, `Tutorials/Basics` and `Tutorials/Game` the programs.

## What may be changed and what may not

The learner may change everything a task is about: its values, its pointers, its code. The records of the tutorial itself are not part of any task: which step is open, what is done of it, whether Next works. These rules keep a learner at the task:

1. **No progress in memory.** The place in the tutorial is a number that exists only as a seal (`Ledger`). A step counter, a "solved" flag, a count of passed rounds or the state of a button is never stored. Such a value either follows from the task at the moment of the click, or it is a place of the ledger.
2. **A button is not a check.** Whether Next is grey is drawn from the state of the task. The click looks at the task again, whatever the button looked like.
3. **The check watches the work, not the result**, wherever the result alone could be typed in. Code that must change is called several times with fresh random values. A pointer must hold through moves the program makes itself.
4. **Code outside the task counts.** The seal covers the program's code and constants, and it is looked at when a check begins and when its result is noted. A jump of a check that is patched at one of these moments stops the progress until the code is whole again. The learner's code is marked `TASK_CODE` and lies in a section of its own, which may be changed. It is called through `Task<...>::Call`, which gives every register that a function has to keep its old value back: what the changed code leaves in one of them means nothing to the check.
5. **Nothing punishes.** When the seal does not fit, the task stays on the screen, a line says what is wrong, and undoing the change is enough to go on.

What this does not stop: someone who takes the ledger apart and calls it, or rebuilds the seal. Code of the learner that does not return to where it was called but to another place in the rules does the same: it can ask the ledger for any step. It can also write to the stack of the check. A hardware breakpoint that changes RIP on a check leaves the code as it is, so the seal does not see it, and neither does it see a thread that patches a jump only while the check runs. All of that starts with finding the right place in the checks, which is more work than the tutorial. A program that stands still can also be searched, and a scan finds the few new numbers of steps 5 and 7 of the basic tutorial after every move. Seven of the eight are not the learner's and have to stay as they are, so which one to change is still the question that the pointer answers. A program can not keep anything from the person who controls its memory.

## The levels of the game

| Level | Why playing well is not enough | Ways through |
| --- | --- | --- |
| 1 Out of Shells | a magazine never empties the target | freeze the shells, or the code that takes one does nothing |
| 2 The Locked Door | the last platform is higher than any jump | another place, a stronger jump, guards who do nothing |
| 3 Two Against One | an angry hit takes all health at once, sooner than a frozen value is written back | the damage looks at who is hit |
| 4 The Scrambled Shield | the shield is whole again before the next shot | write number xor key, or make the shield small before the xor |
| 5 The Hive | only a hit that finds all five down counts, and after every hit and every second they lie elsewhere | a script goes round the ring, or five pointers along it |
| 6 The Watchful Owl | every shot of yours is answered with one at you and one at your friend, each deadly | stop the owl, then the damage looks for the third side too |

What a level relies on must not be a value the learner can hold still:

- **Level 4:** whether the king mends his shield is a place of the ledger. His pause frozen at 0 ends the mending at once, frozen higher it lets no shot through.
- **Level 5:** whether all are down is asked at the moment of a hit and nowhere kept. The ring has to lead through five different bugs and back, or the level starts again.
- **Level 6:** the bugs have no pause that could be frozen, your own shot brings the answer. The owl is the learner's code like the damage is, so she may be changed. The comparison is hers, putting the code back is a rule.

In all three, values alone can win too, in level 6 for example by taking the shots of the bugs out of the air. That takes more steps than the intended way.

## Without a window

`--headless` reads commands from stdin and answers each with one line; `tick <milliseconds>` lets time pass and nothing moves otherwise. A command does what a click or a key does and goes through the same checks, so it opens no way around them. The suites `tutorial-basics` and `tutorial-game` use it: they solve every step with the engine as a learner would, and they try the shortcuts that must not work.
