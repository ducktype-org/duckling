# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
An in-memory mock of a package registry, for DIT integration tests. How a
test uses it: the "Mock package registry" section of integration_tests/README.md.

Everything a test needs is importable from here (`from registry_server import
Registry`). The subpackages:
    builder/           -- `Package`; builder/manifest: quackconfig.yaml -> registry JSON
    server/            -- the HTTP server; server/endpoints: the HTTP API
    registry/          -- `Registry`; registry/context: `RunningRegistry`;
                          registry/state: the server's files in $DIT_TMP_DIR
    process            -- waiting for and stopping a process
    duck               -- pointing $DIT_TMP_DIR/.duck/config.yaml at the server
"""

from .builder import Package
from .builder.manifest import (
    REGISTRY_URL_PLACEHOLDER,
    manifest_name_and_version,
    registry_manifest,
)
from .duck import duck_config_path, set_registry_url
from .errors import RegistryServerError
from .registry import DEFAULT_LIFETIME_SECONDS, Registry
from .registry.context import RunningRegistry
from .registry.state import (
    DEFAULT_STOP_TIMEOUT_SECONDS,
    STATE_DIR_NAME,
    dit_tmp_dir,
    server_url,
    stop_server,
)
from .server import HOST
from .server.endpoints import (
    METADATA_ENDPOINTS,
    Endpoint,
    ExactMetadataEndpoint,
    MultiMetadataEndpoint,
    Request,
    Response,
)

__all__ = [
    "DEFAULT_LIFETIME_SECONDS",
    "DEFAULT_STOP_TIMEOUT_SECONDS",
    "Endpoint",
    "ExactMetadataEndpoint",
    "HOST",
    "METADATA_ENDPOINTS",
    "MultiMetadataEndpoint",
    "Package",
    "REGISTRY_URL_PLACEHOLDER",
    "Registry",
    "RegistryServerError",
    "Request",
    "Response",
    "RunningRegistry",
    "STATE_DIR_NAME",
    "dit_tmp_dir",
    "duck_config_path",
    "manifest_name_and_version",
    "registry_manifest",
    "server_url",
    "set_registry_url",
    "stop_server",
]
