// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`DuckContext`](duck_context::DuckContext) and everything it owns: the terminal, the user
//! configuration and the duck home layout.

use std::env::{current_dir, home_dir};
use std::fmt;
use std::path::{Path, PathBuf};
use std::str::FromStr;
use std::sync::{Arc, LazyLock, OnceLock};
use std::time::Duration;

pub use aliases::Alias;
pub use de::Sourced;
pub use duck_cfg::DuckCfg;
pub use duck_cfg::node::*;
pub use duck_home::DuckHome;
pub use env::Env;
use serde::Deserialize;
pub use terminal::{Terminal, Verbosity};
use tracing::trace;

use self::de::CfgDeserializer;
use self::dotted_key::DottedKey;
use self::terminal::AtomicVerbosity;
use crate::duck_context::aliases::Aliases;
use crate::duck_context::duck_home::duck_home_path;
use crate::schemas::config::{
    BuildConfig, HumanDuration, NetworkConfig, SecurityConfig, StorageConfig,
};
use crate::util::filesystem::FileLockManager;
use crate::util::interning::InternedUrl;
use crate::util::once_ext::OnceExt;
use crate::{QuackError, QuackResult, QuackResultContext};

mod aliases;
pub mod de;
mod duck_cfg;
mod duck_home;
mod env;
mod terminal;

#[derive(Debug)]
pub struct DuckContext {
    term: Arc<Terminal>,
    duck_cfg: DuckCfg,
    cwd: PathBuf,
    user_home: PathBuf,
    duck_home: DuckHome,
    env: Env,
    offline: bool,
    // Fast config accessors.
    security: OnceLock<SecurityConfig>,
    network: OnceLock<NetworkConfig>,
    storage: OnceLock<StorageConfig>,
    build: OnceLock<BuildConfig>,
}

/// URL of the default Ducknest instance.
/// It should be used only by [`DuckContext::registry_url`] or tests (as it's the case during
/// writing this comment; we don't (yet) have any fast paths for the _real_ default registry).
pub static DEFAULT_REGISTRY_URL: LazyLock<InternedUrl> = LazyLock::new(|| {
    InternedUrl::new(
        "http://localhost:9001"
            .parse()
            .expect("compile time known value"),
    )
});

// @TODO: #3318 Use `from_hours(24)`, after bumping rust's version in CI to 1.91.0.
/// The default lifetime of a temporary venv in a storage.
static DEFAULT_STORAGE_LIFETIME: LazyLock<HumanDuration> = LazyLock::new(|| HumanDuration {
    duration: Duration::from_secs(24 * 60 * 60),
    original_input: "1 day".to_string(),
});

/// The default radius in which we'll attempt to autofix a subcommand.
const DEFAULT_MAXIMAL_AUTOFIX_DISTANCE: u64 = 3;

/// A random, but reasonable(?) value.
const DEFAULT_NUMBER_OF_OPEN_CONNECTIONS: usize = 64;

macro_rules! forward_printing_helpers {
    (
        $to:ident,
        $( $name:ident )+
    ) => {
        $(
            /// Print a
            #[doc = stringify!($name)]
            /// message to the terminal.
            pub fn $name(&self, text: impl ::std::fmt::Display) -> QuackResult<()> {
                self.$to.$name(text)
            }
        )+
    }
}

impl DuckContext {
    /// Create a new [`DuckContext`].
    ///
    /// Initially, [`duck_cfg`] is empty. Call [`load_config`] to load it from the CWD.
    ///
    /// [`duck_cfg`]: Self::duck_cfg
    /// [`load_config`]: Self::load_config
    pub fn new() -> QuackResult<Self> {
        let env = Env::default();
        let term = Terminal::default();
        let user_home = home_dir().context("failed to get the user home directory")?;
        let duck_home = DuckHome::new(duck_home_path(&env, &user_home));
        let config = DuckCfg::new();
        let cwd = current_dir().context("failed to get the current working directory")?;
        Ok(Self {
            term: Arc::new(term),
            duck_cfg: config,
            cwd,
            user_home,
            duck_home,
            env,
            offline: false,
            security: OnceLock::new(),
            network: OnceLock::new(),
            storage: OnceLock::new(),
            build: OnceLock::new(),
        })
    }

