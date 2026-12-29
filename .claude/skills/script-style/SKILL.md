---
name: script-style
description: The look and behaviour of this repository's command-line scripts, set by scripts/build.ps1 - one line per step, a thin progress bar, short errors, full output in a log. Use it whenever you create or change a script that a person runs in a terminal (.ps1, .bat, .sh or .py that builds, runs, packs, installs, downloads, tests, bakes or converts), or when someone asks for nicer script output, a progress bar or a loading bar, in any language. Not for the engine's own log, the editor's interface or code that only other code calls.
---

# Script style

`scripts/build.ps1` is the reference. Read it before writing a script: where this page and that file
disagree, the file is right, and this page gets corrected.

## What it looks like

While it runs, the current step is one line that is drawn again in place:

```
  Monster Engine 0.3.0
  ────────────────────────────────────────────────────────────────────
  target      monster_hub              config      RelWithDebInfo
              monster_editor

  configure   ok      0:06
  build       ━━━━━━━━━━╸─────────────────   37%  0:38   assimp
```

When it ends:

```
  configure   ok      0:06
  build       ok      1:42   1043 files, 0 warnings

  build\apps\third_person_game\RelWithDebInfo\third_person_game.exe
```

When it fails:

```
  build       failed  0:38

  engine\src\graphics\Renderer.cpp:412
    C2065  'frameCount': undeclared identifier

  1 error   full log: build\build.log
```

## Layout

- Everything starts two spaces in. One blank line separates the header, the steps and the result.
- Header: `Monster Engine` and the version from `ENGINE_VERSION`, a rule of 68 cells, then what this run
  works on as label and value. Values start in the same column as the `ok` of the steps.
- What is being made (`target`) is on the left, one per line. Its setting (`config`) is on the right, at
  least 4 spaces away, or below when the window is too narrow.
- The header has only what the person chose or needs to recognise the run. A label must be clear to
  someone who does not know how the engine is built.
- A step is one lowercase word of up to 10 letters: `configure`, `build`, `pack`, `copy`.
- A finished step says `ok` or `failed`, its time as `m:ss`, and at most one short fact, dim.
- The last thing printed is what the person needs next: the path of what was made, or the errors and
  the path of the log.
- Paths are relative to the repository when they are inside it.

## Colour

| Colour | Only for |
|--------|----------|
| Green | the word `ok` |
| Red | the word `failed` and the error code, or a one-line reason why the script cannot start |
| Cyan | what is being made: the targets in the header |
| Dim | secondary text: the version, the labels, the rule, the detail, the empty part of the bar |
| Bold | the name in the header |

Values such as the configuration and the filled part of the bar have the terminal's own text colour. No
banners, frames of `=`, `[OK]` tags,
`STEP 1/5` counters, emoji or other colours.

## Bar

- 28 cells: `━` filled, `╸` for a half cell at the tip, `─` dim for the rest. Redrawn every 33 ms.
- It shows work that was measured: files compiled, bytes copied, lines against the log of the run
  before. Never a timer that pretends to be progress. When nothing can be measured, show the step and its
  time without a bar.
- It never goes back, and stays at 99% until the step has really ended.
- The text on its right is what is being worked on now, cut to the window's width.
- In a window too narrow for the bar, only the percentage and the time are shown.

## Behaviour

- The full output of the tools goes to a log file in the output folder. The terminal gets the summary.
- An error shows where it happened, its code and its message, once each, 20 at most. If the step failed
  and no error was recognised, print the last 15 lines of the log.
- The exit code is 0 on success and not 0 on failure, also through a `.bat` that calls the script.
- Output that is redirected has no bar and no cursor movement: one line per finished step.
- Ctrl+C stops the programs the script started and gives the cursor back (`try` / `finally`).
- A missing program is said in one line, with how to install it when that is one command.
- Do not wait for a key. The exception is a `.bat` meant to be opened from Explorer, whose window
  would close with the message in it.
- All text is in English.

## Writing one

1. A new Windows script is PowerShell 7: `#requires -Version 7.0`, a comment at the top with what it does
   and one to three example calls, then `param(...)` with defaults that work without arguments.
2. A `.bat` holds no logic of its own. It checks that `pwsh` exists and calls the `.ps1`, as
   `scripts/build.bat` does. To build, call `build.ps1` instead of running CMake again.
3. The drawing functions are `Write-Header`, `Format-Time`, `Format-Bar`, `Write-Live`, `Write-Done`, `Format-Path`,
   `Format-Count` and `Write-Errors`, now inside `build.ps1`. Do not copy them. The first script besides
   `build.ps1` that needs them moves them, with the constants they use, to `scripts/console.ps1`, which
   both load with `. "$PSScriptRoot\console.ps1"`.
4. In a `.sh` or `.py`, keep the same layout, colours, bar and behaviour.

PowerShell traps that already cost a bug here:

- `[math]::Clamp($part, 0, 1)` picks the integer version and rounds 0.28 to 0: the bar stays empty.
  Write `0.0, 1.0`.
- `Select-String $file -SimpleMatch "text"` takes the text as a path. Name them: `-Path`, `-Pattern`.
- Set `[Console]::OutputEncoding` to UTF-8, or the bar's characters come out wrong.
- MSBuild keeps processes alive that hold the output open, and the script never sees its end. Set
  `MSBUILDDISABLENODEREUSE=1` for the program you start.

## Before saying it is done

Run it and look at the output in each case:

- success, and a second run with nothing left to do;
- each step failing: right message, exit code not 0;
- output redirected to a file: no bar, no `\r`;
- a window under 58 columns;
- Ctrl+C in the middle: nothing the script started is still running.

Use a small throwaway project for the failures when the real one takes long to build.
