# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""The HTTP API of the mock registry: one `Endpoint` per route."""

from __future__ import annotations

import json
from abc import ABC, abstractmethod
from dataclasses import dataclass
from typing import Any, ClassVar
from urllib.parse import unquote

# The module, not `Registry` itself: `registry` imports this module, so
# `Registry` is not defined yet while this one loads.
from .. import registry as registry_module


@dataclass(frozen=True)
class Request:
    """A request routed to an endpoint; `params` are the `{...}` path segments."""

    method: str
    path: str
    params: dict[str, str]
    query: dict[str, list[str]]
    body: bytes
    registry_url: str


@dataclass(frozen=True)
class Response:
    """What an endpoint answers: status, body and its content type."""

    status: int
    body: bytes = b""
    content_type: str = "application/json"

    @staticmethod
    def json(value: Any, status: int = 200) -> Response:
        return Response(status, json.dumps(value).encode())

    @staticmethod
    def not_found(message: str) -> Response:
        return Response.json({"error": message}, status=404)


class Endpoint(ABC):
    """
    One route of the registry API. `path` is a template: a `{name}` segment
    matches one path segment and is passed in `Request.params`.
    """

    method: ClassVar[str]
    path: ClassVar[str]

    @abstractmethod
    def handle(self, request: Request, registry: registry_module.Registry) -> Response:
        ...

    def match(self, method: str, path: str) -> dict[str, str] | None:
        """The `{...}` params when `method` and `path` match this endpoint, else `None`."""
        if method != self.method:
            return None
        expected = self.path.strip("/").split("/")
        actual = path.strip("/").split("/")
        if len(expected) != len(actual):
            return None
        params = {}
        for pattern, segment in zip(expected, actual):
            if pattern.startswith("{") and pattern.endswith("}"):
                params[pattern[1:-1]] = unquote(segment)
            elif pattern != segment:
                return None
        return params


class MultiMetadataEndpoint(Endpoint):
    """GET /packages/{name}: the manifests of every version of a package."""

    method = "GET"
    path = "/packages/{name}"

    def handle(self, request: Request, registry: registry_module.Registry) -> Response:
        versions = registry.packages.get(request.params["name"])
        if not versions:
            return Response.not_found(f"no package `{request.params['name']}`")
        return Response.json({
            "packages_metadata": [
                package.to_manifest(request.registry_url) for package in versions.values()
            ]
        })


class ExactMetadataEndpoint(Endpoint):
    """GET /packages/{name}/{version}: the manifest of one version."""

    method = "GET"
    path = "/packages/{name}/{version}"

    def handle(self, request: Request, registry: registry_module.Registry) -> Response:
        name, version = request.params["name"], request.params["version"]
        package = registry.packages.get(name, {}).get(version)
        if package is None:
            return Response.not_found(f"no package `{name}` in version `{version}`")
        return Response.json(package.to_manifest(request.registry_url))


METADATA_ENDPOINTS: tuple[Endpoint, ...] = (MultiMetadataEndpoint(), ExactMetadataEndpoint())
