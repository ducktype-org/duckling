#!/usr/bin/env python3
# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""Doxygen input filter that nests Markdown pages in the sidebar.

The source `.md` files stay plain Markdown, so they read well on GitHub and in an IDE preview.
A link that should make its target a child page is marked with an HTML comment, which Markdown
viewers hide:

    * [Printer](./printer/readme.md) <!-- subpage -->

Doxygen runs this script on every `.md` file (`FILTER_PATTERNS`) and reads the result from stdout:
- a marked link becomes `\\subpage <label> "<text>"`;
- a marked target gets a label on its leading `# Title` heading, unless it already has one;
- a `readme.md` that is a parent or a marked target becomes a page: its leading `# Title` heading
  becomes `@page <label> <Title>`. Otherwise Doxygen keeps it as directory documentation, where
  `\\subpage` does not work.

The output has the same number of lines as the input, so Doxygen warnings keep their line numbers.
"""

import os
import re
import sys
from functools import cache
from pathlib import Path

# dev/docs/config/doxygen-ext/md_subpages.py -> dev/
DEV_ROOT = Path(__file__).resolve().parents[3]

SUBPAGE_LINK = re.compile(
    r"\[([^\]]+)\]\(([^)\s#]+\.md)\)\s*<!--\s*subpage\s*-->", re.IGNORECASE
)
PAGE_COMMAND = re.compile(r"^[@\\]page\s+(\S+)")
LEVEL1_HEADING = re.compile(r"^#\s+(.*?)\s*$")
HEADING_LABEL = re.compile(r"\s*\{#([\w-]+)\}$")
CODE_FENCE = re.compile(r"^\s*(```|~~~)")


def is_pruned(dir_name: str) -> bool:
    """Directories Doxygen never reads (see EXCLUDE_PATTERNS), skipped when scanning."""
    return (
        dir_name.startswith(".")
        or "build" in dir_name
        or dir_name in ("node_modules", "target")
    )


def read_lines(path: Path) -> list[str]:
    """Lines of a file, line endings kept."""
    return (
        path.read_bytes()
        .decode("utf-8", errors="surrogateescape")
        .splitlines(keepends=True)
    )


def first_content_line(lines: list[str]) -> int | None:
    """Index of the first non-blank line, or None for an empty file."""
    return next((i for i, line in enumerate(lines) if line.strip()), None)


@cache
def label_of(path: Path) -> str:
    """Label of a page: its `@page`/`{#label}` label, otherwise one derived from its path."""
    lines = read_lines(path)
    first = first_content_line(lines)
    if first is not None:
        line = lines[first].strip()
        if match := PAGE_COMMAND.match(line):
            return match.group(1)
        if LEVEL1_HEADING.match(line) and (match := HEADING_LABEL.search(line)):
            return match.group(1)
    relative = path.relative_to(DEV_ROOT) if path.is_relative_to(DEV_ROOT) else path
    return (
        "md-"
        + re.sub(r"[^A-Za-z0-9]+", "-", str(relative.with_suffix("")))
        .strip("-")
        .lower()
    )


def text_lines(lines: list[str]):
    """Yields (index, line) for the lines outside fenced code blocks."""
    fence = None
    for i, line in enumerate(lines):
        if match := CODE_FENCE.match(line):
            if fence is None:
                fence = match.group(1)
            elif fence == match.group(1):
                fence = None
            continue
        if fence is None:
            yield i, line


def marked_links(line: str) -> list[re.Match]:
    """The marked links in a line, except the ones inside `inline code`."""
    if "subpage" not in line:
        return []
    return [
        m for m in SUBPAGE_LINK.finditer(line) if line[: m.start()].count("`") % 2 == 0
    ]


def resolve_target(source: Path, link: str) -> Path:
    """Absolute path of a link target, relative to the file containing the link."""
    return (source.parent / link).resolve()


def collect_targets() -> set[Path]:
    """Every file a marked link points at, over the whole documentation tree."""
    targets = set()
    for root, dirs, files in os.walk(DEV_ROOT):
        dirs[:] = [d for d in dirs if not is_pruned(d)]
        for name in files:
            if not name.endswith(".md"):
                continue
            path = Path(root, name)
            lines = read_lines(path)
            for _, line in text_lines(lines):
                for match in marked_links(line):
                    targets.add(resolve_target(path, match.group(2)))
    return targets


def filter_markdown(path: Path) -> str:
    """The file's text as Doxygen should see it."""
    lines = read_lines(path)
    is_parent = False

    for i, line in list(text_lines(lines)):
        # Right to left, so the earlier match offsets stay valid.
        for match in reversed(marked_links(line)):
            target = resolve_target(path, match.group(2))
            if not target.is_file():
                print(
                    f"{path}:{i + 1}: warning: subpage target {match.group(2)} not found",
                    file=sys.stderr,
                )
                continue
            is_parent = True
            text = match.group(1).replace('"', "'")
            subpage = f'\\subpage {label_of(target)} "{text}"'
            line = line[: match.start()] + subpage + line[match.end() :]
        lines[i] = line

    first = first_content_line(lines)
    if first is None:
        return "".join(lines)
    heading = LEVEL1_HEADING.match(lines[first].rstrip("\r\n"))
    if heading is None:
        return "".join(lines)

    is_readme = path.name.lower() == "readme.md"
    # A readme parent must be a page for its \subpage lines to work; any target needs a label.
    if not (is_readme and is_parent) and path.resolve() not in collect_targets():
        return "".join(lines)

    newline = lines[first][len(lines[first].rstrip("\r\n")) :]
    title = HEADING_LABEL.sub("", heading.group(1))
    if is_readme:
        lines[first] = f"@page {label_of(path.resolve())} {title}{newline}"
    elif not HEADING_LABEL.search(heading.group(1)):
        lines[first] = f"# {title} {{#{label_of(path.resolve())}}}{newline}"
    return "".join(lines)


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <file.md>", file=sys.stderr)
        return 2
    sys.stdout.buffer.write(
        filter_markdown(Path(sys.argv[1])).encode("utf-8", errors="surrogateescape")
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
