# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""The HTTP server that hands every request to `Registry.dispatch`."""

from __future__ import annotations

import socketserver
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

# The module, not `Registry` itself: `registry` imports this module, so
# `Registry` is not defined yet while this one loads.
from .. import registry as registry_module
from .endpoints import (
    METADATA_ENDPOINTS,
    Endpoint,
    ExactMetadataEndpoint,
    MultiMetadataEndpoint,
    Request,
    Response,
)

HOST = "127.0.0.1"


class HttpServer(ThreadingHTTPServer):
    """Listens on a free port of `HOST` as soon as it is created."""

    daemon_threads = True

    def __init__(self, registry: registry_module.Registry):
        self.registry = registry
        super().__init__((HOST, 0), _RequestHandler)

    def server_bind(self) -> None:
        # `HTTPServer.server_bind` also does a reverse DNS lookup (getfqdn),
        # which can stall startup for seconds; the name is never used here.
        socketserver.TCPServer.server_bind(self)
        self.server_name = HOST
        self.server_port = self.server_address[1]

    @property
    def url(self) -> str:
        return f"http://{HOST}:{self.server_address[1]}"


class _RequestHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server: HttpServer

    def _dispatch(self) -> None:
        url = urlsplit(self.path)
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else b""
        response = self.server.registry.dispatch(
            self.command, url.path, parse_qs(url.query), body, self.server.url)
        self.send_response(response.status)
        self.send_header("Content-Type", response.content_type)
        self.send_header("Content-Length", str(len(response.body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(response.body)

    do_GET = do_POST = do_PUT = do_DELETE = do_HEAD = _dispatch


__all__ = [
    "HOST",
    "METADATA_ENDPOINTS",
    "Endpoint",
    "ExactMetadataEndpoint",
    "HttpServer",
    "MultiMetadataEndpoint",
    "Request",
    "Response",
]
