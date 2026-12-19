// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::collections::HashSet;
use std::path::{Path, PathBuf};
use std::sync::{LazyLock, OnceLock};
use std::time::Duration;

use serde::Deserialize;
use tracing::trace;

use self::node::Node;
use self::node::de::CfgDeserializer;
use self::node::dotted_key::DottedKey;
use super::aliases::{Alias, Aliases, env_aliases};
use super::duck_home::DuckHome;
use crate::duck_context::Env;
use crate::duck_context::de::env::CfgEnvDeserializer;
use crate::schemas::config::{BuildConfig, NetworkConfig, SecurityConfig, StorageConfig};
use crate::util::interning::InternedUrl;
use crate::util::once_ext::OnceExt;
use crate::{QuackResult, QuackResultContext};

pub mod node;

#[derive(Debug, Default)]
pub struct DuckCfg {
    inner: Node,
    // Fast config accessors.
    security: OnceLock<SecurityConfig>,
    network: OnceLock<NetworkConfig>,
    storage: OnceLock<StorageConfig>,
    build: OnceLock<BuildConfig>,
}

/// URL of the default Ducknest instance.
/// It should be used only by [`DuckCfg::registry_url`] or tests (as it's the case during writing
/// this comment; we don't (yet) have any fast paths for the _real_ default registry).
pub static DEFAULT_REGISTRY_URL: LazyLock<InternedUrl> = LazyLock::new(|| {
    InternedUrl::new(
        "http://localhost:9001"
            .parse()
            .expect("compile time known value"),
    )
});

// @TODO: #3318 Use `from_hours(24)`, after bumping rust's version in CI to 1.91.0.
/// The default lifetime of a temporary venv in a storage.
const DEFAULT_STORAGE_LIFETIME: Duration = Duration::from_secs(24 * 60 * 60);

/// The default radius in which we'll attempt to autofix a subcommand.
const DEFAULT_MAXIMAL_AUTOFIX_DISTANCE: u64 = 3;

/// A random, but reasonable(?) value.
const DEFAULT_NUMBER_OF_OPEN_CONNECTIONS: usize = 64;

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

    /// Deserialize a `T` from the value under `key`.
    ///
    /// An absent table deserializes like an empty one, so a struct whose fields are all [`Option`]s
    /// (or a map) is never "missing". An absent [`Option`] is [`None`].
    pub fn deserialize<'de, T>(&'de self, key: DottedKey) -> QuackResult<T>
    where
        T: Deserialize<'de>,
    {
        T::deserialize(CfgDeserializer::new(self, key)).map_err(Into::into)
    }

    /// Deserialize the value under `key`, reading the keys missing from the configuration files
    /// from the `DUCK_*` variables of `env`.
    pub fn deserialize_env<'de, T>(&'de self, key: DottedKey, env: &'de Env) -> QuackResult<T>
    where
        T: Deserialize<'de>,
    {
        T::deserialize(CfgEnvDeserializer::new(self, env, key)).map_err(Into::into)
    }

    /// Get the `security:` configuration table.
    pub fn security(&self, env: &Env) -> QuackResult<&SecurityConfig> {
        self.security
            .try_init_with(|| self.deserialize_env(DottedKey::split("security"), env))
    }

    /// Get the `network:` configuration table.
    pub fn network(&self, env: &Env) -> QuackResult<&NetworkConfig> {
        self.network
            .try_init_with(|| self.deserialize_env(DottedKey::split("network"), env))
    }

    /// Get the `storage:` configuration table.
    pub fn storage(&self, env: &Env) -> QuackResult<&StorageConfig> {
        self.storage
            .try_init_with(|| self.deserialize_env(DottedKey::split("storage"), env))
    }

    /// Get the `build:` configuration table.
    pub fn build(&self, env: &Env) -> QuackResult<&BuildConfig> {
        self.build
            .try_init_with(|| self.deserialize_env(DottedKey::split("build"), env))
    }

    /// Whether we should autofix unknown subcommands.
    pub fn fixes_enabled(&self, env: &Env) -> QuackResult<bool> {
        Ok(self
            .security(env)?
            .typos
            .as_ref()
            .and_then(|typos| typos.enabled)
            .unwrap_or(false))
    }

    /// Maximal distance for autofixing unknown subcommands.
    pub fn max_fix_dist(&self, env: &Env) -> QuackResult<u64> {
        Ok(self
            .security(env)?
            .typos
            .as_ref()
            .and_then(|typos| typos.max_distance)
            .unwrap_or(DEFAULT_MAXIMAL_AUTOFIX_DISTANCE))
    }

    /// Get all known aliases: the ones from the configuration files, and the ones set by the
    /// `DUCK_ALIASES_*` variables of `env` (see [`env_aliases`]). A file wins over a variable.
    pub fn aliases(&self, env: &Env) -> QuackResult<Aliases> {
        let mut aliases: Aliases = self.deserialize(DottedKey::split("aliases"))?;
        for (name, alias) in env_aliases(env) {
            aliases.0.entry(name).or_insert(alias);
        }
        Ok(aliases)
    }

    /// Get an alias for the given `key`, from the configuration files or, when it's missing
    /// there, from the `DUCK_ALIASES_*` variables of `env` (see [`env_aliases`]).
    pub fn alias_for(&self, key: &str, env: &Env) -> QuackResult<Option<Alias>> {
        if key.is_empty() {
            // No alias has an empty name.
            return Ok(None);
        }
        let alias: Option<Alias> = self
            .deserialize(DottedKey::from_parts(["aliases", key]))
            .with_context(|| format!("failed to get the alias expansion of `{key}`"))?;
        if alias.is_some() {
            return Ok(alias);
        }
        Ok(env_aliases(env)
            .into_iter()
            .find_map(|(name, alias)| (name == key).then_some(alias)))
    }

    /// Get the lifetime of temporary storage venvs.
    pub fn storage_tmp_lifetime(&self, env: &Env) -> QuackResult<Duration> {
        Ok(self
            .storage(env)?
            .temporary_lifetime
            .map(|duration| duration.0)
            .unwrap_or(DEFAULT_STORAGE_LIFETIME))
    }

    /// Get the default registry url.
    pub fn registry_url(&self, env: &Env) -> QuackResult<InternedUrl> {
        let url = self.network(env)?.default_registry_url;
        let url = url.unwrap_or_else(|| *DEFAULT_REGISTRY_URL);
        Ok(url)
    }

    /// Get the maximal allowed amount of opened connections.
    pub fn max_open_connections(&self) -> usize {
        // NOTE: Leaving this as a helper, so that in a future user can configure it.
        DEFAULT_NUMBER_OF_OPEN_CONNECTIONS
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

fn local_config_file_for_path(path: &Path) -> PathBuf {
    path.join(".duck").join("config.yaml")
}
