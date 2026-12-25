"""Publish docs/ to the GitHub wiki (Monster-Engine.wiki.git).

docs/ stays the source; the wiki is rebuilt from it on every run:
  - docs/Wiki.md becomes Home.md;
  - every other page keeps its file name with the words split (GettingStarted.md ->
    Getting-Started, shown as "Getting Started"), and gets its folder in front when the
    name is used twice (ecs/Overview.md -> ECS-Overview): the wiki has one flat namespace;
  - links between pages are rewritten to page names, links to other repository files
    point at the file on GitHub;
  - pictures inside docs/ that a page shows are copied to the wiki;
  - _Sidebar.md lists the pages by folder, _Footer.md says where to edit.
docs/planning/ (plans, todo lists), docs/notes/ (studies, reports) and docs/adr/ are left out.

Usage:
  python scripts/publish_wiki.py --out <wiki checkout>            # write only
  python scripts/publish_wiki.py --out <wiki checkout> --push     # write, commit, push
"""

import argparse
import os
import posixpath
import re
import shutil
import subprocess
import sys

REPO_URL = "https://github.com/Monster-Engine-Team/Monster-Engine"
BRANCH = "dev"
SKIP_DIRS = {"planning", "notes", "adr"}
FOLDER_TITLES = {
    "core": "Core",
    "ecs": "ECS",
    "renderer": "Renderer",
    "systems": "Systems",
}
# Top-level pages listed first in the sidebar, in this order; the rest follow by name.
FIRST = ["GettingStarted.md", "FirstGame.md", "Editor.md", "Architecture.md"]
# Inline links [text](target) and images ![alt](target); the target has no spaces or brackets.
LINK = re.compile(r"(!?\[[^\]]*\]\()([^)\s]+)(\))")
FENCE = re.compile(r"^\s*(```|~~~)")


def run(cmd, cwd):
    return subprocess.run(cmd, cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def collect(docs):
    pages = []
    for root, dirs, files in os.walk(docs):
        rel_root = os.path.relpath(root, docs).replace("\\", "/")
        top = rel_root.split("/")[0]
        if top in SKIP_DIRS:
            continue
        for f in files:
            if f.endswith(".md"):
                pages.append(f if rel_root == "." else f"{rel_root}/{f}")
    return sorted(pages)


def words(name):
    """GettingStarted -> Getting-Started; the wiki shows hyphens as spaces."""
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "-", name).replace("_", "-")


def page_names(pages):
    count = {}
    for p in pages:
        count[posixpath.basename(p)] = count.get(posixpath.basename(p), 0) + 1
    names = {}
    for p in pages:
        if p == "Wiki.md":
            names[p] = "Home"
            continue
        base = words(posixpath.splitext(posixpath.basename(p))[0])
        folder = posixpath.dirname(p)
        if count[posixpath.basename(p)] > 1 and folder:
            prefix = "-".join(FOLDER_TITLES.get(part, part.title()) for part in folder.split("/"))
            base = f"{prefix}-{base}"
        names[p] = base
    return names


def rewrite(text, page, names, repo_root, docs_rel, broken, pictures):
    out, in_fence = [], False
    for line in text.split("\n"):
        if FENCE.match(line):
            in_fence = not in_fence
            out.append(line)
            continue
        if in_fence:
            out.append(line)
            continue
        # Leave inline code alone: split on backticks, rewrite the even parts only.
        parts = line.split("`")
        for i in range(0, len(parts), 2):
            parts[i] = LINK.sub(lambda m: fix(m, page, names, repo_root, docs_rel, broken, pictures), parts[i])
        out.append("`".join(parts))
    return "\n".join(out)


def fix(m, page, names, repo_root, docs_rel, broken, pictures):
    head, target, tail = m.groups()
    if re.match(r"^[a-z]+:", target) or target.startswith("#"):
        return m.group(0)
    path, _, anchor = target.partition("#")
    anchor = f"#{anchor}" if anchor else ""
    resolved = posixpath.normpath(posixpath.join(posixpath.dirname(page), path))
    if resolved in names:
        return f"{head}{names[resolved]}{anchor}{tail}"
    in_repo = posixpath.normpath(posixpath.join(docs_rel, resolved))
    if not in_repo.startswith("..") and os.path.exists(os.path.join(repo_root, in_repo)):
        if head.startswith("!") and not resolved.startswith(".."):
            # A whole address: the one of Home has no folder for a relative link to start from.
            pictures.add(resolved)
            return f"{head}{REPO_URL}/wiki/{resolved}{tail}"
        kind = "raw" if head.startswith("!") else "blob"
        url = f"{REPO_URL}/{kind}/{BRANCH}/{in_repo}"
        return f"{head}{url}{anchor}{tail}"
    broken.append((page, target))
    return m.group(0)


