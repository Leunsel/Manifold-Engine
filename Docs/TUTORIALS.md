# Tutorials

Two programs to practise on. They lie next to `Manifold-Engine.exe` and start from its Help menu:

| Program | Teaches |
| --- | --- |
| `Manifold-Tutorial.exe` | one technique per step: scanning, code finding, pointers, code injection, shared code |
| `Manifold-Tutorial-Game.exe` | the same techniques in three small levels that cannot be won fairly |

Both are 64-bit. `Tutorials/Common` holds what they share, `Tutorials/Basics` and `Tutorials/Game` the programs.

## What may be changed and what may not

The learner may change everything a task is about: its values, its pointers, its code. The records of the tutorial itself are not part of any task: which step is open, what is done of it, whether Next works. These rules keep a learner at the task:

1. **No progress in memory.** The place in the tutorial is a number that exists only as a seal (`Ledger`). A step counter, a "solved" flag, a count of passed rounds or the state of a button is never stored. Such a value either follows from the task at the moment of the click, or it is a place of the ledger.
2. **A button is not a check.** Whether Next is grey is drawn from the state of the task. The click looks at the task again, whatever the button looked like.
3. **The check watches the work, not the result**, wherever the result alone could be typed in. Code that must change is called several times with fresh random values. A pointer must hold through moves the program makes itself.
4. **Code outside the task counts.** The seal covers the program's code and constants, and it is looked at when a check begins and when its result is noted. A jump of a check that is patched at one of these moments stops the progress until the code is whole again. The learner's code is marked `TASK_CODE` and lies in a section of its own, which may be changed. It is called through `Task<...>::Call`, which gives every register that a function has to keep its old value back: what the changed code leaves in one of them means nothing to the check.
5. **Nothing punishes.** When the seal does not fit, the task stays on the screen, a line says what is wrong, and undoing the change is enough to go on.

What this does not stop: someone who takes the ledger apart and calls it, or rebuilds the seal. Code of the learner that does not return to where it was called but to another place in the rules does the same: it can ask the ledger for any step. It can also write to the stack of the check. A hardware breakpoint that changes RIP on a check leaves the code as it is, so the seal does not see it, and neither does it see a thread that patches a jump only while the check runs. All of that starts with finding the right place in the checks, which is more work than the tutorial. A program that stands still can also be searched. The blocks that steps 5 and 7 of the basic tutorial make lie where nothing else does: with the program paused after every move, a scan between two addresses finds the few new numbers, and all of them can be set to 5000 without the pointer. A program can not keep anything from the person who controls its memory.

## Without a window

`--headless` reads commands from stdin and answers each with one line; `tick <milliseconds>` lets time pass and nothing moves otherwise. A command does what a click or a key does and goes through the same checks, so it opens no way around them. The suites `tutorial-basics` and `tutorial-game` use it: they solve every step with the engine as a learner would, and they try the shortcuts that must not work.
