# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""Translation of a `quackconfig.yaml`-like manifest into a registry manifest."""

from __future__ import annotations

import copy
import textwrap
from typing import Any, Mapping, Sequence

import yaml

from ..errors import RegistryServerError

# Off by default: the manifest is trusted, unknown keys are ignored and value
# types are not checked. Set it to `True` to make unknown keys and wrongly
# typed values raise `RegistryServerError`, naming the field:
#     import registry_server.builder.manifest
#     registry_server.builder.manifest.CHECK_INPUT = True
CHECK_INPUT = False

# In a manifest, this text is replaced by the URL of the running server,
# which is not known before the server starts.
REGISTRY_URL_PLACEHOLDER = "@{registry_url}"

# Every key a package manifest (`quackconfig.yaml`) may have, per section.
_MANIFEST_KEYS = ("metadata", "dependencies", "features", "profiles")
_METADATA_KEYS = ("name", "version", "authors", "license", "description", "external-libs",
                  "external-lib-paths")
_DEPENDENCY_KEYS = ("version", "source", "features", "pinned", "conditions")
_SOURCE_KEYS = ("registry-url", "name", "path", "git-url", "tag", "commit", "branch")
_CONDITION_KEYS = ("package-features",)
_PROFILE_KEYS = ("opt-level", "dvm-bytecode", "incremental", "c-std", "inherits")
# `opt-level` of a manifest -> the registry's name for it.
_OPT_LEVELS = {"0": "zero", "1": "one", "2": "two", "3": "three", "s": "s", "S": "s", "z": "z",
               "Z": "z"}


def replace_placeholder(value: Any, url: str) -> Any:
    """A copy of `value` with `REGISTRY_URL_PLACEHOLDER` replaced by `url` in every string."""
    if isinstance(value, str):
        return value.replace(REGISTRY_URL_PLACEHOLDER, url)
    if isinstance(value, list):
        return [replace_placeholder(item, url) for item in value]
    if isinstance(value, dict):
        return {key: replace_placeholder(item, url) for key, item in value.items()}
    return value


# In the helpers below, `where` is the path of the value inside the manifest,
# like `dependencies.a.source.name` or `metadata.authors[0]`. It is only used
# in the error message, so the test author sees which field is wrong.


def _fail(where: str, message: str) -> None:
    raise RegistryServerError(f"`{where}` {message}")


def _mapping(value: Any, where: str) -> dict[str, Any]:
    """A YAML mapping; a key without a value (`None`) counts as an empty one."""
    if value is None:
        return {}
    if CHECK_INPUT and not isinstance(value, dict):
        _fail(where, f"must be a mapping, got {value!r}")
    return value


def _checked_keys(value: Any, allowed: Sequence[str], where: str) -> dict[str, Any]:
    mapping = _mapping(value, where)
    if CHECK_INPUT:
        for key in mapping:
            if key not in allowed:
                _fail(where, f"has an unknown key `{key}` (known: {', '.join(allowed)})")
    return mapping


def _string(value: Any, where: str) -> str:
    if CHECK_INPUT and not isinstance(value, str):
        _fail(where, f"must be a string, got {value!r} (quote it in YAML)")
    return value


def _optional_string(value: Any, where: str) -> str | None:
    return None if value is None else _string(value, where)


def _boolean(value: Any, where: str) -> bool:
    if CHECK_INPUT and not isinstance(value, bool):
        _fail(where, f"must be true or false, got {value!r}")
    return value


def _strings(value: Any, where: str) -> list[str]:
    if value is None:
        return []
    if CHECK_INPUT and not isinstance(value, list):
        _fail(where, f"must be a list, got {value!r}")
    return [_string(item, f"{where}[{index}]") for index, item in enumerate(value)]


def _translate_versions(value: Any, where: str) -> list[str]:
    # Like duck: a list, or one string of versions separated by ` or `.
    if value is None:
        return []
    if isinstance(value, str):
        return [version.strip() for version in value.split(" or ")]
    return _strings(value, where)


def _translate_conditions(value: Any, where: str) -> dict[str, Any]:
    conditions = _checked_keys(value, _CONDITION_KEYS, where)
    features = conditions.get("package-features")
    return {"package-features": None if features is None
            else _strings(features, f"{where}.package-features")}


def _translate_source(value: Any, where: str) -> tuple[dict[str, Any], str | None]:
    """The registry source of a dependency, and the real package name if it is an alias."""
    if value is None:
        return {"type": "registry", "registry-url": REGISTRY_URL_PLACEHOLDER}, None
    if isinstance(value, str):
        return {"type": "registry", "registry-url": value}, None
    source = _checked_keys(value, _SOURCE_KEYS, where)
    name = _optional_string(source.get("name"), f"{where}.name")
    if "path" in source:
        _fail(f"{where}.path", "is a local dependency, which a registry cannot send")
    if "git-url" in source:
        if "registry-url" in source:
            _fail(where, "has both `registry-url` and `git-url`")
        return {
            "type": "git",
            "git-url": _string(source["git-url"], f"{where}.git-url"),
            "commit": _optional_string(source.get("commit"), f"{where}.commit"),
            "tag": _optional_string(source.get("tag"), f"{where}.tag"),
            "branch": _optional_string(source.get("branch"), f"{where}.branch"),
        }, name
    for key in ("commit", "tag", "branch"):
        if key in source:
            _fail(f"{where}.{key}", "needs a `git-url`")
    url = _string(source.get("registry-url", REGISTRY_URL_PLACEHOLDER), f"{where}.registry-url")
    return {"type": "registry", "registry-url": url}, name


