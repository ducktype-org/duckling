# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""`Package`: one version of a package the mock registry serves, built call by call."""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import PurePath
from typing import Any, Mapping

from ..errors import RegistryServerError
from .manifest import (
    REGISTRY_URL_PLACEHOLDER,
    manifest_name_and_version,
    registry_manifest,
    replace_placeholder,
)


@dataclass
class Package:
    """
    One version of a package: its registry manifest, set from a
    `quackconfig.yaml`-like manifest with `manifest()`, and its files. Every
    setter returns the package, so calls chain.
    """

    name: str
    version: str
    # The registry manifest; `REGISTRY_URL_PLACEHOLDER` is replaced per request.
    registry_manifest: dict[str, Any] = field(init=False)
    # Relative path -> content. Kept for serving package sources later.
    files: dict[PurePath, str] = field(default_factory=dict)

    def __post_init__(self) -> None:
        self.registry_manifest = registry_manifest({}, self.name, self.version)

    @classmethod
    def from_manifest(cls, manifest: str | Mapping[str, Any]) -> Package:
        """A package named by the `metadata.name`/`version` of its manifest."""
        return cls(*manifest_name_and_version(manifest)).manifest(manifest)

    def manifest(self, manifest: str | Mapping[str, Any]) -> Package:
        """
        Sets the manifest, written like a `quackconfig.yaml`: a YAML string
        (indentation is stripped) or the mapping it loads to. See
        `registry_manifest()` for how it is translated.
        """
        self.registry_manifest = registry_manifest(manifest, self.name, self.version)
        return self

    def file(self, path: str, content: str) -> Package:
        """Uploads a file at `path`, relative to the package root (not served yet)."""
        relative = PurePath(path)
        if relative.anchor or ".." in relative.parts or not relative.parts:
            raise RegistryServerError(f"package files need a relative path, got `{path}`")
        self.files[relative] = content
        return self

    def to_manifest(self, registry_url: str) -> dict[str, Any]:
        """The registry manifest (JSON object) of this package, served from `registry_url`."""
        return replace_placeholder(self.registry_manifest, registry_url)


__all__ = [
    "Package",
    "REGISTRY_URL_PLACEHOLDER",
    "manifest_name_and_version",
    "registry_manifest",
]