    /// Get the [`Terminal`] for printing.
    pub fn term(&self) -> &Arc<Terminal> {
        &self.term
    }

    /// Get the [`DuckCfg`].
    pub fn duck_cfg(&self) -> &DuckCfg {
        &self.duck_cfg
    }

    /// Get mutable access to the [`DuckCfg`].
    /// Note: should only be used inside tests.
    pub fn duck_cfg_mut(&mut self) -> &mut DuckCfg {
        &mut self.duck_cfg
    }

    /// Get the snapshot of all environmental variables.
    pub fn env(&self) -> &Env {
        &self.env
    }

    /// Get a path to the current working directory.
    pub fn cwd(&self) -> &Path {
        &self.cwd
    }

    /// Load config values.
    ///
    /// Should be called *after* [`reload_cwd`].
    ///
    /// [`reload_cwd`]: Self::reload_cwd
    pub fn load_config(&mut self) -> QuackResult<()> {
        self.duck_cfg
            .load_from(&self.cwd, &self.duck_home)
            .context("failed to load user configuration")?;
        trace!(?self.duck_cfg, "config after loading");
        Ok(())
    }

    /// Reload the current working directory.
    pub fn reload_cwd(&mut self) -> QuackResult<()> {
        self.cwd = current_dir().context("failed to get the current working directory")?;
        Ok(())
    }

    /// Get the path to the user home directory.
    pub fn user_home(&self) -> &Path {
        &self.user_home
    }

    /// Get the [`DuckHome`] layout.
    pub fn duck_home(&self) -> &DuckHome {
        &self.duck_home
    }

    /// Whether we ignore any HTTP requests.
    pub fn is_offline(&self) -> bool {
        self.offline
    }

    /// Set, whether we should ignore any HTTP requests.
    pub fn set_offline(&mut self, offline: bool) {
        self.offline = offline;
    }

    /// Get the path of the default packages' storage in [`DuckHome`].
    pub fn default_storage_root(&self) -> FileLockManager {
        self.duck_home().storage()
    }

    // ------------------
    // Printing functions
    // ------------------
    forward_printing_helpers! {
        term,
        error error_verbose
        warning warning_verbose
        print print_verbose
        info info_verbose
        hint hint_verbose
        note note_verbose
    }

    /// Get a [`String`] input from the user.
    pub fn prompt_once(&self, prompt: impl Into<String>) -> QuackResult<String> {
        self.term.prompt_once(prompt)
    }

    /// Get a [`String`] input from the user as password.
    /// This means that the inputted letters are invisible.
    pub fn password_once(&self, prompt: impl Into<String>) -> QuackResult<String> {
        self.term.password_once(prompt)
    }

    /// Get a [`String`] input from the user, with a default value supplied.
    pub fn prompt_once_with_default(
        &self,
        prompt: impl Into<String>,
        default: String,
    ) -> QuackResult<String> {
        self.term.prompt_once_with_default(prompt, default)
    }

    /// Prompt user for an input until it can be correctly deserialized.
    pub fn prompt_until_valid<T>(&self, prompt: impl Into<String> + Clone) -> T
    where
        T: fmt::Display + FromStr<Err = QuackError> + Clone,
    {
        self.term.prompt_until_valid(prompt)
    }

    /// Prompt user for an input until it can be correctly deserialized, with a default value supplied.
    pub fn prompt_until_valid_with_default<T>(
        &self,
        prompt: impl Into<String> + Clone,
        default: T,
    ) -> T
    where
        T: fmt::Display + FromStr<Err = QuackError> + Clone,
    {
        self.term.prompt_until_valid_with_default(prompt, default)
    }

    /// Get the verbosity of the stderr handler.
    pub fn verbosity(&self) -> &AtomicVerbosity {
        self.term.verbosity()
    }

    /// Returns `true` if capturing a panic should print a backtrace.
    pub fn captures_backtrace_in_panics(&self) -> bool {
        self.env.get("DUCK_BACKTRACE") == Some("1")
    }

    // ---------------- //
    // Config accessors //
    // ---------------- //