def _translate_dependency_feature(value: Any, where: str) -> Any:
    if isinstance(value, str):
        return value
    feature = _mapping(value, where)
    if len(feature) != 1:
        _fail(where, f"must be a name or a one-key mapping `name: conditions`, got {value!r}")
    [(name, conditions)] = feature.items()
    return {_string(name, where): _translate_conditions(conditions, f"{where}.{name}")}


def _translate_dependency(key: str, value: Any, where: str) -> dict[str, Any]:
    dependency = _checked_keys(value, _DEPENDENCY_KEYS, where)
    source, name = _translate_source(dependency.get("source"), f"{where}.source")
    features = dependency.get("features")
    if CHECK_INPUT and features is not None and not isinstance(features, list):
        _fail(f"{where}.features", f"must be a list, got {features!r}")
    return {
        "name": name or key,
        "version": _translate_versions(dependency.get("version"), f"{where}.version"),
        "source": {"inner": source},
        "kind": "normal",
        "features": [_translate_dependency_feature(feature, f"{where}.features[{index}]")
                     for index, feature in enumerate(features or [])],
        "pinned": _boolean(dependency.get("pinned", False), f"{where}.pinned"),
        "conditions": _translate_conditions(dependency.get("conditions"), f"{where}.conditions"),
        # The key is the name the package is imported by; `source.name` the package fetched.
        "alias": key if name is not None and name != key else None,
    }


def _translate_profile(value: Any, where: str) -> dict[str, Any]:
    profile = dict(_checked_keys(value, _PROFILE_KEYS, where))
    if "opt-level" in profile:
        level = profile["opt-level"]
        # `bool` is an `int` in Python: `true` must not become level 1.
        translated = None if isinstance(level, bool) else _OPT_LEVELS.get(str(level))
        if translated is None:
            _fail(f"{where}.opt-level", f"must be 0, 1, 2, 3, s or z, got {level!r}")
        profile["opt-level"] = translated
    return profile


def _load_manifest(manifest: str | Mapping[str, Any]) -> dict[str, Any]:
    """A manifest as a mapping: YAML text (indentation is stripped) is loaded."""
    try:
        loaded = (yaml.safe_load(textwrap.dedent(manifest)) if isinstance(manifest, str)
                  else copy.deepcopy(dict(manifest)))
    except yaml.YAMLError as error:
        raise RegistryServerError(f"the manifest is not valid YAML: {error}") from error
    return _checked_keys(loaded, _MANIFEST_KEYS, "the manifest")


def manifest_name_and_version(manifest: str | Mapping[str, Any]) -> tuple[str, str]:
    """
    The `metadata.name` and `metadata.version` of a manifest written like a
    `quackconfig.yaml`. Raises `RegistryServerError` if one is missing.
    """
    metadata = _checked_keys(_load_manifest(manifest).get("metadata"), _METADATA_KEYS,
                             "metadata")
    for key in ("name", "version"):
        if key not in metadata:
            raise RegistryServerError(f"a manifest without `metadata.{key}` needs the package"
                                      f" added as `package(name, version)`")
    return (_string(metadata["name"], "metadata.name"),
            _string(metadata["version"], "metadata.version"))


def registry_manifest(manifest: str | Mapping[str, Any], name: str,
                      version: str) -> dict[str, Any]:
    """
    Translates a package manifest, written like a `quackconfig.yaml` (a YAML
    string, or the mapping it loads to), into the registry manifest (JSON
    object) of package `name` in `version`, the way duck publishes one.

    Every section is optional. `metadata.name`/`version` may be left out, and
    must match `name`/`version` when given. A dependency's `version` lists the
    exact versions it may resolve to. A dependency without a `registry-url` or
    `git-url` comes from this server; `REGISTRY_URL_PLACEHOLDER` in a string
    is replaced by the server's URL. Values the registry format cannot hold
    (e.g. a local `path`) raise `RegistryServerError`; unknown keys and wrong
    types only do with `CHECK_INPUT`.
    """
    try:
        sections = _load_manifest(manifest)
        metadata = _checked_keys(sections.get("metadata"), _METADATA_KEYS, "metadata")
        for key, expected in (("name", name), ("version", version)):
            if key in metadata and metadata[key] != expected:
                _fail(f"metadata.{key}", f"is `{metadata[key]}`, but the package was added as"
                      f" `{expected}`")
        dependencies = _mapping(sections.get("dependencies"), "dependencies")
        features = _mapping(sections.get("features"), "features")
        profiles = _mapping(sections.get("profiles"), "profiles")
        return {
            "metadata": {
                "version": version,
                "authors": _strings(metadata.get("authors"), "metadata.authors"),
                "license": _string(metadata.get("license", ""), "metadata.license"),
                "name": name,
                "description": _string(metadata.get("description", ""), "metadata.description"),
                "external-libs": _strings(metadata.get("external-libs"), "metadata.external-libs"),
                "external-lib-paths": _strings(metadata.get("external-lib-paths"),
                                               "metadata.external-lib-paths"),
            },
            "dependencies": [
                _translate_dependency(key, value, f"dependencies.{key}")
                for key, value in dependencies.items()
            ],
            "features": {
                _string(key, "features"): _strings(implied, f"features.{key}")
                for key, implied in features.items()
            },
            "profiles": {
                _string(key, "profiles"): _translate_profile(profile, f"profiles.{key}")
                for key, profile in profiles.items()
            },
        }
    except RegistryServerError as error:
        raise RegistryServerError(f"the manifest of {name} {version}: {error}") from error
