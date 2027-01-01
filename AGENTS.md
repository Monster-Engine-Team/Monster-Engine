# Agent notes

Rules the code does not show. Build steps and folder layout are in `README.md`; how the engine
works is in `docs/` (the wiki).

## Language

- Everything in this repository is in English: code, identifiers, comments, docs, scripts, log and
  error messages, commit messages, branch names.
- Text in another language that you come across gets translated in the same change.
- The one exception: the translations of the editor's guide, `tools/editor/guide/<language>.md`. They
  follow `en.md`: change them in the same commit.

## Writing

- No mention of AI tools, assistants or model names in tracked files, commits or pull requests.
- Commit messages: imperative subject of about 70 characters at most, no trailers. A body only
  when it adds something, two or three lines.
- Docs stay short: one simple example per idea, and they match the current code.

## Build

- On Windows, build with `scripts\build.ps1 [-Target <name>] [-Config <config>]`: it picks the toolset,
  and the full output is in `configure.log` and `build.log` of the build folder.
- The hub and the editor: `scripts\build_hub.bat`. It builds both into `build\dll` with the engine as a
  DLL (`-Shared`), which the editor needs to load a game's code. The hub is then
  `build\dll\tools\editor\RelWithDebInfo\monster_hub.exe`.
- Windows needs the MSVC 14.44 toolset (`-T v143,version=14.44`): the Vulkan SDK's glslang links
  against its STL. With an older toolset the Vulkan backend is left out.
- The Vulkan backend is built when `VULKAN_SDK` is set, and is the default at run time.
  `SE_GFX=gl` runs on OpenGL.
- `engine/CMakeLists.txt` globs `src/*.cpp`: re-run CMake after adding or removing a source file.
- MSVC builds the engine with `/we4099`. A forward declaration uses the same keyword (`class` or
  `struct`) as the definition, or the build fails.
- Apps copy `assets/` (shaders included) next to the binary at build time. After editing a shader,
  rebuild or copy it by hand.
- CI (`.github/workflows/ci.yml`) builds on Windows (MSVC) and Linux (Ninja).

## Scripts

- A script that a person runs in a terminal looks and behaves like `scripts/build.ps1`: one line per
  step, a thin progress bar, short errors, the full output in a log. Before writing or changing one, read
  the `script-style` skill (`SKILL.md` in the folder of that name).
- A `.bat` holds no logic: it calls the `.ps1`.

## Code

- Namespace `se`. A header in `engine/include/engine/<area>/` has its source in
  `engine/src/<area>/` under the same path.
- glm is included as `<glm.hpp>` and `<gtc/quaternion.hpp>`, not `<glm/...>`.
- Format with `.clang-format` (4 spaces, 150 columns).
- `engine/third_party/` is vendored code. Change it only to fix the build, and say so in the
  commit.
- A new `SE_` environment variable gets a row in `docs/EnvironmentVariables.md`.
- A debug view, meter or any other way to look inside the renderer is not done until the editor has it too: in the
  viewport's *Debug* menu (`tools/editor/src/DebugViews.cpp`), with a legend of its colours and a row in `docs/Editor.md`.
- Only engine code lives here. A game uses the engine as a library from its own repository.

## Ways of working

Read the skill (`SKILL.md` in the folder of that name) before the work it is about:

- `frame-cost`: what a frame costs, and making it cheaper.
- `render-fault`: a wrong picture.
- `light-truth`: whether light and colour are right.
- `vulkan-check`: whether a change draws right on Vulkan, the backend that counts.
- `engine-feature`: what a new feature needs before it is done.
- `research-first`: a new method, or a value from the real world.
- `material-variation`: creating, importing or changing any material. Check for visible repetition, mapping, texture density and seams before delivery.

## Models

- `assets/models/sponza/` is not in the repository and must never be committed: Crytek's licence.
  `sponza_sample` needs it: download `Models/Sponza` from
  https://github.com/KhronosGroup/glTF-Sample-Assets into that folder and build again. Without it
  the sample opens empty and its panel says so.
- `assets/models/bodykun/` (CC0) is in the repository; `crowd_sample` runs from a fresh clone.
- A new model is committed only when its licence allows it, with a `LICENSE.txt` beside it.

## Docs and wiki

- `docs/` is the source of the GitHub wiki. `docs/planning/` (plans, todo lists),
  `docs/notes/` (studies, reports) and `docs/adr/` are not published.
- C++ examples in `docs/` must compile against the current headers. Change the page in the same
  commit as the API it shows.
- Pictures of the pages are in `docs/images/`, and are published with them. No personal folder or
  name in them: use a project such as `C:/Games/MyGame`.
- Publish:
  ```powershell
  git clone git@github.com:Monster-Engine-Team/Monster-Engine.wiki.git ..\wiki
  python scripts/publish_wiki.py --out ..\wiki          # write the pages, check them
  python scripts/publish_wiki.py --out ..\wiki --push   # write, commit, push
  ```

## Git

- `dev` is the working branch. Feature work goes on its own branch and merges into `dev`.
- Push only when the owner asks.
