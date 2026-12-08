// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::fmt;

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
    /// Panics if `key` is empty or contains two consecutive dots.
    pub fn split(key: &str) -> Self {
        if key.is_empty() {
            panic!("empty key in `DottedKey::split`");
        }
        Self::from_parts(key.split('.'))
    }

    /// Get the parts of this [`DottedKey`].
    pub fn parts(&self) -> &[String] {
        &self.parts
    }

    /// Push a part two this [`DottedKey`].
    pub fn push(&mut self, part: String) {
        self.parts.push(part);
    }

    /// Get the last part of this [`DottedKey`].
    pub fn current(&self) -> &str {
        self.parts.last().unwrap()
    }

    /// Get the key of the table containing this one, or [`None`] for a top-level key.
    pub fn parent(&self) -> Option<Self> {
        match self.parts.split_last() {
            Some((_, [])) | None => None,
            Some((_, parent)) => Some(Self {
                parts: parent.to_vec(),
            }),
        }
    }

    /// Get the key of the `part` inside this one, i.e. `<self>.<part>`.
    pub fn child(&self, part: impl Into<String>) -> Self {
        let mut key = self.clone();
        key.push(part.into());
        key
    }

    /// Get environment key corresponding to this [`DottedKey`].
    pub fn as_env_key(&self) -> String {
        let suffix = self
            .parts
            .iter()
            .map(|s| s.replace('-', "_").to_uppercase())
            .join("_");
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

    /// Create a [`DottedKey`] from parts.
    ///
    /// # Panics
    ///
    /// Panics if the iterators yields no items or any item is empty.
    pub fn from_parts<I, S>(iter: I) -> Self
    where
        I: IntoIterator<Item = S>,
        S: Into<String>,
    {
        let parts = iter
            .into_iter()
            .map(|s| {
                let s = Into::into(s);
                if s.is_empty() {
                    panic!("empty element in `from_parts`")
                }
                s
            })
            .collect::<Vec<_>>();
        if parts.is_empty() {
            panic!("empty iterator in `from_parts`");
        }
        Self { parts }
    }
}

impl fmt::Display for DottedKey {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        for (i, part) in self.parts.iter().enumerate() {
            if i > 0 {
                f.write_str(".")?;
            }
            f.write_str(part)?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::DottedKey;

    #[test]
    fn parent_and_child() {
        let key = DottedKey::split("a.b");
        assert_eq!(key.parent().unwrap().to_string(), "a");
        assert!(key.parent().unwrap().parent().is_none());
        assert_eq!(key.child("c").to_string(), "a.b.c");
        assert_eq!(key.child("c").current(), "c");
        // A child is never split on dots.
        assert_eq!(key.child("c.d").parts(), ["a", "b", "c.d"]);
    }
}
