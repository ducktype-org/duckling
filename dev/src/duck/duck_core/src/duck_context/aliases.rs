// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! User-defined subcommand aliases, as written in the `aliases:` table of the user config, or in
//! the `DUCK_ALIASES_*` environment variables.
use std::collections::HashMap;
use std::fmt;

use serde::{Deserialize, de};

/// A single configuration alias.
/// Can be a string (`"build --release"`), or a list (`["build", "--release"]`).
#[derive(Debug)]
pub enum Alias {
    ToSplit(String),
    Parts(Vec<String>),
}

impl Alias {
    /// Split this alias into arguments which can be used for expansions.
    ///
    /// [`ToSplit`] will be split by spaces, while [`Parts`] will be cloned.
    ///
    /// [`ToSplit`]: Alias::ToSplit
    /// [`Parts`]: Alias::Parts
    pub fn split(&self) -> Vec<String> {
        match self {
            Self::ToSplit(joined) => joined.split(' ').map(String::from).collect(),
            Self::Parts(splitted) => splitted.clone(),
        }
    }
}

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
        Vec::deserialize(de::value::SeqAccessDeserializer::new(seq)).map(Alias::Parts)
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
