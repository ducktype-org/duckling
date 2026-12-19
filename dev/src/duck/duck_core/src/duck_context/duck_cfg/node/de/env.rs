// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! # Deserialization of [`DuckCfg`] with a fallback to `DUCK_*` environment variables.
//!
//! [`CfgEnvDeserializer`] works like [`CfgDeserializer`], but a key which is missing from the
//! configuration files is read from the environment variable named by
//! [`DottedKey::as_env_key`]: `security.typos.max-distance` is read from
//! `DUCK_SECURITY_TYPOS_MAX_DISTANCE`. A key present in a file always wins.
//!
//! Keys are never made up from the names of the variables: `_` both separates the parts of a key
//! and replaces `-`, so a name cannot be split back into a key. Instead, a struct yields the keys
//! of its table found in the files, then each of its fields which is missing from the files, but
//! whose variable is set, or is the prefix of a set variable (a nested table, e.g.
//! `DUCK_SECURITY_TYPOS_` for `security.typos`).
//!
//! A map has no fields, so its keys are the one exception: a map yields the keys found in the
//! files, then a key for each variable `DUCK_<MAP KEY>_<NAME>`, named `<NAME>` in lower case with
//! every `_` replaced by `-` (`DUCK_ALIASES_MY_BUILD` sets `aliases.my-build`). Such a key maps
//! back to the same variable, so its value is read like any other. As the name is a single part,
//! a map whose values are tables can't be set from the environment.
//!
//! A variable holds a string. It's parsed when a boolean or an integer is expected.
//!
//! [`CfgDeserializer`]: super::CfgDeserializer

use std::borrow::Cow;

use serde::de::value::StrDeserializer;
use serde::de::{self, DeserializeSeed, IntoDeserializer, MapAccess, Unexpected, Visitor};
use serde::{Deserializer, forward_to_deserialize_any};

use crate::duck_context::de::error::DeserializerError;
use crate::duck_context::de::{NodeSeqAccess, SOURCED_FIELDS, SOURCED_NAME, SourcedMapAccess};
use crate::duck_context::dotted_key::DottedKey;
use crate::duck_context::{DuckCfg, Env, Node, Source};

#[derive(Debug)]
/// A deserializer of the value under a [`DottedKey`] of a [`DuckCfg`], which falls back to the
/// `DUCK_*` environment variables for the keys missing from the configuration files.
///
/// See [the module level documentation](self) for more information.
pub struct CfgEnvDeserializer<'a> {
    cfg: &'a DuckCfg,
    env: &'a Env,
    key: DottedKey,
}

impl<'a> CfgEnvDeserializer<'a> {
    /// Create a new [`CfgEnvDeserializer`] for the value under `key`.
    pub fn new(cfg: &'a DuckCfg, env: &'a Env, key: DottedKey) -> Self {
        Self { cfg, env, key }
    }

    /// Get the [`Node`] under our key, if there is one.
    fn maybe_node(&self) -> Result<Option<&'a Node>, DeserializerError> {
        self.cfg.inner.get(&self.key)
    }

    /// Get the name and the value of the environment variable of our key, if it's set.
    fn env_var(&self) -> Option<(String, &'a str)> {
        let name = self.key.as_env_key();
        let value = self.env.get(&name)?;
        Some((name, value))
    }

    /// Get the name of some environment variable which sets a key nested in our key, if there is
    /// one.
    fn nested_env_var(&self) -> Option<String> {
        self.env
            .all_with_prefix(&self.key.as_env_key_prefix())
            .next()
            .map(str::to_owned)
    }

    /// Whether some environment variable sets our key, or a key nested in it.
    ///
    /// A variable which belongs to no key (`…_TYPOS_ENABLED_X`, while `enabled` is a boolean)
    /// still matches. The value is then a table where a value is expected, so [`Self::value`]
    /// fails with an "invalid type" error naming the variable.
    fn is_in_env(&self) -> bool {
        self.env_var().is_some() || self.nested_env_var().is_some()
    }

    /// Get the [`Node`] under our key or the environment variable of our key, where `exp` is
    /// expected.
    ///
    /// Fails with an "invalid type" error when only a variable of a key nested in our key is set
    /// (a table, while a value is expected), and with a "missing key" error when nothing is set.
    fn value(&self, exp: &dyn de::Expected) -> Result<Value<'a>, DeserializerError> {
        if let Some(node) = self.maybe_node()? {
            return Ok(Value::Node(node));
        }
        if let Some((name, value)) = self.env_var() {
            return Ok(Value::Env(name, value));
        }
        match self.nested_env_var() {
            Some(name) => {
                Err(
                    DeserializerError::invalid_type(Unexpected::Map, exp, Source::Env(name))
                        .with_key(self.key.clone()),
                )
            }
            None => Err(DeserializerError::missing(self.key.clone())),
        }
    }

    /// Get the keys of our map set by the environment variables `DUCK_<KEY>_<NAME>`: each `<NAME>`
    /// in lower case, with every `_` replaced by `-`.
    ///
    /// A variable which the key does not map back to (`DUCK_ALIASES_my_build`, as `my-build`
    /// maps to `DUCK_ALIASES_MY_BUILD`) is skipped, so each key is yielded once.
    fn env_map_keys(&self) -> Vec<String> {
        let prefix = self.key.as_env_key_prefix();
        self.env
            .all_with_prefix(&prefix)
            .filter_map(|name| {
                let key = name[prefix.len()..].to_lowercase().replace('_', "-");
                let maps_back = !key.is_empty() && self.child(&key).key.as_env_key() == name;
                maps_back.then_some(key)
            })
            .collect()
    }

    /// Get a [`CfgEnvDeserializer`] for the value under `<our key>.<part>`.
    fn child(&self, part: &str) -> Self {
        Self::new(self.cfg, self.env, self.key.clone().child(part))
    }

    /// Attach our key and the `source` of our value (if any) to `err`, unless it already has
    /// them.
    fn locate(self, err: DeserializerError, source: Option<Source>) -> DeserializerError {
        err.at(self.key, source)
    }

    /// An "invalid type" error for `node`, which is under our key.
    fn invalid_type(self, node: &Node, exp: &dyn de::Expected) -> DeserializerError {
        DeserializerError::invalid_type(node.unexpected(), exp, node.source().clone())
            .with_key(self.key)
    }

    /// An "invalid type" error for the `value` of the environment variable `name` of our key.
    fn invalid_env_type(
        self,
        name: String,
        value: &str,
        exp: &dyn de::Expected,
    ) -> DeserializerError {
        DeserializerError::invalid_type(Unexpected::Str(value), exp, Source::Env(name))
            .with_key(self.key)
    }
}

