// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Cross-platform environment variables snapshot.
use std::borrow::Cow;
use std::collections::HashMap;
use std::ffi::OsString;
use std::fmt;

use tracing::trace;

/// Safe wrapper around [`std::env::vars_os`], which is safe to access on Windows: some of its
/// environmental variables are case-insensitive.
///
/// Note
/// ----
/// Only UTF-8 compliant variables and values are kept.
#[derive(Clone, PartialEq, Eq)]
pub struct Env {
    env: HashMap<String, String>,

    // Map from normalised keys (uppercase) to original.
    normalised_keys: HashMap<String, String>,
}

impl Env {
    /// Create a new default [`Env`].
    pub fn new() -> Self {
        Self::new_from(std::env::vars_os().collect())
    }

    /// Create new [`Env`] using `env` as existing environmental variables.
    pub fn new_from(env: HashMap<OsString, OsString>) -> Self {
        let utf8_env = env
            .into_iter()
            .filter_map(|(k, v)| match (k.into_string(), v.into_string()) {
                (Ok(k_utf), Ok(v_utf)) => Some((k_utf, v_utf)),
                (Err(k), _) => {
                    trace!(?k, "non utf8 environmental variable key, skipping");
                    None
                }
                (_, Err(v)) => {
                    trace!(?v, "non utf8 environmental variable value, skipping");
                    None
                }
            })
            .collect();
        let normalised_keys = Env::normalize_keys(&utf8_env);
        Self {
            env: utf8_env,
            normalised_keys,
        }
    }

    /// Normalize environmental variables' keys.
    ///
    /// Creates a map uppercase key -> original key.
    ///
    /// It's for Windows, where getting an environmental variable is case-insensitive.
    fn normalize_keys(keys: &HashMap<String, String>) -> HashMap<String, String> {
        keys.keys()
            .map(|k| (k.to_uppercase(), k.to_owned()))
            .collect()
    }

    /// Reload environmental variables from `env`.
    pub fn reload_from(&mut self, env: HashMap<OsString, OsString>) {
        *self = Self::new_from(env);
    }

    /// Reload environmental variables from [`std::env::vars_os`].
    pub fn reload(&mut self) {
        self.reload_from(std::env::vars_os().collect())
    }

    /// Get environmental variable pointed by `key`.
    ///
    /// ## Arguments
    ///
    /// * `key` - key for environmental variable. Must implement [`AsRef<str>`].
    ///
    /// ## Returns
    /// [`Option<&str>`]. [`None`] variant indicates missing key, [`Some`]: existing key.
    pub fn get(&self, key: impl AsRef<str>) -> Option<&str> {
        let key = key.as_ref();
        match self.env.get(key) {
            Some(x) => Some(x),
            None => {
                if cfg!(windows) {
                    self.normalised(key)
                } else {
                    None
                }
            }
        }
    }

    /// Get a value from a key via normalisation.
    fn normalised(&self, key: &str) -> Option<&str> {
        let k = key.to_uppercase();
        let env_key = self.normalised_keys.get(&k)?;
        self.env.get(env_key).map(String::as_ref)
    }

    /// Get the names of all environmental variables starting with `prefix`.
    ///
    /// On Windows the names are compared case-insensitively, and they are yielded in upper case.
    pub fn all_with_prefix<'a>(&'a self, prefix: &'a str) -> impl Iterator<Item = &'a str> {
        let names = if cfg!(windows) {
            &self.normalised_keys
        } else {
            &self.env
        };
        let prefix = if cfg!(windows) {
            Cow::Owned(prefix.to_uppercase())
        } else {
            Cow::Borrowed(prefix)
        };
        names
            .keys()
            .map(String::as_str)
            .filter(move |name| name.starts_with(prefix.as_ref()))
    }

    /// Check whether this [`Env`] has key `key`.
    pub fn has(&self, key: impl AsRef<str>) -> bool {
        self.get(key).is_some()
    }

    /// Create a new [`Env`] from an iterator.
    fn from_iter<I: Iterator<Item = (OsString, OsString)>>(t: I) -> Self {
        let mut env = HashMap::new();
        let mut normalised_keys = HashMap::new();
        for (key, value) in t {
            if let Some(key) = key.to_str()
                && let Some(value) = value.to_str()
            {
                normalised_keys.insert(key.to_uppercase(), key.to_owned());
                env.insert(key.to_string(), value.to_string());
            }
        }
        Self {
            env,
            normalised_keys,
        }
    }
}

impl Default for Env {
    fn default() -> Self {
        Self::new()
    }
}

impl FromIterator<(OsString, OsString)> for Env {
    fn from_iter<T: IntoIterator<Item = (OsString, OsString)>>(iter: T) -> Self {
        Self::from_iter(iter.into_iter())
    }
}

impl<const N: usize> From<[(OsString, OsString); N]> for Env {
    fn from(value: [(OsString, OsString); N]) -> Self {
        <Self as FromIterator<(OsString, OsString)>>::from_iter(value)
    }
}

impl fmt::Debug for Env {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Env").finish_non_exhaustive()
    }
}

#[cfg(test)]
mod test {
    use super::*;

    fn make_dummy_env() -> Env {
        Env::from([(OsString::from("ala"), OsString::from("bar"))])
    }

    #[test]
    fn basic_test() {
        let env = make_dummy_env();
        assert!(env.has("ala"));
        assert_eq!(env.get("ala"), Some("bar"));
        if cfg!(windows) {
            assert!(env.has("aLA"));
            assert_eq!(env.get("aLA"), Some("bar"));
        } else {
            assert!(!env.has("aLA"));
            assert_eq!(env.get("aLA"), None);
        }
    }

    #[test]
    fn all_with_prefix_matches_only_the_start() {
        let env = Env::from([
            (OsString::from("DUCK_A_X"), OsString::from("1")),
            (OsString::from("MY_DUCK_A_Y"), OsString::from("2")),
            (OsString::from("DUCK_B"), OsString::from("3")),
        ]);
        let names: Vec<_> = env.all_with_prefix("DUCK_A_").collect();
        assert_eq!(names, ["DUCK_A_X"]);
    }
}
