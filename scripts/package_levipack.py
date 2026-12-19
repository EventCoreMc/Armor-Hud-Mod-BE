import argparse
import json
import re
import sys
import zipfile
from pathlib import Path

VALUE_PATTERN = re.compile(r'^\s*inline\s+constexpr\s+std::string_view\s+(Id|Name|Author|Description|Version)\s*=\s*"((?:\\.|[^"\\])*)";\s*$')
REQUIRED_VALUES = ("Id", "Name", "Author", "Description", "Version")
FOLDER_NAME_PATTERN = re.compile(r'^[A-Za-z0-9][A-Za-z0-9._-]*$')
LIBRARY_ENTRY = "libEventsArmorHud.so"
PACKAGE_PREFIX = "eah"


def parse_version(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        match = VALUE_PATTERN.match(line)
        if match:
            values[match.group(1)] = bytes(match.group(2), "utf-8").decode("unicode_escape")
    missing = [name for name in REQUIRED_VALUES if not values.get(name)]
    if missing:
        raise ValueError("Missing version metadata: " + ", ".join(missing))
    return values


def build_manifest(values: dict[str, str]) -> dict[str, object]:
    if not FOLDER_NAME_PATTERN.fullmatch(values["Id"]):
        raise ValueError(f"Mod id is not a valid folder name: {values['Id']!r}")
    return {
        "type": "preload-native",
        "name": values["Id"],
        "author": values["Author"],
        "description": values["Description"],
        "version": values["Version"],
        "entry": LIBRARY_ENTRY,
        "icon": "icon.png",
        "overwrite_files": ["icon.png", "resources/minecraft.ttf"],
        "overwrite_folders": [],
    }


def package_file_name(values: dict[str, str], minecraft_version: str) -> str:
    if not minecraft_version:
        raise ValueError("Minecraft version must not be empty")
    return f"{PACKAGE_PREFIX}-{values['Version']}-{minecraft_version}.mcmod"


def write_package(library: Path, icon: Path, font: Path, version_header: Path, minecraft_version: str, output_dir: Path) -> Path:
    if not library.is_file():
        raise FileNotFoundError(f"Library not found: {library}")
    if not icon.is_file():
        raise FileNotFoundError(f"Icon not found: {icon}")
    if not font.is_file():
        raise FileNotFoundError(f"Font not found: {font}")
    if not version_header.is_file():
        raise FileNotFoundError(f"Version header not found: {version_header}")

    values = parse_version(version_header)
    manifest = build_manifest(values)
    output = output_dir / package_file_name(values, minecraft_version)
    output_dir.mkdir(parents=True, exist_ok=True)
    if output.exists():
        output.unlink()

    manifest_bytes = (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        archive.writestr("manifest.json", manifest_bytes)
        archive.write(library, LIBRARY_ENTRY)
        archive.write(icon, "icon.png")
        archive.write(font, "resources/minecraft.ttf")

    with zipfile.ZipFile(output, "r") as archive:
        names = set(archive.namelist())
        required = {"manifest.json", LIBRARY_ENTRY, "icon.png", "resources/minecraft.ttf"}
        missing = required - names
        if missing:
            raise RuntimeError(f"Missing package entries: {sorted(missing)}")
        parsed = json.loads(archive.read("manifest.json"))
        if parsed != manifest:
            raise RuntimeError("Manifest verification failed")
        if archive.getinfo(LIBRARY_ENTRY).file_size != library.stat().st_size:
            raise RuntimeError("Library verification failed")
        if archive.getinfo("icon.png").file_size != icon.stat().st_size:
            raise RuntimeError("Icon verification failed")
        if archive.getinfo("resources/minecraft.ttf").file_size != font.stat().st_size:
            raise RuntimeError("Font verification failed")
    return output


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--library", required=True, type=Path)
    parser.add_argument("--icon", required=True, type=Path)
    parser.add_argument("--font", required=True, type=Path)
    parser.add_argument("--version-header", required=True, type=Path)
    parser.add_argument("--minecraft-version", required=True)
    parser.add_argument("--output-dir", required=True, type=Path)
    args = parser.parse_args()
    try:
        output = write_package(args.library.resolve(), args.icon.resolve(), args.font.resolve(), args.version_header.resolve(), args.minecraft_version, args.output_dir.resolve())
    except Exception as error:
        print(error, file=sys.stderr)
        return 1
    print(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
