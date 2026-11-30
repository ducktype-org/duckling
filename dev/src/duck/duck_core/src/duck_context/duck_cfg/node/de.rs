// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! # Deserialization of [`Node`].
//!
//! Most functions are taken from [`IntoDeserializer`] impls, as we're just pushing everything
//! through [`serde`]'s machinery.
//! However, there is some special casing.
//!
//! ## Deserializing a [`Sourced`].
//!
//! Firstly, when using [`Node`], you can use [`Sourced`] to get the [`Source`] which deserialized
//! the given value.
//! It probably won't work with other [`Deserializer`]s.
//!
//! How it works: idea is very simple: we manually implement [`Deserialize`] for [`Sourced`] with a
//! special syntax, and [`NodeDeserializer::deserialize_struct`] checks for that. If it recognises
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
//!
//! ## Reading keys from environment variables
//!
//! A key which is missing from the [`Node`] can be set with an environment variable instead. The
//! name of the variable is `DUCK_` followed by the dotted key in upper case, with every `.` and `-`
//! replaced by `_` (see [`env_var_name`]): `security.typos.max-distance` is read from
//! `DUCK_SECURITY_TYPOS_MAX_DISTANCE`. A key present in the [`Node`] always wins.
//!
//! A [`Deserializer`] does not see the types it deserializes into, but
//! [`Deserializer::deserialize_struct`] gets the names of all fields of the struct. So when
//! [`NodeMapAccess`] runs out of the entries of the [`Node`], it also yields the missing fields
//! whose variables are set (see [`EnvFallback`]). An `Option<T>` field then becomes `Some(..)`.
//! serde asks for the value only after it got the key, so the field's type cannot be checked first:
//! a field which is not an `Option<T>` is filled in the same way.
//!
//! Only integers and strings can be read from a variable ([`EnvValueDeserializer`]). A table
//! missing from the [`Node`] is made up when some variable starts with its prefix (e.g.
//! `DUCK_SECURITY_TYPOS_` for `security.typos`, see [`EnvTableDeserializer`]), so nested keys work
//! also without a configuration file.

use std::borrow::Cow;
use std::collections::{HashMap, hash_map};
use std::marker::PhantomData;
use std::path::PathBuf;
use std::sync::LazyLock;
use std::{fmt, slice};

use serde::de::value::Error;
use serde::de::{self, DeserializeSeed, IntoDeserializer, MapAccess, SeqAccess, Visitor};
use serde::{Deserialize, Deserializer, forward_to_deserialize_any};

use super::{Node, Source};
use crate::duck_context::Env;
use crate::{QuackResult, qp_bail_internal, qp_internal};

// -----------------------------------------------------------------------------
// Deserializers
// -----------------------------------------------------------------------------

const SOURCED_NAME: &str = "$__private_Sourced";
const VALUE_FIELD: &str = "$__private_value";
const SOURCE_FIELD: &str = "$__private_source";
const SOURCED_FIELDS: &[&str] = &[VALUE_FIELD, SOURCE_FIELD];

/// Prefix of the names of all environment variables which set configuration keys.
const ENV_VAR_PREFIX: &str = "DUCK";

/// The entries of a table which exists only thanks to environment variables.
static EMPTY_TABLE: LazyLock<HashMap<String, Node>> = LazyLock::new(HashMap::new);

/// Get the name of the environment variable which sets the dotted `key`.
///
/// `security.typos.max-distance` is set by `DUCK_SECURITY_TYPOS_MAX_DISTANCE`.
pub fn env_var_name(key: &str) -> String {
    let mut name = String::from(ENV_VAR_PREFIX);
    for part in key.split('.') {
        name.push('_');
        name.extend(
            part.chars()
                .map(|c| if c == '-' { '_' } else { c })
                .flat_map(char::to_uppercase),
        );
    }
    name
}

/// Normalise the name of an environment variable before comparing it (names are case-insensitive
/// on Windows).
fn normalise_env_var_name(name: &str) -> Cow<'_, str> {
    if cfg!(windows) {
        Cow::Owned(name.to_uppercase())
    } else {
        Cow::Borrowed(name)
    }
}

/// Try to deserialize the dotted `key`, which is missing from the configuration, from the
/// environment variables.
///
/// Returns [`None`] if no variable sets the `key` (nor any key nested in it).
pub(super) fn deserialize_from_env<'de, T>(env: &Env, key: &str) -> Result<Option<T>, Error>
where
    T: Deserialize<'de>,
{
    let scope = EnvScope {
        env,
        key: key.to_owned(),
    };
    match EnvFallback::lookup(scope, &[])? {
        Some(fallback) => fallback.deserialize(PhantomData::<T>).map(Some),
        None => Ok(None),
    }
}

