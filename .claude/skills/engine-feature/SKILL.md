---
name: engine-feature
description: What a new engine feature needs before it is done - whether it should exist, a generic API with no game in it, a test scene of its own, checks of the unhappy paths, a switch, a debug view in the editor, docs. Use it whenever something is added to the engine or its editor, when code moves from a game into the engine, and when someone asks whether a feature is finished, in any language. Not for small fixes to what is there.
---

# Engine feature

## Before

- Does it have to exist? Look in `engine/include/engine/` and `docs/` for what does it already, and in the ADRs (`docs/adr/`) for what was decided.
- Does it belong here? The engine has what any game could use: rendering, physics, animation, sound, tools. A game's rules, content and
  names stay in the game. A tool that proved itself in a game comes here in generic form, and the game then uses it from here.
- Write down what it is measured by and the number that counts as done: ms, error against a reference, seconds to settle.
- For a method that is new here, use the `research-first` skill.

## Building it

1. The smallest case first, alone, with an answer that is known. Then the parts together. Then a real scene.
2. When a real scene fails, go back to the small one, reproduce it there and fix it there.
3. Whole, not a cut down version. If a part of the design cannot be done, say so before building around it.
4. One commit for each step that works.

The API takes values, not knowledge of who calls it: no game types, no game's variables, no paths of one project. Options go in a
struct with named fields.

## Done means

| | |
|---|---|
| **On by default** | An `SE_*` switch turns it off, to compare. It has its row in `docs/EnvironmentVariables.md`. A feature that has to be switched on is not seen |
| **A test scene of its own** | One case each, with a known answer, not a corner of a game's level. `apps/*_check` for what a program can judge, `apps/*_lab` or a sample for what a person looks at |
| **The unhappy paths** | See below |
| **Right on Vulkan** | The `vulkan-check` skill, when it draws. OpenGL is a fallback |
| **Its cost** | ms with it on and off, in a scene that uses it and in one that does not. Not used, it costs nothing |
| **Seen in the editor** | A debug view or meter goes in the *Debug* menu (`tools/editor/src/DebugViews.cpp`) with a legend of its colours, and in `docs/Editor.md` |
| **Docs** | The page of its area in `docs/`: what it does, one short example that compiles, its limits |
| **Transitions** | Levels of detail, streaming and quality changes are not seen while the camera moves |

## Unhappy paths

The main case working is half of the test. Go through the list and give each that applies its own check:

- just under and just over each threshold; zero, one, and more than the limit;
- switched off, and switched while running;
- interrupted halfway, or started twice;
- what it works on is deleted, moved or replaced meanwhile;
- a scene without what it needs: no sun, no sky, no mesh, a missing file;
- window resized or minimised; camera jumps far; scene loaded again;
- a GPU without the extension it uses.

Run each check once with the feature broken on purpose. A check that still passes is worth nothing.

## Handing over

Say what works and how to see it: the command, the scene, the menu. Then what is not covered, and the numbers. Pictures side by side when it
changes how things look.
