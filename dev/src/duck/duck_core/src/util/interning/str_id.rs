// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! A [`StrId`], an interned version of a string (also known as a fly string).
//!
//! It's trivially copyable.
use std::borrow::Cow;
use std::collections::HashSet;
use std::convert::Infallible;
use std::ffi::{OsStr, OsString};
use std::fmt::{Debug, Display};
use std::hash::Hash;
use std::ops::Deref;
use std::path::{Path, PathBuf};
use std::str::FromStr;
use std::sync::{Mutex, OnceLock};

use serde::{Deserialize, Serialize};

use crate::util::extract::Extract;

/// Cache of all [`StrId`]s.
static STRID_CACHE: OnceLock<Mutex<HashSet<&'static str>>> = OnceLock::new();

#[derive(Clone, Copy)]
/// An interned/cached string.
pub struct StrId {
    inner: &'static str,
}

impl StrId {
    /// Get the inner [`str`] as a static.
    pub fn as_str(self) -> &'static str {
        self.inner
    }

    /// Construct a new [`StrId`].
    pub fn new<'a>(s: impl Into<Cow<'a, str>>) -> Self {
        Self::from(s.into())
    }
}

impl Default for StrId {
    fn default() -> Self {
        Self::from("")
    }
}

impl From<&str> for StrId {
    fn from(value: &str) -> Self {
        Self::from(Cow::Borrowed(value))
    }
}

impl From<&String> for StrId {
    fn from(value: &String) -> Self {
        Self::from(value.as_str())
    }
}

impl From<String> for StrId {
    fn from(value: String) -> Self {
        Self::from(Cow::Owned(value))
    }
}

impl From<&Path> for StrId {
    fn from(value: &Path) -> Self {
        Self::from(value.to_string_lossy())
    }
}

impl From<PathBuf> for StrId {
    fn from(value: PathBuf) -> Self {
        Self::from(value.to_string_lossy())
    }
}

impl From<&OsStr> for StrId {
    fn from(value: &OsStr) -> Self {
        Self::from(value.to_string_lossy())
    }
}

impl From<OsString> for StrId {
    fn from(value: OsString) -> Self {
        Self::from(value.to_string_lossy())
    }
}

impl From<&OsString> for StrId {
    fn from(value: &OsString) -> Self {
        Self::from(value.to_string_lossy())
    }
}

impl From<Cow<'_, str>> for StrId {
    fn from(value: Cow<'_, str>) -> Self {
        let mut cache = STRID_CACHE.get_or_init(Default::default).lock().extract();
        let reference = cache.get(value.as_ref()).copied().unwrap_or_else(|| {
            let static_ref = value.into_owned().leak();
            cache.insert(static_ref);
            static_ref
        });
        StrId { inner: reference }
    }
}

impl FromStr for StrId {
    type Err = Infallible;

    fn from_str(s: &str) -> Result<Self, Self::Err> {
        Ok(Self::from(s))
    }
}

impl PartialEq<str> for StrId {
    fn eq(&self, other: &str) -> bool {
        self.as_str() == other
    }
}

impl PartialEq<&str> for StrId {
    fn eq(&self, other: &&str) -> bool {
        self.as_str() == *other
    }
}

impl PartialEq<String> for StrId {
    fn eq(&self, other: &String) -> bool {
        self.as_str() == other.as_str()
    }
}

impl PartialEq<StrId> for StrId {
    fn eq(&self, other: &StrId) -> bool {
        // If we have two equal StrIds, their underlying &str is equal.
        // That &str is stored exactly once in STRID_CACHE, so we can compare by comparing pointers,
        // which is faster.
        std::ptr::eq(self.inner, other.inner)
    }
}

impl Eq for StrId {}

impl PartialOrd for StrId {
    fn partial_cmp(&self, other: &Self) -> Option<std::cmp::Ordering> {
        Some(self.cmp(other))
    }
}

impl Ord for StrId {
    fn cmp(&self, other: &Self) -> std::cmp::Ordering {
        self.inner.cmp(other.inner)
    }
}

impl Deref for StrId {
    type Target = str;

    fn deref(&self) -> &'static Self::Target {
        self.as_str()
    }
}

impl AsRef<str> for StrId {
    fn as_ref(&self) -> &str {
        self.as_str()
    }
}

impl AsRef<OsStr> for StrId {
    fn as_ref(&self) -> &OsStr {
        self.as_str().as_ref()
    }
}

impl AsRef<Path> for StrId {
    fn as_ref(&self) -> &Path {
        self.as_str().as_ref()
    }
}

impl Hash for StrId {
    fn hash<H: std::hash::Hasher>(&self, state: &mut H) {
        std::ptr::hash(self.inner, state);
    }
}

impl Debug for StrId {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        <str as Debug>::fmt(self.inner, f)
    }
}

impl Display for StrId {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        <str as Display>::fmt(self.inner, f)
    }
}

impl From<StrId> for String {
    fn from(value: StrId) -> Self {
        value.as_str().into()
    }
}

impl From<StrId> for &'static str {
    fn from(value: StrId) -> Self {
        value.as_str()
    }
}

impl Serialize for StrId {
    fn serialize<S>(&self, serializer: S) -> Result<S::Ok, S::Error>
    where
        S: serde::Serializer,
    {
        self.inner.serialize(serializer)
    }
}

impl<'de> Deserialize<'de> for StrId {
    fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
    where
        D: serde::Deserializer<'de>,
    {
        serde_untagged::UntaggedEnumVisitor::new()
            .expecting("a string")
            .string(|string| Ok(string.into()))
            .borrowed_str(|string| Ok(string.into()))
            .deserialize(deserializer)
    }
}

/// A minimal substitute to [`std::slice::Join`].
/// If [`std::slice::Join`] becomes stable, this can be changed to `impl Join`.
pub trait QpJoin {
    fn join(&self, sep: &str) -> String;
}

impl QpJoin for [StrId] {
    fn join(&self, sep: &str) -> String {
        if self.is_empty() {
            return String::new();
        }
        let mut len = self.iter().map(|x| x.len()).sum();
        len += (self.len() - 1) * sep.len();
        let mut result = String::with_capacity(len);
        for (i, x) in self.iter().enumerate() {
            if i > 0 {
                result.push_str(sep);
            }
            result.push_str(x.as_str());
        }
        result
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn basic_tests() {
        let a = StrId::from("a");
        let a_copy = StrId::from("a");
        assert_eq!(a, a_copy);

        assert_eq!(a, "a");
        assert_eq!(a, "a".to_owned());
        assert_eq!(a.to_string(), "a");
        assert_eq!(a.as_str(), "a");
    }

    #[test]
    fn join() {
        let to_join = [StrId::from("a"), StrId::from("bb"), StrId::from("ζξ")];
        assert_eq!(to_join.join(".😀"), "a.😀bb.😀ζξ");
    }
}
