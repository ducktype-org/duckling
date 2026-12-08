// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! # Deserialization of [`DuckCfg`].
//!
//! [`CfgDeserializer`] deserializes the value under a [`DottedKey`] of a [`DuckCfg`]. It never
//! hands out a whole subtree: a struct asks for each of its fields (`foo.bar`, `foo.baz`), and a map
//! asks for each of its keys. So when `foo` is absent, every `foo.*` is absent too, and a struct
//! whose fields are all [`Option`]s deserializes from a missing table as all [`None`]s. A missing
//! map is an empty map. Errors name the innermost [`DottedKey`] and [`Source`] they come from.
//!
//! Values with no keys inside them (scalars, sequences, enums) are handed over to
//! [`node::NodeDeserializer`], which works on their [`Node`]; [`CfgDeserializer`] only adds the key
//! to its errors. So sequence elements, which have no key of their own, report the key of the
//! sequence.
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

use std::fmt;
use std::marker::PhantomData;
use std::path::PathBuf;

use serde::de::value::BorrowedStrDeserializer;
use serde::de::{self, DeserializeSeed, IntoDeserializer, MapAccess, SeqAccess, Visitor};
use serde::{Deserialize, Deserializer, forward_to_deserialize_any};

use self::node::NodeDeserializer;
use super::dotted_key::DottedKey;
use super::error::DeserializerError;
use super::{Node, Source};
use crate::duck_context::duck_cfg::DuckCfg;

pub mod node;

// -----------------------------------------------------------------------------
// Deserializers
// -----------------------------------------------------------------------------

const SOURCED_NAME: &str = "$__private_Sourced";
const VALUE_FIELD: &str = "$__private_value";
const SOURCE_FIELD: &str = "$__private_source";
const SOURCED_FIELDS: &[&str] = &[VALUE_FIELD, SOURCE_FIELD];

#[derive(Debug)]
/// A deserializer of the value under a [`DottedKey`] of a [`DuckCfg`].
///
/// Nested values are reached by pushing a part onto the key and popping it afterwards, so the key
/// is only cloned when an error needs it.
///
/// See [the module level documentation](self) for more information.
pub struct CfgDeserializer<'a, 'k> {
    cfg: &'a DuckCfg,
    key: &'k mut DottedKey,
}

impl<'a, 'k> CfgDeserializer<'a, 'k> {
    /// Create a new [`CfgDeserializer`] for the value under `key`.
    pub fn new(cfg: &'a DuckCfg, key: &'k mut DottedKey) -> Self {
        Self { cfg, key }
    }

    /// Get the [`Node`] under our key, if there is one.
    fn maybe_node(&self) -> Result<Option<&'a Node>, DeserializerError> {
        self.cfg.inner.get(self.key)
    }

    /// Get the [`Node`] under our key, or a "missing key" error.
    fn node(&self) -> Result<&'a Node, DeserializerError> {
        self.maybe_node()?
            .ok_or_else(|| DeserializerError::missing(self.key.clone()))
    }

    /// Visit a map with `keys`, whose values are under `<our key>.<key>`.
    ///
    /// `node` is the [`Node`] under our key, if any; errors are located at it.
    fn visit_map<V, I>(
        self,
        visitor: V,
        keys: I,
        node: Option<&Node>,
    ) -> Result<V::Value, DeserializerError>
    where
        V: Visitor<'a>,
        I: Iterator<Item = &'a str>,
    {
        let CfgDeserializer { cfg, key } = self;
        visitor
            .visit_map(CfgMapAccess {
                de: CfgDeserializer::new(cfg, &mut *key),
                keys,
                value: None,
            })
            .map_err(|err| err.at(key.clone(), node.map(|node| node.source().clone())))
    }
}

/// Forward a deserialize method to the [`NodeDeserializer`] of the [`Node`] under the key.
macro_rules! forward_to_node_deserializer {
    ($($method:ident)*) => {
        $(
            fn $method<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                let node = self.node()?;
                NodeDeserializer { node }
                    .$method(visitor)
                    .map_err(|err| err.with_key(self.key.clone()))
            }
        )*
    };
}

impl<'de> Deserializer<'de> for CfgDeserializer<'de, '_> {
    type Error = DeserializerError;

    fn deserialize_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        match self.node()? {
            node @ Node::Map(map, _) => {
                self.visit_map(visitor, map.keys().map(String::as_str), Some(node))
            }
            node => NodeDeserializer { node }
                .deserialize_any(visitor)
                .map_err(|err| err.with_key(self.key.clone())),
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
            let source = self.node()?.source();
            return visitor.visit_map(SourcedMapAccess::new(self, source));
        }

