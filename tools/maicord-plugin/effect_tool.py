"""Shared helpers of the effect tool (maicord_plugin.py effect new|build|preview and mcfx_tool.py): names, the
include folder that holds the background effect header, and the Developer Mode folders MaiCord watches.

Python 3.9 or newer, standard library only.
"""

from __future__ import annotations

import os
import re
import shutil
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SLUG_MAX = 40
VERSION = re.compile(r"(0|[1-9][0-9]{0,2})(\.(0|[1-9][0-9]{0,2})){2}")  # MAJOR.MINOR.PATCH, each 0 to 999
# The background effect shader header, relative to an include folder.
BACKGROUND_HEADER = Path("maicord") / "render" / "effects" / "background.hlsli"


class ToolError(Exception):
    """A problem to report in one line, without a traceback."""


def say(text: str = "") -> None:
    print(text, flush=True)


def write_text(path: Path, text: str) -> None:
    path.write_text(text, encoding="utf-8", newline="\n")


# ---- names -----------------------------------------------------------------------------------------
def slug_valid(text: str) -> bool:
    return bool(re.fullmatch(r"[a-z0-9][a-z0-9-]*", text)) and len(text) <= SLUG_MAX


def slugify(name: str) -> str:
    slug = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")[:SLUG_MAX].strip("-")
    if not slug_valid(slug):
        raise ToolError(f"cannot make a slug (lower-case letters, digits and '-') from {name!r}")
    return slug


def display_name(name: str) -> str:
    """What the user typed when it has a space or capital, else the slug in title case ('soft-rain' -> 'Soft Rain')."""
    text = name.strip()
    if not text or len(text.encode("utf-8")) > 64 or any(ord(c) < 32 or c in '"\\' for c in text):
        raise ToolError("the name must be 1 to 64 bytes without quotes, backslashes or control characters")
    return text if re.search(r"[\sA-Z]", text) else " ".join(word.capitalize() for word in re.split(r"[-_]+", text))


def folder_slug(directory: Path) -> str:
    return re.sub(r"[^a-z0-9-]+", "-", directory.name.lower()).strip("-")[:SLUG_MAX].strip("-")


# ---- the include folder and the folders MaiCord reads ---------------------------------------------
def include_root(explicit: str | None = None) -> Path:
    """The include/ directory that holds maicord/render/effects/background.hlsli: the named one (a folder that
    holds include/ works too), else this repository's include/."""
    def valid(path: Path) -> Path | None:
        for root in (path, path / "include"):
            if (root / BACKGROUND_HEADER).is_file():
                return root.resolve()
        return None

    if explicit:
        found = valid(Path(explicit))
        if not found:
            raise ToolError(f"{explicit} has no {BACKGROUND_HEADER.as_posix()} (use --include <a folder with include/maicord>)")
        return found
    found = valid(HERE.parent.parent)
    if found:
        return found
    raise ToolError(f"the include folder with {BACKGROUND_HEADER.as_posix()} was not found (use --include)")


def local_app_data() -> Path:
    base = os.environ.get("LOCALAPPDATA")
    if not base:
        raise ToolError("LOCALAPPDATA is not set")
    return Path(base)


def data_home() -> Path:
    """MaiCord's data folder on this system: %LOCALAPPDATA%\\MaiCord on Windows, $XDG_DATA_HOME/maicord (else
    ~/.local/share/maicord) on Linux."""
    if os.name == "nt":
        return local_app_data() / "MaiCord"
    base = os.environ.get("XDG_DATA_HOME")
    return Path(base if base and os.path.isabs(base) else Path.home() / ".local" / "share") / "maicord"


def dev_folder(explicit: str | None = None) -> Path:
    """Where Developer Mode watches installed effects: effects\\dev under the data folder, or the override."""
    if explicit:
        return Path(explicit)
    if os.environ.get("MAICORD_EFFECT_DEV"):
        return Path(os.environ["MAICORD_EFFECT_DEV"])
    return data_home() / "effects" / "dev"


def deploy(package: Path, folder: Path) -> None:
    """Copies package into folder (atomically, so the watcher never sees half a file) unless it is there, and says which."""
    folder.mkdir(parents=True, exist_ok=True)
    target = folder / package.name
    copied = not (target.is_file() and target.read_bytes() == package.read_bytes())
    if copied:
        partial = folder / (package.name + ".part")
        shutil.copyfile(package, partial)
        os.replace(partial, target)
    say(f"{package.name}: {'copied' if copied else 'unchanged'} in {folder}" + (" (MaiCord reloads it)" if copied else ""))


def watch(files, step, interval: float = 0.4) -> None:
    """Calls step() whenever the newest of files() changes (polling mtimes) until Ctrl+C; a ToolError is printed and
    the watch goes on, as the next save may fix it."""
    def stamp():
        return max((p.stat().st_mtime_ns for p in files() if p.is_file()), default=0)

    seen = stamp()
    try:
        while True:
            time.sleep(interval)
            if stamp() != seen:
                time.sleep(interval)  # let the editor finish writing
                seen = stamp()
                try:
                    step()
                except ToolError as error:
                    say(str(error))
    except KeyboardInterrupt:
        pass
