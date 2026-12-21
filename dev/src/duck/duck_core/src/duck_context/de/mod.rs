// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! # Deserialization of [`DuckCfg`].
//!
//! [`CfgDeserializer`] deserializes the value under a [`DottedKey`] of a [`DuckCfg`]. Since with
//! [`DottedKey`] we can ask for individual fields of a map, nonexistent maps are indistinguishable
//! from empty maps, as all keys accessors will yield [`None`].
//!
//! Since [`DottedKey`] does not (yet) allow to index into a list, for lists we use
//! [`NodeSeqAccess`]. It's currently only created in [`CfgDeserializer::deserialize_any`].
//!
//! Most functions are taken from [`IntoDeserializer`] impls, as we're just pushing everything
//! through [`serde`]'s machinery.
//! However, there is some special casing.
//!
//! ## Environment variables
//!
//! A key is also read from the environment variable named by [`DottedKey::as_env_key`]:
//! `security.typos.max-distance` is read from `DUCK_SECURITY_TYPOS_MAX_DISTANCE`. A set variable
//! wins over the configuration files, so a file can be overridden from the outside (e.g. in CI).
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
//! ## Deserializing a [`Sourced`].
//!
//! Firstly, when using [`Node`], you can use [`Sourced`] to get the [`Source`] which deserialized
//! the given value.
//! It probably won't work with other [`Deserializer`]s.
//!
//! How it works: idea is very simple: we manually implement [`Deserialize`] for [`Sourced`] with a
//! special syntax, and [`CfgDeserializer::deserialize_struct`] (or
//! [`node::NodeDeserializer`]'s) checks for that. If it recognises
//! that we're about to handle a [`Sourced`], it forwards to [`SourcedMapAccess`]. See its
//! documentation for more details.
//!
//! [`Sourced`] looks like so:
//! ```rust,ignore
//! struct Sourced<T> {
//!     value: T,
//!     source: Source
//! }
//! ```
//! If we derived [`Deserialize`], it would use names we had written: `Sourced`, `value`, and
//! `source`.
//!
//! Instead, we deserialize [`Sourced`] as if it had illegal names, i.e.:
//! ```rust,ignore
//! struct $__private_Sourced<T> {
//!     $__private_value: T,
//!     $__private_source: Source
//! }
//! ```
//! Since this uses illegal syntax, we can be pretty sure that encountering it means that we're
//! deserializing [`Sourced`].
//!
//! This is handled by [`SourcedMapAccess`].
//! It also has special case for deserializing a [`Source`].
//!
//! ## Deserializing a [`Source`]
//!
//! It happens *only* in [`SourcedMapAccess`], when we're in [`SourcedMapAccessState::Source`].
//!
//! Because we want to have full control over [`Source`], we *treat* it as a tuple.
//!
//! See [`Source::as_deserialize_helper`] and [`Source::from_deserialize_helper`] for actual
//! implementation.
//!
//! However, because tuples don't implement [`IntoDeserializer`] (nor [`Deserializer`]) we have to
//! add some more boilerplate on top.
//! It's handled by [`TupleDeserializer`], which makes tuples (in our case, tuples of size 2) behave
//! like slices (though with different elements). Due to [`serde`]'s choices, we also have to
//! implement [`TupleSeqAccess`].

use std::borrow::Cow;
use std::fmt;
use std::marker::PhantomData;
use std::path::PathBuf;

use serde::de::{
    self, DeserializeSeed, IntoDeserializer, MapAccess, SeqAccess, Unexpected, Visitor,
};
use serde::{Deserialize, Deserializer, forward_to_deserialize_any};

use self::error::DeserializerError;
use self::node::NodeSeqAccess;
use crate::duck_context::dotted_key::DottedKey;
use crate::duck_context::{DuckCfg, Env, Node, Source};

pub mod error;
mod node;

// -----------------------------------------------------------------------------
// Deserializers
// -----------------------------------------------------------------------------

const SOURCED_NAME: &str = "$__private_Sourced";
const VALUE_FIELD: &str = "$__private_value";
const SOURCE_FIELD: &str = "$__private_source";
const SOURCED_FIELDS: &[&str] = &[VALUE_FIELD, SOURCE_FIELD];

