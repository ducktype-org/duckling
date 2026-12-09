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
//! Elements of a sequence have no key of their own, so they are deserialized from their [`Node`]
//! by [`node::NodeDeserializer`], and their errors report the key of the sequence.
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

use self::node::NodeSeqAccess;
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
/// See [the module level documentation](self) for more information.
pub struct CfgDeserializer<'a> {
    cfg: &'a DuckCfg,
    key: DottedKey,
}

impl<'a> CfgDeserializer<'a> {
    /// Create a new [`CfgDeserializer`] for the value under `key`.
    pub fn new(cfg: &'a DuckCfg, key: DottedKey) -> Self {
        Self { cfg, key }
    }

    /// Get the [`Node`] under our key, if there is one.
    fn maybe_node(&self) -> Result<Option<&'a Node>, DeserializerError> {
        self.cfg.inner.get(&self.key)
    }

    /// Get the [`Node`] under our key, or a "missing key" error.
    fn node(&self) -> Result<&'a Node, DeserializerError> {
        self.maybe_node()?
            .ok_or_else(|| DeserializerError::missing(self.key.clone()))
    }

    /// Get a [`CfgDeserializer`] for the value under `<our key>.<part>`.
    fn child(&self, part: &str) -> Self {
        Self::new(self.cfg, self.key.clone().child(part))
    }

    /// Attach our key and the [`Source`] of `node` (if any) to `err`, unless it already has them.
    fn locate(self, err: DeserializerError, node: Option<&Node>) -> DeserializerError {
        err.at(self.key, node.map(|node| node.source().clone()))
    }

    /// An "invalid type" error for `node`, which is under our key.
    fn invalid_type(self, node: &Node, exp: &dyn de::Expected) -> DeserializerError {
        DeserializerError::invalid_type(node.unexpected(), exp, node.source().clone())
            .with_key(self.key)
    }
}

/// Forward a simple deserialize method to a cast on the [`Node`] under the key.
macro_rules! forward_to_node {
    ($($serde:ident $visit:ident $cast:ident $expected:literal)*) => {
        $(
            fn $serde<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                let node = self.node()?;
                let Some(value) = node.$cast() else {
                    return Err(self.invalid_type(node, &$expected));
                };
                visitor.$visit(value).map_err(|err| self.locate(err, Some(node)))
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
        let node = self.node()?;
        match node {
            Node::Integer(i64, _) => visitor.visit_i64(*i64),
            Node::Boolean(bool, _) => visitor.visit_bool(*bool),
            Node::String(str, _) => visitor.visit_borrowed_str(str),
            Node::Seq(seq, _) => visitor.visit_seq(NodeSeqAccess::new(seq)),
            Node::Map(map, _) => {
                return CfgMapAccess::new(self, map.keys().map(String::as_str))
                    .visit(visitor, Some(node));
            }
        }
        .map_err(|err| self.locate(err, Some(node)))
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
        let node = self.maybe_node()?;
        let fields: &'de [&'de str] = fields;
        CfgMapAccess::new(self, fields.iter().copied()).visit(visitor, node)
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
            Some(node) => return Err(self.invalid_type(node, &visitor)),
        };
        let keys = keys.into_iter().flatten().map(String::as_str);
        CfgMapAccess::new(self, keys).visit(visitor, node)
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
        let node = self.node()?;
        match node {
            Node::String(str, _) => visitor.visit_enum(str.as_str().into_deserializer()),
            Node::Map(map, _) => {
                let mut access = CfgMapAccess::new(self, map.keys().map(String::as_str));
                return visitor
                    .visit_enum(de::value::MapAccessDeserializer::new(&mut access))
                    .map_err(|err| access.de.locate(err, Some(node)));
            }
            _ => return Err(self.invalid_type(node, &"an enum")),
        }
        .map_err(|err| self.locate(err, Some(node)))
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
/// A [`MapAccess`] yielding those `keys` which are present under `<key>.<key>`, and their values as
/// [`CfgDeserializer`]s.
///
/// Used for both structs (the keys are their fields) and maps (the keys of their [`Node::Map`]).
/// Absent fields of a struct are left to its [`Deserialize`] impl (so [`Option`]s become
/// [`None`]s, and everything else is a "missing field" error).
struct CfgMapAccess<'a, I> {
    /// The deserializer of the whole map.
    de: CfgDeserializer<'a>,
    keys: I,
    /// The deserializer of the value whose key was yielded last.
    value: Option<CfgDeserializer<'a>>,
}

impl<'a, I> CfgMapAccess<'a, I>
where
    I: Iterator<Item = &'a str>,
{
    /// Create a new [`CfgMapAccess`] over the `keys` of the map deserialized by `de`.
    fn new(de: CfgDeserializer<'a>, keys: I) -> Self {
        Self {
            de,
            keys,
            value: None,
        }
    }

    /// Let `visitor` visit this map. Errors are located at the map, i.e. at `node` (if any).
    fn visit<V>(mut self, visitor: V, node: Option<&Node>) -> Result<V::Value, DeserializerError>
    where
        V: Visitor<'a>,
    {
        visitor
            .visit_map(&mut self)
            .map_err(|err| self.de.locate(err, node))
    }
}

impl<'de, I> MapAccess<'de> for CfgMapAccess<'de, I>
where
    I: Iterator<Item = &'de str>,
{
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        for part in self.keys.by_ref() {
            let value = self.de.child(part);
            if value.maybe_node()?.is_some() {
                self.value = Some(value);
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
        let value = self
            .value
            .take()
            .unwrap_or_else(|| panic!("`next_value_seed` without `next_key_seed`"));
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