#[derive(Debug, Clone)]
/// The environment, and the dotted key of the value being deserialized.
struct EnvScope<'e> {
    env: &'e Env,
    key: String,
}

impl EnvScope<'_> {
    /// Get the scope of the `field` nested in this scope's key.
    fn child(&self, field: &str) -> Self {
        Self {
            env: self.env,
            key: format!("{}.{field}", self.key),
        }
    }
}

#[derive(Debug)]
/// What to deserialize a key missing from the [`Node`] from.
enum EnvFallback<'e> {
    /// The variable of the key is set.
    Value(EnvValueDeserializer),
    /// Some variable starts with the key's variable followed by `_`, so it may set a nested key.
    Table(EnvTableDeserializer<'e>),
}

impl<'e> EnvFallback<'e> {
    /// Look for the environment variables which set the key of the `scope`.
    ///
    /// `siblings` are the variable names of the other fields of the same struct. A variable which
    /// belongs to a sibling with a longer name (`…_MAX_DISTANCE` for the key `…_MAX`) does not make
    /// the key a table.
    fn lookup(scope: EnvScope<'e>, siblings: &[String]) -> Result<Option<Self>, Error> {
        let name = env_var_name(&scope.key);
        if let Some(value) = scope.env.get_os(&name) {
            let Some(value) = value.to_str() else {
                return Err(de::Error::custom(format!(
                    "the environment variable `{name}` is not a valid UTF-8 string"
                )));
            };
            let value = value.to_owned();
            return Ok(Some(Self::Value(EnvValueDeserializer { name, value })));
        }

        let belongs_to = |var: &str, owner: &str| {
            var.strip_prefix(owner)
                .is_some_and(|rest| rest.is_empty() || rest.starts_with('_'))
        };
        let belongs_to_sibling = |var: &str| {
            siblings
                .iter()
                .any(|sibling| sibling.len() > name.len() && belongs_to(var, sibling))
        };
        let prefix = format!("{name}_");
        let is_table = scope
            .env
            .utf8_keys()
            .map(normalise_env_var_name)
            .any(|var| var.starts_with(&prefix) && !belongs_to_sibling(&var));
        Ok(is_table.then_some(Self::Table(EnvTableDeserializer { scope, prefix })))
    }

    /// Deserialize the key with the `seed`.
    fn deserialize<'de, S>(self, seed: S) -> Result<S::Value, Error>
    where
        S: DeserializeSeed<'de>,
    {
        match self {
            Self::Value(deserializer) => seed.deserialize(deserializer),
            Self::Table(deserializer) => seed.deserialize(deserializer),
        }
    }
}

#[derive(Debug)]
pub struct NodeDeserializer<'de, 'e> {
    node: &'de Node,
    /// Where to look for the keys missing from `node`; [`None`] does not read the environment.
    env: Option<EnvScope<'e>>,
}

impl<'de, 'e> NodeDeserializer<'de, 'e> {
    /// Create a [`NodeDeserializer`] which does not read the environment.
    pub fn new(node: &'de Node) -> Self {
        Self { node, env: None }
    }

    /// Create a [`NodeDeserializer`] for the `node` at the dotted `key`, which reads the keys
    /// missing from the `node` from the variables in `env`.
    pub fn with_env(node: &'de Node, env: &'e Env, key: &str) -> Self {
        let env = Some(EnvScope {
            env,
            key: key.to_owned(),
        });
        Self { node, env }
    }
}

/// Forward a simple deserialize method to a cast on the [`Node`].
macro_rules! forward_to_node {
    ($($serde:ident $visit:ident $cast:ident $expected:literal)*) => {
        $(
            fn $serde<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                // @TODO: #4243 Add source.
                let value = self.node
                            .$cast()
                            .ok_or_else(|| de::Error::invalid_type(self.node.unexpected(), &$expected))?;
                visitor.$visit(value)
            }
        )*
    };
}

impl<'de> Deserializer<'de> for NodeDeserializer<'de, '_> {
    type Error = de::value::Error;

