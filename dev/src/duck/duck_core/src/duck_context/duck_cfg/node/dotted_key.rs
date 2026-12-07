// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use itertools::Itertools;

const ENV_PREFIX: &str = "DUCK";

#[derive(Debug, Clone)]
/// A key splitted by dots.
pub struct DottedKey {
    parts: Vec<String>,
}

impl DottedKey {
    /// Create a new [`DottedKey`].
    ///
    /// # Panics
    ///
    /// Panics if `key` is empty or if it contains two consecutive dots.
    pub fn new(key: &str) -> Self {
        if key.is_empty() {
            panic!("empty key in `DottedKey::new`");
        }
        Self {
            parts: key
                .split('.')
                .map(|str| {
                    if str.is_empty() {
                        panic!("`key` contains to consecutive dots");
                    }
                    str.to_string()
                })
                .collect(),
        }
    }

    /// Get the parts of this [`DottedKey`].
    pub fn parts(&self) -> &[String] {
        &self.parts
    }

    /// Push a part two this [`DottedKey`].
    ///
    /// # Panics
    ///
    /// Panics if `part` is empty or if it contains a dot.
    pub fn push(&mut self, part: String) {
        if part.is_empty() {
            panic!("empty part in `push`");
        }
        if part.contains('.') {
            panic!("`{part}` passed to `push` contains a dot");
        }
        self.parts.push(part);
    }

    /// Get the last part of this [`DottedKey`].
    pub fn current(&self) -> &str {
        self.parts.last().unwrap()
    }

    /// Get environment key corresponding to this [`DottedKey`].
    pub fn as_env_key(&self) -> String {
        let suffix = self.parts.iter().map(|s| s.to_uppercase()).join("_");
        format!("{ENV_PREFIX}_{suffix}")
    }

    /// Get environment key *prefix* corresponding to this [`DottedKey`].
    pub fn as_env_key_prefix(&self) -> String {
        let mut key = self.as_env_key();
        if !key.ends_with('_') {
            key.push('_');
        }
        key
    }
}