/// Where the value under a key comes from.
enum Value<'a> {
    /// A configuration file.
    Node(&'a Node),
    /// The environment variable with the given name and value.
    Env(String, &'a str),
}

/// Parse the value of an environment variable as a boolean.
fn parse_bool(value: &str) -> Option<bool> {
    value.parse().ok()
}

/// Parse the value of an environment variable as an integer.
fn parse_i64(value: &str) -> Option<i64> {
    value.parse().ok()
}

/// Take the value of an environment variable as a string.
fn parse_str(value: &str) -> Option<&str> {
    Some(value)
}

/// Forward a simple deserialize method to a cast on the [`Node`] under the key, or to a parse of
/// the environment variable of the key.
macro_rules! forward_to_node_or_env {
    ($($serde:ident $visit:ident $cast:ident $parse:ident $expected:literal)*) => {
        $(
            fn $serde<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                match self.value(&$expected)? {
                    Value::Node(node) => {
                        let Some(value) = node.$cast() else {
                            return Err(self.invalid_type(node, &$expected));
                        };
                        let source = node.source().clone();
                        visitor.$visit(value).map_err(|err| self.locate(err, Some(source)))
                    }
                    Value::Env(name, value) => {
                        let Some(parsed) = $parse(value) else {
                            return Err(self.invalid_env_type(name, value, &$expected));
                        };
                        visitor
                            .$visit(parsed)
                            .map_err(|err| self.locate(err, Some(Source::Env(name))))
                    }
                }
            }
        )*
    };
}