    fn deserialize_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        // @TODO: #4243 Add source.
        match self.node {
            Node::Integer(i64, _) => visitor.visit_i64(*i64),
            Node::Boolean(bool, _) => visitor.visit_bool(*bool),
            Node::String(str, _) => visitor.visit_str(str),
            Node::Seq(seq, _) => visitor.visit_seq(NodeSeqAccess::new(seq)),
            Node::Map(map, _) => visitor.visit_map(NodeMapAccess::new(map, self.env)),
        }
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
            let source = self.node.source().clone();
            visitor.visit_map(SourcedMapAccess::new(self, source))
        } else if let Node::Map(map, _) = self.node {
            visitor.visit_map(NodeMapAccess::for_struct(map, self.env, fields))
        } else {
            self.deserialize_any(visitor)
        }
    }

    fn deserialize_option<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        visitor.visit_some(self)
    }

    forward_to_node! {
        deserialize_bool visit_bool as_bool "a boolean"
        deserialize_i8 visit_i64 as_i64 "an integer"
        deserialize_i16 visit_i64 as_i64 "an integer"
        deserialize_i32 visit_i64 as_i64 "an integer"
        deserialize_i64 visit_i64 as_i64 "an integer"
        deserialize_u8 visit_i64 as_i64 "an integer"
        deserialize_u16 visit_i64 as_i64 "an integer"
        deserialize_u32 visit_i64 as_i64 "an integer"
        deserialize_u64 visit_i64 as_i64 "an integer"
        deserialize_str visit_borrowed_str as_str "a string"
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
        match self.node {
            Node::String(str, _) => visitor.visit_enum(str.as_str().into_deserializer()),
            Node::Map(map, _) => {
                let access = NodeMapAccess::new(map, None);
                let deserializer = de::value::MapAccessDeserializer::new(access);
                visitor.visit_enum(deserializer)
            }
            _ => Err(de::Error::invalid_type(self.node.unexpected(), &"an enum")),
        }
    }

    forward_to_deserialize_any! {
        i128
        u128
        f32 f64 char string
        bytes byte_buf unit unit_struct
        seq tuple tuple_struct
        map identifier ignored_any
    }
}

#[derive(Debug)]
/// Deserializes the value of an environment variable: an integer or a string.
struct EnvValueDeserializer {
    /// Name of the variable.
    name: String,
    value: String,
}

impl EnvValueDeserializer {
    /// Name the variable in the error of the `result`.
    fn in_variable<T>(&self, result: Result<T, Error>) -> Result<T, Error> {
        result.map_err(|e| {
            de::Error::custom(format!("in the environment variable `{}`: {e}", self.name))
        })
    }

    /// Parse the value as an integer.
    fn integer<'de, V>(self, visitor: V) -> Result<V::Value, Error>
    where
        V: Visitor<'de>,
    {
        let result = match self.value.parse::<i64>() {
            Ok(int) => visitor.visit_i64(int),
            Err(_) => Err(de::Error::invalid_type(
                de::Unexpected::Str(&self.value),
                &"an integer",
            )),
        };
        self.in_variable(result)
    }

    /// Report that `what` cannot be read from an environment variable.
    fn unsupported<T>(&self, what: &str) -> Result<T, Error> {
        Err(de::Error::custom(format!(
            "the environment variable `{}` cannot set {what}: only integers and strings are \
             supported",
            self.name
        )))
    }
}

/// Deserialize an integer from an [`EnvValueDeserializer`].
macro_rules! integer_from_env {
    ($($serde:ident)*) => {
        $(
            fn $serde<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                self.integer(visitor)
            }
        )*
    };
}

/// Reject a type which an [`EnvValueDeserializer`] cannot deserialize.
macro_rules! unsupported_from_env {
    ($($serde:ident $what:literal)*) => {
        $(
            fn $serde<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                let _ = visitor;
                self.unsupported($what)
            }
        )*
    };
}

impl<'de> Deserializer<'de> for EnvValueDeserializer {
    type Error = Error;

    fn deserialize_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        let result = visitor.visit_str(&self.value);
        self.in_variable(result)
    }

    fn deserialize_option<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        visitor.visit_some(self)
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
            let source = Source::Env(self.name.clone());
            visitor.visit_map(SourcedMapAccess::new(self, source))
        } else {
            self.unsupported("a table")
        }
    }

    fn deserialize_ignored_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        visitor.visit_unit()
    }

    integer_from_env! {
        deserialize_i8 deserialize_i16 deserialize_i32 deserialize_i64 deserialize_i128
        deserialize_u8 deserialize_u16 deserialize_u32 deserialize_u64 deserialize_u128
    }

    unsupported_from_env! {
        deserialize_bool "a boolean"
        deserialize_f32 "a float"
        deserialize_f64 "a float"
        deserialize_seq "a sequence"
        deserialize_map "a table"
    }

    forward_to_deserialize_any! {
        char str string
        bytes byte_buf unit unit_struct
        tuple tuple_struct enum identifier
    }
}

