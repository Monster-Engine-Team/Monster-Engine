# Agent notes

Rules the code does not show. Build steps and folder layout are in `README.md`; how the engine
works is in `docs/` (the wiki).

## Language

- Everything in this repository is in English: code, identifiers, comments, docs, scripts, log and
  error messages, commit messages, branch names.
- Text in another language that you come across gets translated in the same change.

## Writing

- No mention of AI tools, assistants or model names in tracked files, commits or pull requests.
- Commit messages: imperative subject of about 70 characters at most, no trailers. A body only
  when it adds something, two or three lines.
- Docs stay short: one simple example per idea, and they match the current code.

## Build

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

## Code

- Namespace `se`. A header in `engine/include/engine/<area>/` has its source in
  `engine/src/<area>/` under the same path.
- glm is included as `<glm.hpp>` and `<gtc/quaternion.hpp>`, not `<glm/...>`.
- Format with `.clang-format` (4 spaces, 150 columns).
- `engine/third_party/` is vendored code. Change it only to fix the build, and say so in the
  commit.
- A new `SE_` environment variable gets a row in `docs/EnvironmentVariables.md`.
- Only engine code lives here. A game uses the engine as a library from its own repository.

## Docs and wiki

- `docs/` is the source of the GitHub wiki. `docs/planning/` (plans, todo lists),
  `docs/notes/` (studies, reports) and `docs/adr/` are not published.
- C++ examples in `docs/` must compile against the current headers. Change the page in the same
  commit as the API it shows.
- Publish:
  ```powershell
  git clone git@github.com:Monster-Engine-Team/Monster-Engine.wiki.git ..\wiki
  python scripts/publish_wiki.py --out ..\wiki          # write the pages, check them
  python scripts/publish_wiki.py --out ..\wiki --push   # write, commit, push
  ```

## Git

- `dev` is the working branch. Feature work goes on its own branch and merges into `dev`.
- Push only when the owner asks.