#[derive(Debug)]
/// A deserializer of the value under a [`DottedKey`] of a [`DuckCfg`] and of the `DUCK_*`
/// environment variables of an [`Env`], which win over the configuration files.
///
/// See [the module level documentation](self) for more information.
pub struct CfgDeserializer<'a> {
    cfg: &'a DuckCfg,
    env: &'a Env,
    key: DottedKey,
}

impl<'a> CfgDeserializer<'a> {
    /// Create a new [`CfgDeserializer`] for the value under `key`.
    pub fn new(cfg: &'a DuckCfg, env: &'a Env, key: DottedKey) -> Self {
        Self { cfg, env, key }
    }

    /// Get the [`Node`] under our key, if there is one.
    fn maybe_node(&self) -> Result<Option<&'a Node>, DeserializerError> {
        self.cfg.get(&self.key)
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

    /// Get the environment variable of our key or, when it's not set, the [`Node`] under our key,
    /// where `exp` is expected.
    ///
    /// Fails with an "invalid type" error when only a variable of a key nested in our key is set
    /// (a table, while a value is expected), and with a "missing key" error when nothing is set.
    fn value(&self, exp: &dyn de::Expected) -> Result<Value<'a>, DeserializerError> {
        if let Some((name, value)) = self.env_var() {
            return Ok(Value::Env(name, value));
        }
        if let Some(node) = self.maybe_node()? {
            return Ok(Value::Node(node));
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
    /// in lower case, and, when it contains a `_`, also with every `_` replaced by `-`.
    /// `DUCK_ALIASES_MY_BUILD` sets both `my_build` and `my-build`.
    ///
    /// A variable which the keys do not map back to (`DUCK_ALIASES_my_build`, as `my_build`
    /// maps to `DUCK_ALIASES_MY_BUILD`) is skipped, so each key is yielded once.
    fn env_map_keys(&self) -> Vec<String> {
        let prefix = self.key.as_env_key_prefix();
        self.env
            .all_with_prefix(&prefix)
            .flat_map(|name| {
                let key = name[prefix.len()..].to_lowercase();
                let maps_back = !key.is_empty() && self.child(&key).key.as_env_key() == name;
                let dashed = key.replace('_', "-");
                let dashed = (maps_back && dashed != key).then_some(dashed);
                maps_back.then_some(key).into_iter().chain(dashed)
            })
            .collect()
    }

    /// Get a [`CfgDeserializer`] for the value under `<our key>.<part>`.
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

// The `parse_*` functions are the `$parse` arguments of `forward_to_node_or_env!`.

/// Parse the value of an environment variable as a boolean.
fn parse_bool(value: &str) -> Option<bool> {
    value.parse().ok()
}

/// Parse the value of an environment variable as an integer.
fn parse_i64(value: &str) -> Option<i64> {
    value.parse().ok()
}

/// Take the value of an environment variable as a string.
///
/// Never fails, but `forward_to_node_or_env!` needs a parse function for strings too.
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

impl<'de> Deserializer<'de> for CfgDeserializer<'de> {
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
                visitor.visit_map(CfgMapAccess::new(&self, map.keys().map(String::as_str)))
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

        // A variable of the table itself would set it to a scalar.
        if let Some((name, value)) = self.env_var() {
            return Err(self.invalid_env_type(name, value, &"a table"));
        }
        let node = self.maybe_node()?;
        let file_map = match node {
            Some(Node::Map(map, _)) => Some(map),
            Some(node) => return Err(self.invalid_type(node, &"a table")),
            // An absent table is an empty table.
            None => None,
        };
        let file_keys = file_map.into_iter().flatten().map(|(key, _)| key.as_str());
        let env_keys = fields.iter().copied().filter(|field| {
            !file_map.is_some_and(|map| map.contains_key(*field)) && self.child(field).is_in_env()
        });
        let source = node.map(|node| node.source().clone());
        visitor
            .visit_map(CfgMapAccess::new(&self, file_keys.chain(env_keys)))
            .map_err(|err| self.locate(err, source))
    }