        // Every field is looked up by its own key, so an absent struct is a struct with all of its
        // fields absent, and a non-table is reported by the lookup.
        let node = self.maybe_node().ok().flatten();
        let fields: &'de [&'de str] = fields;
        self.visit_map(visitor, fields.iter().copied(), node)
    }

    fn deserialize_map<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        // An absent map is an empty map.
        let node = self.maybe_node()?;
        let keys = match node {
            None => None,
            Some(Node::Map(map, _)) => Some(map.keys()),
            Some(node) => {
                return Err(DeserializerError::invalid_type(
                    node.unexpected(),
                    &visitor,
                    node.source().clone(),
                )
                .with_key(self.key.clone()));
            }
        };
        let keys = keys.into_iter().flatten().map(String::as_str);
        self.visit_map(visitor, keys, node)
    }

    fn deserialize_option<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        match self.maybe_node()? {
            Some(_) => visitor.visit_some(self),
            None => visitor.visit_none(),
        }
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
        let node = self.node()?;
        NodeDeserializer { node }
            .deserialize_enum(name, variants, visitor)
            .map_err(|err| err.with_key(self.key.clone()))
    }

    fn deserialize_ignored_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        match self.maybe_node()? {
            Some(_) => self.deserialize_any(visitor),
            None => visitor.visit_unit(),
        }
    }

    forward_to_node_deserializer! {
        deserialize_bool
        deserialize_i8 deserialize_i16 deserialize_i32 deserialize_i64
        deserialize_u8 deserialize_u16 deserialize_u32 deserialize_u64
        deserialize_str
    }

    forward_to_deserialize_any! {
        i128
        u128
        f32 f64 char string
        bytes byte_buf unit unit_struct
        seq tuple tuple_struct
        identifier
    }
}

#[derive(Debug)]
/// A [`MapAccess`] yielding those `keys` which are present under `<key>.<key>`, and their values as
/// [`CfgDeserializer`]s.
///
/// Used for both structs (the keys are their fields) and maps (the keys of their [`Node::Map`]).
/// Absent fields of a struct are left to its [`Deserialize`] impl (so [`Option`]s become
/// [`None`]s, and everything else is a "missing field" error).
struct CfgMapAccess<'a, 'k, I> {
    de: CfgDeserializer<'a, 'k>,
    keys: I,
    /// The key whose value is next.
    value: Option<&'a str>,
}

impl<'de, I> MapAccess<'de> for CfgMapAccess<'de, '_, I>
where
    I: Iterator<Item = &'de str>,
{
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        for part in self.keys.by_ref() {
            self.de.key.push(part.to_owned());
            let present = self.de.maybe_node().map(|node| node.is_some());
            self.de.key.pop();
            if present? {
                self.value = Some(part);
                return seed
                    .deserialize(BorrowedStrDeserializer::new(part))
                    .map(Some);
            }
        }
        Ok(None)
    }

    fn next_value_seed<V>(&mut self, seed: V) -> Result<V::Value, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        let part = self
            .value
            .take()
            .unwrap_or_else(|| panic!("`next_value_seed` without `next_key_seed`"));
        self.de.key.push(part.to_owned());
        let value = seed
            .deserialize(CfgDeserializer::new(self.de.cfg, &mut *self.de.key))
            .map_err(|err| err.with_key(self.de.key.clone()));
        self.de.key.pop();
        value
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
/// Firstly yields the value (through the deserializer `D`), then the source.
///
/// Constructed by special-casing in [`CfgDeserializer::deserialize_struct`] (and in
/// [`node::NodeDeserializer`]'s).
struct SourcedMapAccess<'a, D> {
    value: Option<D>,
    source: &'a Source,
    state: SourcedMapAccessState,
}

impl<'a, D> SourcedMapAccess<'a, D> {
    /// Create a new [`SourcedMapAccess`].
    fn new(value: D, source: &'a Source) -> Self {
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
        }
    }

    /// Keep in sync with [`Self::as_deserialize_helper`] (i.e. roundtripping should not result in
    /// a panic).
    fn from_deserialize_helper(helper: SourceDeserializeHelper) -> Self {
        match helper.0.as_str() {
            "builtin" => Self::Builtin,
            "path" => Self::Path(PathBuf::from(helper.1)),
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
    pub(in super::super) fn unexpected(&self) -> de::Unexpected<'_> {
        match self {
            Node::Integer(num, _) => de::Unexpected::Signed(*num),
            Node::Boolean(b, _) => de::Unexpected::Bool(*b),
            Node::String(str, _) => de::Unexpected::Str(str),
            Node::Seq(..) => de::Unexpected::Seq,
            Node::Map(..) => de::Unexpected::Map,
        }
    }
}