#[derive(Debug)]
/// Deserializes a table missing from the [`Node`], whose keys may be set by environment variables.
struct EnvTableDeserializer<'e> {
    scope: EnvScope<'e>,
    /// The prefix shared by the variables of the nested keys, e.g. `DUCK_SECURITY_`.
    prefix: String,
}

impl EnvTableDeserializer<'_> {
    /// Report that the key is not a table, although variables of nested keys were found.
    fn not_a_table<T>(&self) -> Result<T, Error> {
        Err(de::Error::custom(format!(
            "found environment variables starting with `{}`, but `{}` is not a table",
            self.prefix, self.scope.key
        )))
    }
}

impl<'de> Deserializer<'de> for EnvTableDeserializer<'_> {
    type Error = Error;

    fn deserialize_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        let _ = visitor;
        self.not_a_table()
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
            return Err(de::Error::custom(qp_internal!(
                "a table made of environment variables has no source"
            )));
        }
        let access = NodeMapAccess::for_struct(&EMPTY_TABLE, Some(self.scope), fields);
        visitor.visit_map(access)
    }

    fn deserialize_map<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        visitor.visit_map(NodeMapAccess::new(&EMPTY_TABLE, Some(self.scope)))
    }

    fn deserialize_option<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        visitor.visit_some(self)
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

    fn deserialize_ignored_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        visitor.visit_unit()
    }

    forward_to_deserialize_any! {
        bool i8 i16 i32 i64 i128
        u8 u16 u32 u64 u128
        f32 f64 char str string
        bytes byte_buf unit unit_struct
        seq tuple tuple_struct enum identifier
    }
}

#[derive(Debug, Clone, Copy, Eq, PartialEq)]
/// Helper for tracking the state of [`SourcedMapAccess`].
enum SourcedMapAccessState {
    /// We should deserialize field (i.e. the value) next.
    Field,
    /// We should deserialize [`Source`] next.
    Source,
    /// We're finished.
    Finished,
}

#[derive(Debug)]
/// A deserializer used by [`Sourced::deserialize`].
///
/// Firstly yields the value (deserialized by `D`), then the source.
///
/// Constructed by special-casing in [`NodeDeserializer::deserialize_struct`] and
/// [`EnvValueDeserializer::deserialize_struct`].
struct SourcedMapAccess<D> {
    value: Option<D>,
    source: Source,
    state: SourcedMapAccessState,
}

impl<D> SourcedMapAccess<D> {
    /// Create a new [`SourcedMapAccess`].
    fn new(value: D, source: Source) -> Self {
        Self {
            value: Some(value),
            source,
            state: SourcedMapAccessState::Field,
        }
    }
}

impl<'de, D> MapAccess<'de> for SourcedMapAccess<D>
where
    D: Deserializer<'de, Error = Error>,
{
    type Error = Error;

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
                let value = self.value.take().ok_or_else(|| {
                    de::Error::custom(qp_internal!("the value of `Sourced` was already taken"))
                })?;
                seed.deserialize(value)
            }
            SourcedMapAccessState::Source => {
                self.state = SourcedMapAccessState::Finished;
                let helper = self.source.as_deserialize_helper();
                seed.deserialize(TupleDeserializer(helper.0, helper.1))
            }
            SourcedMapAccessState::Finished => Err(de::Error::custom(qp_internal!(
                "asked for more than 2 values for `Sourced`"
            ))),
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
    T: IntoDeserializer<'de, Error>,
    U: IntoDeserializer<'de, Error>,
{
    type Error = Error;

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
    T: IntoDeserializer<'de, Error>,
    U: IntoDeserializer<'de, Error>,
{
    type Error = Error;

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

#[derive(Debug)]
struct NodeSeqAccess<'a> {
    iter: slice::Iter<'a, Node>,
}

impl<'a> NodeSeqAccess<'a> {
    /// Create a new [`NodeSeqAccess`].
    fn new(slice: &'a [Node]) -> Self {
        Self { iter: slice.iter() }
    }
}

impl<'de> SeqAccess<'de> for NodeSeqAccess<'de> {
    type Error = Error;

    fn next_element_seed<T>(&mut self, seed: T) -> Result<Option<T::Value>, Self::Error>
    where
        T: DeserializeSeed<'de>,
    {
        match self.iter.next() {
            Some(node) => seed.deserialize(NodeDeserializer::new(node)).map(Some),
            None => Ok(None),
        }
    }
}