    /// Deserialize a `T` from the value under `key` of the [`DuckCfg`], reading the keys missing
    /// from the configuration files from the `DUCK_*` environment variables.
    ///
    /// An absent table deserializes like an empty one, so a struct whose fields are all [`Option`]s
    /// (or a map) is never "missing". An absent [`Option`] is [`None`].
    pub fn deserialize<'de, T>(&'de self, key: DottedKey) -> QuackResult<T>
    where
        T: Deserialize<'de>,
    {
        T::deserialize(CfgDeserializer::new(&self.duck_cfg, &self.env, key)).map_err(Into::into)
    }

    /// Get the `security:` configuration table.
    pub fn security(&self) -> QuackResult<&SecurityConfig> {
        self.security
            .try_init_with(|| self.deserialize(DottedKey::split("security")))
    }

    /// Get the `network:` configuration table.
    pub fn network(&self) -> QuackResult<&NetworkConfig> {
        self.network
            .try_init_with(|| self.deserialize(DottedKey::split("network")))
    }

    /// Get the `storage:` configuration table.
    pub fn storage(&self) -> QuackResult<&StorageConfig> {
        self.storage
            .try_init_with(|| self.deserialize(DottedKey::split("storage")))
    }

    /// Get the `build:` configuration table.
    pub fn build(&self) -> QuackResult<&BuildConfig> {
        self.build
            .try_init_with(|| self.deserialize(DottedKey::split("build")))
    }

    /// Whether we should automatically fix unknown subcommands.
    pub fn fixes_enabled(&self) -> QuackResult<bool> {
        Ok(self
            .security()?
            .typos
            .as_ref()
            .and_then(|typos| typos.enabled)
            .unwrap_or(false))
    }

    /// Maximal distance for automatic fixing of unknown subcommands.
    pub fn max_fix_dist(&self) -> QuackResult<u64> {
        Ok(self
            .security()?
            .typos
            .as_ref()
            .and_then(|typos| typos.max_distance)
            .unwrap_or(DEFAULT_MAXIMAL_AUTOFIX_DISTANCE))
    }

    /// Get all known aliases: the ones from the configuration files, and the ones set by the
    /// `DUCK_ALIASES_<NAME>` environment variables, named `<NAME>` in lower case with every `_`
    /// replaced by `-`. A variable wins over a file.
    pub fn aliases(&self) -> QuackResult<Aliases> {
        self.deserialize(DottedKey::split("aliases"))
    }

    /// Get the alias named `key` from [`Self::aliases`].
    ///
    /// When there is no alias named `key`, but the variable `DUCK_ALIASES_<KEY>` is set, it's the
    /// alias that variable sets: `my_build` finds the `my-build` set by `DUCK_ALIASES_MY_BUILD`.
    ///
    /// Reads all the aliases, so any invalid alias fails the lookup of every `key`.
    pub fn alias_for(&self, key: &str) -> QuackResult<Option<Alias>> {
        let mut aliases = self
            .aliases()
            .with_context(|| format!("failed to get the alias expansion of `{key}`"))?;
        if let Some(alias) = aliases.0.remove(key) {
            return Ok(Some(alias));
        }
        if key.is_empty() {
            return Ok(None);
        }
        let var = DottedKey::from_parts(["aliases", key]).as_env_key();
        if self.env.get(var).is_none() {
            return Ok(None);
        }
        Ok(aliases.0.remove(&key.to_lowercase().replace('_', "-")))
    }

    /// Get the lifetime of temporary storage venvs.
    pub fn storage_tmp_lifetime(&self) -> QuackResult<&HumanDuration> {
        Ok(self
            .storage()?
            .temporary_lifetime
            .as_ref()
            .unwrap_or(&*DEFAULT_STORAGE_LIFETIME))
    }

    /// Get the default registry url.
    pub fn registry_url(&self) -> QuackResult<InternedUrl> {
        let url = self.network()?.default_registry_url;
        Ok(url.unwrap_or_else(|| *DEFAULT_REGISTRY_URL))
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

    #[test]
    fn assert_send_sync_package() {
        fn assert_send<T: Send>() {}
        fn assert_sync<T: Sync>() {}
        assert_send::<DuckContext>();
        assert_sync::<DuckContext>();
    }
}
