// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::collections::HashSet;
use std::path::{Path, PathBuf};

use tracing::trace;

use self::node::Node;
use self::node::dotted_key::DottedKey;
use super::de::error::DeserializerError;
use super::duck_home::DuckHome;
use crate::QuackResult;

pub mod node;

#[derive(Debug, Default)]
/// Raw `duck`'s configuration: the merged configuration files.
///
/// Read it through [`DuckContext`](super::DuckContext), which deserializes it together with the
/// `DUCK_*` environment variables.
pub struct DuckCfg {
    inner: Node,
}

impl DuckCfg {
    /// Create a new, empty [`DuckCfg`].
    pub fn new() -> Self {
        Self::default()
    }

    /// Load configs from the `cwd` and given [`DuckHome`].
    pub fn load_from(&mut self, cwd: &Path, duck_home: &DuckHome) -> QuackResult<()> {
        walk_config_files(cwd, duck_home, |path| {
            if let Some(node) = Node::from_path(path.to_path_buf())? {
                trace!(?node, "parsed user config");
                self.inner.merge(node)?;
            }
            Ok(())
        })
    }

    /// Get the [`Node`] under `key`, if there is one.
    ///
    /// Fails if a part of the key (except the last one) is not a table.
    pub(super) fn get(&self, key: &DottedKey) -> Result<Option<&Node>, DeserializerError> {
        self.inner.get(key)
    }
}

/// Walk user config files from `start`, invoking a callback for every relative duck config.
///
/// Will visit [`DuckHome::user_config`] last if hasn't been visited before.
fn walk_config_files<F>(start: &Path, duck_home: &DuckHome, mut f: F) -> QuackResult<()>
where
    F: FnMut(&Path) -> QuackResult<()>,
{
    let mut visited = HashSet::new();
    for path in start.ancestors() {
        let config = local_config_file_for_path(path);
        f(&config)?;
        visited.insert(config);
    }
    let user_config = duck_home.user_config();
    if !visited.contains(&user_config) {
        f(&user_config)?;
    }
    Ok(())
}

/// Path for a local `duck` configuration file.
fn local_config_file_for_path(path: &Path) -> PathBuf {
    path.join(".duck").join("config.yaml")
}
