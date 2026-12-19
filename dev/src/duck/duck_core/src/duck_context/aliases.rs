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

use super::Env;
use super::dotted_key::DottedKey;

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

/// Get the aliases set by the `DUCK_ALIASES_<NAME>` environment variables of `env`, as
/// `(name, alias)` pairs.
///
/// The name is `<NAME>` in lower case, with every `_` replaced by `-`: `DUCK_ALIASES_MY_BUILD`
/// sets the alias `my-build`. The value is always a string, which is split like
/// [`Alias::ToSplit`].
pub fn env_aliases(env: &Env) -> Vec<(String, Alias)> {
    let prefix = DottedKey::split("aliases").as_env_key_prefix();
    env.all_with_prefix(&prefix)
        .filter_map(|var| {
            let name = var[prefix.len()..].to_lowercase().replace('_', "-");
            let value = env.get(var)?;
            (!name.is_empty()).then(|| (name, Alias::ToSplit(value.to_owned())))
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use std::ffi::OsString;

    use super::*;

    #[test]
    fn env_aliases_map_underscores_to_dashes() {
        let env = Env::from([
            (
                OsString::from("DUCK_ALIASES_MY_BUILD"),
                OsString::from("build --release"),
            ),
            (OsString::from("DUCK_ALIASES_"), OsString::from("build")),
            (OsString::from("DUCK_ALIASESX"), OsString::from("build")),
        ]);
        let aliases = env_aliases(&env);
        let [(name, alias)] = aliases.as_slice() else {
            panic!("expected exactly one alias, got {aliases:?}");
        };
        assert_eq!(name, "my-build");
        assert_eq!(alias.split(), ["build", "--release"]);
    }
}