    fn deserialize_map<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        // A variable of the map itself would set it to a scalar.
        if let Some((name, value)) = self.env_var() {
            return Err(self.invalid_env_type(name, value, &"a table"));
        }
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
            .visit_map(CfgMapAccess::new(&self, file_keys.chain(env_keys)))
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
                let access = CfgMapAccess::new(&self, map.keys().map(String::as_str));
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
/// A [`MapAccess`] yielding the `keys` of a table, and their values as [`CfgDeserializer`]s of
/// `<table key>.<key>`.
///
/// Since a struct is essentially a map with compile-time known keys, it's shared by both structs
/// and maps.
struct CfgMapAccess<'a, 'de, I> {
    /// The deserializer of the whole table.
    de: &'a CfgDeserializer<'de>,
    keys: I,
    /// The deserializer of the value whose key was yielded last.
    value: Option<CfgDeserializer<'de>>,
}

impl<'a, 'de, I> CfgMapAccess<'a, 'de, I> {
    /// Create a new [`CfgMapAccess`] over the `keys` of the table deserialized by `de`.
    fn new(de: &'a CfgDeserializer<'de>, keys: I) -> Self {
        Self {
            de,
            keys,
            value: None,
        }
    }
}

impl<'de, I> MapAccess<'de> for CfgMapAccess<'_, 'de, I>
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
        seed.deserialize(part.into_deserializer()).map(Some)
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

#[derive(Debug, Clone, Copy, Eq, PartialEq)]
/// Helper for tracking the state of [`SourcedMapAccess`].
enum SourcedMapAccessState {
    /// We should deserialize the value next.
    Field,
    /// We should deserialize [`Source`] next.
    Source,
    /// We're finished.
    Finished,
}

#[derive(Debug)]
/// A deserializer used by [`Sourced::deserialize`].
///
/// Firstly yields the value, then the source.
///
/// Constructed by special-casing in [`CfgDeserializer::deserialize_struct`] (and in
/// [`node::NodeDeserializer`]'s).
struct SourcedMapAccess<'a, D> {
    value: Option<D>,
    source: Cow<'a, Source>,
    state: SourcedMapAccessState,
}

impl<'a, D> SourcedMapAccess<'a, D> {
    /// Create a new [`SourcedMapAccess`].
    fn new(value: D, source: Cow<'a, Source>) -> Self {
        Self {
            value: Some(value),
            source,
            state: SourcedMapAccessState::Field,
        }
    }
}

impl<'de, D> MapAccess<'de> for SourcedMapAccess<'de, D>
where
    D: Deserializer<'de, Error = DeserializerError>,
{
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        let key = match self.state {
            SourcedMapAccessState::Field => VALUE_FIELD,
            SourcedMapAccessState::Source => SOURCE_FIELD,
            SourcedMapAccessState::Finished => return Ok(None),
        };

        seed.deserialize(key.into_deserializer()).map(Some)
    }

    fn next_value_seed<V>(&mut self, seed: V) -> Result<V::Value, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        match self.state {
            SourcedMapAccessState::Field => {
                self.state = SourcedMapAccessState::Source;
                let value = self
                    .value
                    .take()
                    .expect("the value is taken only in `SourcedMapAccessState::Field`");
                seed.deserialize(value)
            }
            SourcedMapAccessState::Source => {
                self.state = SourcedMapAccessState::Finished;
                let helper = self.source.as_deserialize_helper();
                seed.deserialize(TupleDeserializer(helper.0, helper.1))
            }
            SourcedMapAccessState::Finished => {
                panic!("asked for more than 2 values for `Sourced`")
            }
        }
    }
}

#[derive(Debug)]
/// A slice-like helper for making tuples behave like [`IntoDeserializer`]/[`Deserializer`].
///
/// We “emulate” tuples like slices with yielding different items.
struct TupleDeserializer<T, U>(T, U);

impl<'de, T, U> Deserializer<'de> for TupleDeserializer<T, U>
where
    T: IntoDeserializer<'de, DeserializerError>,
    U: IntoDeserializer<'de, DeserializerError>,
{
    type Error = DeserializerError;

    fn deserialize_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        visitor.visit_seq(TupleSeqAccess::new(self.0, self.1))
    }

    forward_to_deserialize_any! {
        bool i8 i16 i32 i64 i128
        u8 u16 u32 u64 u128
        f32 f64 char str string
        bytes byte_buf option unit unit_struct
        newtype_struct seq tuple tuple_struct
        map struct enum identifier ignored_any
    }
}