def heading(text):
    """The page's leading '# Title', or None."""
    first = text.split("\n", 1)[0].rstrip("\r")
    return first[2:].strip() if first.startswith("# ") else None


def same_title(a, b):
    return a.replace("-", " ").lower() == b.replace("-", " ").lower()


def sidebar(pages, names, titles):
    groups = {}
    for p in pages:
        folder = posixpath.dirname(p)
        groups.setdefault(folder, []).append(p)
    lines = ["**[Home](Home)**", ""]
    top = sorted(groups.get("", []), key=lambda p: (FIRST.index(p) if p in FIRST else len(FIRST), p.lower()))
    for p in top:
        if p != "Wiki.md":
            lines.append(f"- [{titles.get(p) or names[p].replace('-', ' ')}]({names[p]})")
    for folder in sorted(k for k in groups if k):
        lines += ["", f"**{FOLDER_TITLES.get(folder, folder.title())}**", ""]
        items = sorted(groups[folder], key=lambda p: (not p.endswith("/Overview.md"), p.lower()))
        for p in items:
            title = titles.get(p) or words(posixpath.splitext(posixpath.basename(p))[0]).replace("-", " ")
            lines.append(f"- [{title}]({names[p]})")
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="a clone of Monster-Engine.wiki.git")
    ap.add_argument("--push", action="store_true")
    args = ap.parse_args()

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    docs = os.path.join(repo_root, "docs")
    out = os.path.abspath(args.out)
    if not os.path.isdir(os.path.join(out, ".git")):
        sys.exit(f"{out} is not a git checkout of the wiki")

    pages = collect(docs)
    names = page_names(pages)
    commit = run(["git", "rev-parse", "--short", "HEAD"], repo_root)

    # The wiki holds only what docs/ makes: drop the pages a previous run wrote.
    for f in os.listdir(out):
        if f.endswith(".md"):
            os.remove(os.path.join(out, f))
    shutil.rmtree(os.path.join(out, "images"), ignore_errors=True)

    broken, titles, pictures = [], {}, set()
    for p in pages:
        with open(os.path.join(docs, p), encoding="utf-8") as fh:
            text = fh.read()
        titles[p] = heading(text)
        # GitHub shows the page name as the title: drop a first heading that only repeats it.
        if titles[p] and same_title(titles[p], names[p]):
            text = text.split("\n", 1)[1].lstrip("\r\n") if "\n" in text else ""
        text = rewrite(text, p, names, repo_root, "docs", broken, pictures)
        with open(os.path.join(out, names[p] + ".md"), "w", encoding="utf-8", newline="") as fh:
            fh.write(text)
    for picture in pictures:
        target = os.path.join(out, picture)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copyfile(os.path.join(docs, picture), target)
    with open(os.path.join(out, "_Sidebar.md"), "w", encoding="utf-8", newline="") as fh:
        fh.write(sidebar(pages, names, titles))
    with open(os.path.join(out, "_Footer.md"), "w", encoding="utf-8", newline="") as fh:
        fh.write(f"Generated from [`docs/`]({REPO_URL}/tree/{BRANCH}/docs) at {commit}. "
                 f"Edit the files there; changes made here are overwritten.\n")

    print(f"{len(pages)} pages and {len(pictures)} pictures written to {out}")
    for page, target in broken:
        print(f"  broken link in {page}: {target}")

    if args.push:
        run(["git", "add", "-A"], out)
        if run(["git", "status", "--porcelain"], out):
            run(["git", "commit", "-q", "-m", f"Sync from docs/ at {commit}"], out)
            run(["git", "push", "-q", "origin", "HEAD"], out)
            print("pushed")
        else:
            print("nothing changed")


if __name__ == "__main__":
    main()
