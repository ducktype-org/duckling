// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use super::*;

#[test]
/// If this test passes (doesn't panic), it means that we successfully initialised the
/// `LazyLock` with the parsed URL.
fn default_url_is_valid() {
    let _ = &*DEFAULT_REGISTRY_URL;
}