#[derive(Debug)]
/// A slice-like helper for making tuples behave like [`SeqAccess`].
///
/// Used by [`TupleDeserializer`].
struct TupleSeqAccess<T, U> {
    first: Option<T>,
    second: Option<U>,
}

impl<T, U> TupleSeqAccess<T, U> {
    /// Create a new [`TupleSeqAccess`].
    fn new(first: T, second: U) -> Self {
        Self {
            first: Some(first),
            second: Some(second),
        }
    }
}

impl<'de, T, U> SeqAccess<'de> for TupleSeqAccess<T, U>
where
    T: IntoDeserializer<'de, DeserializerError>,
    U: IntoDeserializer<'de, DeserializerError>,
{
    type Error = DeserializerError;

    fn next_element_seed<V>(&mut self, seed: V) -> Result<Option<V::Value>, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        if let Some(first) = self.first.take() {
            return seed.deserialize(first.into_deserializer()).map(Some);
        }

        if let Some(second) = self.second.take() {
            return seed.deserialize(second.into_deserializer()).map(Some);
        }

        Ok(None)
    }
}

// -----------------------------------------------------------------------------
// Deserialize helpers.
// -----------------------------------------------------------------------------

/// A helper type for deserializing [`Source`].
type SourceDeserializeHelper = (String, String);

impl Source {
    /// Get an appropriate [`SourceDeserializeHelper`] for this [`Source`].
    ///
    /// Keep in sync with [`Self::from_deserialize_helper`] (i.e. roundtripping should not result in
    /// an error).
    fn as_deserialize_helper(&self) -> SourceDeserializeHelper {
        match self {
            Self::Builtin => ("builtin".into(), "".into()),
            Self::Path(path_buf) => ("path".into(), path_buf.to_string_lossy().into_owned()),
            Self::Env(name) => ("env".into(), name.clone()),
        }
    }

    /// Keep in sync with [`Self::as_deserialize_helper`] (i.e. roundtripping should not result in
    /// a panic).
    fn from_deserialize_helper(helper: SourceDeserializeHelper) -> Self {
        match helper.0.as_str() {
            "builtin" => Self::Builtin,
            "path" => Self::Path(PathBuf::from(helper.1)),
            "env" => Self::Env(helper.1),
            _ => panic!("invalid type `{}` for `Source::deserialize`", helper.0),
        }
    }
}

impl<'de> Deserialize<'de> for Source {
    fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
    where
        D: Deserializer<'de>,
    {
        let helper = SourceDeserializeHelper::deserialize(deserializer)?;
        Ok(Source::from_deserialize_helper(helper))
    }
}

#[derive(Debug, Clone, Eq, PartialEq, Hash, Default)]
/// A wrapped value, with a special [`Deserialize`] impl.
///
/// See [the module level documentation](self) for more information.
pub struct Sourced<T> {
    pub value: T,
    pub source: Source,
}

impl<'de, T> Deserialize<'de> for Sourced<T>
where
    T: Deserialize<'de>,
{
    fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
    where
        D: Deserializer<'de>,
    {
        struct SourcedVisitor<T>(PhantomData<T>);

        impl<'de, T> Visitor<'de> for SourcedVisitor<T>
        where
            T: Deserialize<'de>,
        {
            type Value = Sourced<T>;

            fn expecting(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
                formatter.write_str("a value with source")
            }

            fn visit_map<A>(self, mut map: A) -> Result<Self::Value, A::Error>
            where
                A: MapAccess<'de>,
            {
                let value = map.next_value()?;
                let source = map.next_value()?;

                Ok(Sourced { value, source })
            }
        }

        deserializer.deserialize_struct(SOURCED_NAME, SOURCED_FIELDS, SourcedVisitor(PhantomData))
    }
}

impl Node {
    /// Helper for [`de::Error::invalid_type`].
    pub(in crate::duck_context) fn unexpected(&self) -> de::Unexpected<'_> {
        match self {
            Node::Integer(num, _) => de::Unexpected::Signed(*num),
            Node::Boolean(b, _) => de::Unexpected::Bool(*b),
            Node::String(str, _) => de::Unexpected::Str(str),
            Node::Seq(..) => de::Unexpected::Seq,
            Node::Map(..) => de::Unexpected::Map,
        }
    }
}