#[derive(Debug)]
/// The value [`NodeMapAccess`] yields after the key.
enum MapValue<'de, 'e> {
    /// The value from the [`Node`].
    Node(NodeDeserializer<'de, 'e>),
    /// A value missing from the [`Node`], set by environment variables.
    Env(EnvFallback<'e>),
}

#[derive(Debug)]
struct NodeMapAccess<'de, 'e> {
    map: &'de HashMap<String, Node>,
    iter: hash_map::Iter<'de, String, Node>,
    value: Option<MapValue<'de, 'e>>,
    /// Where to look for the keys missing from `map`; [`None`] does not read the environment.
    env: Option<EnvScope<'e>>,
    /// Fields of the struct being deserialized: the keys we look for in the environment.
    fields: &'static [&'static str],
    /// Names of the environment variables of `fields`.
    field_vars: Vec<String>,
    /// Index of the next field to look for, once `iter` is exhausted.
    next_field: usize,
}

impl<'de, 'e> NodeMapAccess<'de, 'e> {
    /// Create a new [`NodeMapAccess`], which yields only the entries of the `map`.
    fn new(map: &'de HashMap<String, Node>, env: Option<EnvScope<'e>>) -> Self {
        Self::for_struct(map, env, &[])
    }

    /// Create a new [`NodeMapAccess`] for a struct with the given `fields`.
    ///
    /// After the entries of the `map`, yields the `fields` missing from it, which are set by the
    /// variables in `env`.
    fn for_struct(
        map: &'de HashMap<String, Node>,
        env: Option<EnvScope<'e>>,
        fields: &'static [&'static str],
    ) -> Self {
        let field_vars = match &env {
            Some(scope) => fields
                .iter()
                .map(|field| env_var_name(&scope.child(field).key))
                .collect(),
            None => Vec::new(),
        };
        Self {
            map,
            iter: map.iter(),
            value: None,
            env,
            fields,
            field_vars,
            next_field: 0,
        }
    }
}

impl<'de> MapAccess<'de> for NodeMapAccess<'de, '_> {
    type Error = Error;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        if let Some((key, node)) = self.iter.next() {
            let env = self.env.as_ref().map(|scope| scope.child(key));
            self.value = Some(MapValue::Node(NodeDeserializer { node, env }));
            return seed.deserialize(key.as_str().into_deserializer()).map(Some);
        }

        let Some(scope) = &self.env else {
            return Ok(None);
        };
        while let Some(&field) = self.fields.get(self.next_field) {
            self.next_field += 1;
            if self.map.contains_key(field) {
                continue;
            }
            if let Some(fallback) = EnvFallback::lookup(scope.child(field), &self.field_vars)? {
                self.value = Some(MapValue::Env(fallback));
                return seed.deserialize(field.into_deserializer()).map(Some);
            }
        }
        Ok(None)
    }

    fn next_value_seed<V>(&mut self, seed: V) -> Result<V::Value, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        match self.value.take() {
            Some(MapValue::Node(deserializer)) => seed.deserialize(deserializer),
            Some(MapValue::Env(fallback)) => fallback.deserialize(seed),
            None => Err(de::Error::custom(qp_internal!(
                "`next_value_seed` without `next_key_seed`"
            ))),
        }
    }
}

impl Node {
    /// Helper for [`de::Error::invalid_type`].
    fn unexpected(&self) -> de::Unexpected<'_> {
        match self {
            Node::Integer(num, _) => de::Unexpected::Signed(*num),
            Node::Boolean(b, _) => de::Unexpected::Bool(*b),
            Node::String(str, _) => de::Unexpected::Str(str),
            Node::Seq(..) => de::Unexpected::Seq,
            Node::Map(..) => de::Unexpected::Map,
        }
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

    /// Try to construct [`Source`] from the [`SourceDeserializeHelper`].
    ///
    /// Keep in sync with [`Self::as_deserialize_helper`] (i.e. roundtripping should not result in
    /// an error).
    fn from_deserialize_helper(helper: SourceDeserializeHelper) -> QuackResult<Self> {
        match helper.0.as_str() {
            "builtin" => Ok(Self::Builtin),
            "path" => Ok(Self::Path(PathBuf::from(helper.1))),
            "env" => Ok(Self::Env(helper.1)),
            _ => qp_bail_internal!("invalid type `{}` for `Source::deserialize`", helper.0),
        }
    }
}

impl<'de> Deserialize<'de> for Source {
    fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
    where
        D: Deserializer<'de>,
    {
        let helper = SourceDeserializeHelper::deserialize(deserializer)?;
        Source::from_deserialize_helper(helper).map_err(serde::de::Error::custom)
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
