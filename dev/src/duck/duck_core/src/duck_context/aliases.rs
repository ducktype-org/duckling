// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! User-defined subcommand aliases, as written in the `aliases:` table of the user config.
use std::collections::HashMap;
use std::fmt;

use serde::{Deserialize, de};

/// A single configuration alias.
/// Can be a string ("build --release"), or a list (["build", "--release"]).
#[derive(Debug)]
pub enum Alias {
    ToSplit(String),
    Splitted(Vec<String>),
}

impl Alias {
    pub fn split(&self) -> Vec<String> {
        match self {
            Self::ToSplit(joined) => joined.split(' ').map(String::from).collect(),
            Self::Splitted(splitted) => splitted.clone(),
        }
    }
}

/// A hand-written visitor rather than `serde_untagged`.
///
/// `serde_untagged` erases the error type of a `SeqAccess` and turns it back into the
/// deserializer's error with [`de::Error::custom`]. That keeps only the message of the error, so a
/// structured error (like the one of the config's `NodeDeserializer`, which knows the file of the
/// bad value) would lose everything but its text.
struct AliasVisitor;

impl<'de> de::Visitor<'de> for AliasVisitor {
    type Value = Alias;

    fn expecting(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        formatter.write_str("a string or a list of strings")
    }

    fn visit_str<E>(self, alias: &str) -> Result<Self::Value, E>
    where
        E: de::Error,
    {
        Ok(Alias::ToSplit(alias.into()))
    }

    fn visit_string<E>(self, alias: String) -> Result<Self::Value, E>
    where
        E: de::Error,
    {
        Ok(Alias::ToSplit(alias))
    }

    fn visit_seq<A>(self, seq: A) -> Result<Self::Value, A::Error>
    where
        A: de::SeqAccess<'de>,
    {
        Vec::deserialize(de::value::SeqAccessDeserializer::new(seq)).map(Alias::Splitted)
    }
}

impl<'de> de::Deserialize<'de> for Alias {
    fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
    where
        D: de::Deserializer<'de>,
    {
        deserializer.deserialize_any(AliasVisitor)
    }
}

#[derive(Debug, Default, Deserialize)]
#[serde(transparent)]
pub struct Aliases(pub HashMap<String, Alias>);
