// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::sync::{LazyLock, OnceLock};
use std::time::Duration;

use tracing::trace;

use self::node::Node;
use super::aliases::{Alias, Aliases};
use super::duck_home::DuckHome;
use super::env::Env;
use crate::schemas::config::{NetworkConfig, SecurityConfig, StorageConfig};
use crate::util::interning::InternedUrl;
use crate::util::once_ext::OnceExt;
use crate::{QuackResult, QuackResultContext};

pub mod node;

#[derive(Debug)]
pub struct DuckCfg {
    inner: Node,
    /// The environment variables which set the keys missing from `inner`.
    env: Env,
    // Fast config accessors.
    security: OnceLock<SecurityConfig>,
    network: OnceLock<NetworkConfig>,
    storage: OnceLock<StorageConfig>,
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

impl Default for DuckCfg {
    /// An empty configuration, which reads no environment variables.
    fn default() -> Self {
        Self::from_node(Node::default(), Env::from([]))
    }
}

impl DuckCfg {
    /// Create a new [`DuckCfg`] using config file from the given [`DuckHome`].
    ///
    /// Keys missing from the file (except aliases) are read from the `DUCK_*` variables in `env`.
    pub fn new(home: &DuckHome, env: &Env) -> QuackResult<DuckCfg> {
        let inner = Node::from_path(home.user_config())?;
        let inner = match inner {
            Some(inner) => {
                trace!(?inner, "parsed the user config");
                inner
            }
            None => Node::default(),
        };
        Ok(Self::from_node(inner, env.clone()))
    }

    /// Create a new [`DuckCfg`] from the parsed config file and the environment.
    fn from_node(inner: Node, env: Env) -> Self {
        Self {
            inner,
            env,
            security: OnceLock::new(),
            network: OnceLock::new(),
            storage: OnceLock::new(),
        }
    }

    /// Get the `security:` configuration table.
    pub fn security(&self) -> QuackResult<&SecurityConfig> {
        self.security.try_init_with(|| {
            self.inner
                .deserialize_or_default("security", Some(&self.env))
        })
    }

    /// Get the `network:` configuration table.
    pub fn network(&self) -> QuackResult<&NetworkConfig> {
        self.network.try_init_with(|| {
            self.inner
                .deserialize_or_default("network", Some(&self.env))
        })
    }

    /// Get the `storage:` configuration table.
    pub fn storage(&self) -> QuackResult<&StorageConfig> {
        self.storage.try_init_with(|| {
            self.inner
                .deserialize_or_default("storage", Some(&self.env))
        })
    }

    /// Whether we should autofix unknown subcommands.
    pub fn fixes_enabled(&self) -> QuackResult<bool> {
        Ok(self
            .security()?
            .typos
            .as_ref()
            .and_then(|typos| typos.enabled)
            .unwrap_or(false))
    }

    /// Maximal distance for autofixing unknown subcommands.
    pub fn max_fix_dist(&self) -> QuackResult<u64> {
        Ok(self
            .security()?
            .typos
            .as_ref()
            .and_then(|typos| typos.max_distance)
            .unwrap_or(DEFAULT_MAXIMAL_AUTOFIX_DISTANCE))
    }

    /// Get all known aliases.
    ///
    /// Aliases are read only from the config file: their names are free-form, so they cannot be
    /// mapped to environment variables reliably.
    pub fn aliases(&self) -> QuackResult<Aliases> {
        Ok(self.inner.deserialize("aliases", None)?.unwrap_or_default())
    }

    /// Get an alias for the given `key`, from the config file only (like [`Self::aliases`]).
    pub fn alias_for(&self, key: &str) -> QuackResult<Option<Alias>> {
        self.inner
            .deserialize(&format!("aliases.{key}"), None)
            .with_context(|| format!("failed to get the alias expansions of `{key}`"))
    }

    /// Get the lifetime of temporary storage venvs.
    pub fn storage_tmp_lifetime(&self) -> QuackResult<Duration> {
        Ok(self
            .storage()?
            .temporary_lifetime
            .map(|duration| duration.0)
            .unwrap_or(DEFAULT_STORAGE_LIFETIME))
    }

    /// Get the default registry url.
    pub fn registry_url(&self) -> QuackResult<InternedUrl> {
        let url = self.network()?.default_registry_url;
        let url = url.unwrap_or_else(|| *DEFAULT_REGISTRY_URL);
        Ok(url)
    }

    /// Get the maximal allowed amount of opened connections.
    pub fn max_open_connections(&self) -> usize {
        // NOTE: Leaving this as a helper, so that in a future user can configure it.
        DEFAULT_NUMBER_OF_OPEN_CONNECTIONS
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn make_env<const N: usize>(vars: [(&str, &str); N]) -> Env {
        vars.into_iter()
            .map(|(key, value)| (key.into(), value.into()))
            .collect()
    }

    #[test]
    fn default_reads_no_env() {
        let cfg = DuckCfg::default();
        assert_eq!(
            cfg.max_fix_dist().unwrap(),
            DEFAULT_MAXIMAL_AUTOFIX_DISTANCE
        );
        assert_eq!(
            cfg.storage_tmp_lifetime().unwrap(),
            DEFAULT_STORAGE_LIFETIME
        );
    }

    #[test]
    fn env_without_config_file() {
        let env = make_env([
            ("DUCK_SECURITY_TYPOS_MAX_DISTANCE", "7"),
            ("DUCK_STORAGE_TEMPORARY_LIFETIME", "2 hours"),
            (
                "DUCK_NETWORK_DEFAULT_REGISTRY_URL",
                "http://example.com:1234",
            ),
        ]);
        let cfg = DuckCfg::from_node(Node::default(), env);
        assert_eq!(cfg.max_fix_dist().unwrap(), 7);
        assert!(!cfg.fixes_enabled().unwrap());
        assert_eq!(
            cfg.storage_tmp_lifetime().unwrap(),
            Duration::from_secs(2 * 60 * 60)
        );
        assert_eq!(
            cfg.registry_url().unwrap().to_string(),
            "http://example.com:1234/"
        );
    }

    #[test]
    fn aliases_ignore_env() {
        let env = make_env([("DUCK_ALIASES_FOO", "build")]);
        let cfg = DuckCfg::from_node(Node::default(), env);
        assert!(cfg.alias_for("foo").unwrap().is_none());
        assert!(cfg.aliases().unwrap().0.is_empty());
    }
}