impl<'de> Deserializer<'de> for CfgEnvDeserializer<'de> {
    type Error = DeserializerError;

    fn deserialize_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        let node = match self.value(&visitor)? {
            Value::Node(node) => node,
            Value::Env(name, value) => {
                return visitor
                    .visit_borrowed_str(value)
                    .map_err(|err| self.locate(err, Some(Source::Env(name))));
            }
        };
        match node {
            Node::Integer(i64, _) => visitor.visit_i64(*i64),
            Node::Boolean(bool, _) => visitor.visit_bool(*bool),
            Node::String(str, _) => visitor.visit_str(str),
            Node::Seq(seq, _) => visitor.visit_seq(NodeSeqAccess::new(seq)),
            Node::Map(map, _) => {
                visitor.visit_map(CfgEnvMapAccess::new(&self, map.keys().map(String::as_str)))
            }
        }
        .map_err(|err| self.locate(err, Some(node.source().clone())))
    }

    fn deserialize_struct<V>(
        self,
        name: &'static str,
        fields: &'static [&'static str],
        visitor: V,
    ) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        if name == SOURCED_NAME && fields == SOURCED_FIELDS {
            let source = match self.value(&visitor)? {
                Value::Node(node) => Cow::Borrowed(node.source()),
                Value::Env(name, _) => Cow::Owned(Source::Env(name)),
            };
            return visitor.visit_map(SourcedMapAccess::new(self, source));
        }

        let node = self.maybe_node()?;
        let file_map = match node {
            Some(Node::Map(map, _)) => Some(map),
            Some(node) => return Err(self.invalid_type(node, &"a table")),
            // An absent table is an empty table, unless a variable sets it to a scalar.
            None => match self.env_var() {
                Some((name, value)) => return Err(self.invalid_env_type(name, value, &"a table")),
                None => None,
            },
        };
        let file_keys = file_map.into_iter().flatten().map(|(key, _)| key.as_str());
        let env_keys = fields.iter().copied().filter(|field| {
            !file_map.is_some_and(|map| map.contains_key(*field)) && self.child(field).is_in_env()
        });
        let source = node.map(|node| node.source().clone());
        visitor
            .visit_map(CfgEnvMapAccess::new(&self, file_keys.chain(env_keys)))
            .map_err(|err| self.locate(err, source))
    }

    fn deserialize_map<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        let node = self.maybe_node()?;
        let file_map = match node {
            // An absent map is an empty map, unless variables set some of its keys.
            None => None,
            Some(Node::Map(map, _)) => Some(map),
            Some(node) => return Err(self.invalid_type(node, &"a table")),
        };
        let file_keys = file_map
            .into_iter()
            .flatten()
            .map(|(key, _)| Cow::Borrowed(key.as_str()));
        let env_keys = self
            .env_map_keys()
            .into_iter()
            .filter(|key| !file_map.is_some_and(|map| map.contains_key(key)))
            .map(Cow::Owned);
        let source = node.map(|node| node.source().clone());
        visitor
            .visit_map(CfgEnvMapAccess::new(&self, file_keys.chain(env_keys)))
            .map_err(|err| self.locate(err, source))
    }

    fn deserialize_option<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        if self.maybe_node()?.is_some() || self.is_in_env() {
            visitor.visit_some(self)
        } else {
            visitor.visit_none()
        }
    }

    forward_to_node_or_env! {
        deserialize_bool visit_bool as_bool parse_bool "a boolean"
        deserialize_i8 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_i16 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_i32 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_i64 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_u8 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_u16 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_u32 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_u64 visit_i64 as_i64 parse_i64 "an integer"
        deserialize_str visit_borrowed_str as_str parse_str "a string"
    }

    fn deserialize_newtype_struct<V>(
        self,
        name: &'static str,
        visitor: V,
    ) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        let _ = name;
        visitor.visit_newtype_struct(self)
    }

    fn deserialize_enum<V>(
        self,
        name: &'static str,
        variants: &'static [&'static str],
        visitor: V,
    ) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        let _ = name;
        let _ = variants;
        let node = match self.value(&visitor)? {
            Value::Node(node) => node,
            Value::Env(name, value) => {
                return visitor
                    .visit_enum(value.into_deserializer())
                    .map_err(|err| self.locate(err, Some(Source::Env(name))));
            }
        };
        match node {
            Node::String(str, _) => visitor.visit_enum(str.as_str().into_deserializer()),
            Node::Map(map, _) => {
                let access = CfgEnvMapAccess::new(&self, map.keys().map(String::as_str));
                visitor.visit_enum(de::value::MapAccessDeserializer::new(access))
            }
            _ => return Err(self.invalid_type(node, &"an enum")),
        }
        .map_err(|err| self.locate(err, Some(node.source().clone())))
    }

    forward_to_deserialize_any! {
        i128
        u128
        f32 f64 char string
        bytes byte_buf unit unit_struct
        seq tuple tuple_struct
        identifier ignored_any
    }
}

#[derive(Debug)]
/// A [`MapAccess`] yielding the `keys` of a table, and their values as [`CfgEnvDeserializer`]s of
/// `<table key>.<key>`.
///
/// Since a struct is essentially a map with compile-time known keys, it's shared by both structs
/// and maps.
struct CfgEnvMapAccess<'a, 'de, I> {
    /// The deserializer of the whole table.
    de: &'a CfgEnvDeserializer<'de>,
    keys: I,
    /// The deserializer of the value whose key was yielded last.
    value: Option<CfgEnvDeserializer<'de>>,
}

impl<'a, 'de, I> CfgEnvMapAccess<'a, 'de, I> {
    /// Create a new [`CfgEnvMapAccess`] over the `keys` of the table deserialized by `de`.
    fn new(de: &'a CfgEnvDeserializer<'de>, keys: I) -> Self {
        Self {
            de,
            keys,
            value: None,
        }
    }
}

impl<'de, I> MapAccess<'de> for CfgEnvMapAccess<'_, 'de, I>
where
    I: Iterator,
    I::Item: AsRef<str>,
{
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        let Some(part) = self.keys.next() else {
            return Ok(None);
        };
        let part = part.as_ref();
        self.value = Some(self.de.child(part));
        seed.deserialize(StrDeserializer::new(part)).map(Some)
    }

    fn next_value_seed<V>(&mut self, seed: V) -> Result<V::Value, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        let value = self
            .value
            .take()
            .expect("`next_value_seed` without `next_key_seed`");
        seed.deserialize(value)
    }
}
