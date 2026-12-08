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
//! Sequence elements have no key of their own, so they are deserialized from their [`Node`] by
//! [`node::NodeDeserializer`].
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

use std::collections::{HashMap, hash_map};
use std::marker::PhantomData;
use std::path::PathBuf;
use std::{fmt, slice};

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
    fn node(&self) -> Result<Option<&'a Node>, DeserializerError> {
        self.cfg.inner.get(&self.key)
    }

    /// Get the [`Node`] under our key, or a "missing field" error.
    fn existing_node(&self) -> Result<&'a Node, DeserializerError> {
        self.node()?.ok_or_else(|| self.missing())
    }

    /// An error saying that our key is absent.
    fn missing(&self) -> DeserializerError {
        let Some(parent) = self.key.parent() else {
            return de::Error::custom(format_args!("missing key `{}`", self.key));
        };
        match self.cfg.inner.get(&parent) {
            Ok(Some(node)) => DeserializerError::missing_field_with_source(
                self.key.current(),
                node.source().clone(),
                &parent,
            ),
            _ => DeserializerError::missing_field(self.key.current(), &parent),
        }
    }

    /// Attach our key and the [`Source`] of `node` to `err`, unless it already has them.
    fn locate(&self, err: DeserializerError, node: Option<&Node>) -> DeserializerError {
        let err = err.with_key(&self.key);
        match node {
            Some(node) => err.with_source(node.source().clone()),
            None => err,
        }
    }

    /// An "invalid type" error for `node` (which is under our key).
    fn invalid_type(&self, node: &Node, exp: &dyn de::Expected) -> DeserializerError {
        DeserializerError::invalid_type_at(node.unexpected(), exp, node.source().clone(), &self.key)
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
                let node = self.existing_node()?;
                let value = node.$cast().ok_or_else(|| self.invalid_type(node, &$expected))?;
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
        let node = self.existing_node()?;
        match node {
            Node::Integer(i64, _) => visitor.visit_i64(*i64),
            Node::Boolean(bool, _) => visitor.visit_bool(*bool),
            Node::String(str, _) => visitor.visit_borrowed_str(str),
            Node::Seq(seq, _) => visitor.visit_seq(NodeSeqAccess::new(seq)),
            Node::Map(map, _) => visitor.visit_map(CfgMapAccess::new(self.cfg, &self.key, map)),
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
            let node = self.existing_node()?;
            return visitor.visit_map(SourcedMapAccess::new(self, node.source()));
        }

        // An absent struct is a struct with all of its fields absent.
        let node = self.node()?;
        if let Some(node) = node
            && !matches!(node, Node::Map(..))
        {
            return Err(self.invalid_type(node, &visitor));
        }
        visitor
            .visit_map(CfgStructAccess::new(self.cfg, &self.key, fields))
            .map_err(|err| self.locate(err, node))
    }

    fn deserialize_map<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        // An absent map is an empty map.
        let node = self.node()?;
        let access = match node {
            None => CfgMapAccess::empty(self.cfg, &self.key),
            Some(Node::Map(map, _)) => CfgMapAccess::new(self.cfg, &self.key, map),
            Some(node) => return Err(self.invalid_type(node, &visitor)),
        };
        visitor
            .visit_map(access)
            .map_err(|err| self.locate(err, node))
    }

    fn deserialize_option<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        match self.node()? {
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
        let node = self.existing_node()?;
        match node {
            Node::String(str, _) => visitor.visit_enum(str.as_str().into_deserializer()),
            Node::Map(map, _) => {
                let access = CfgMapAccess::new(self.cfg, &self.key, map);
                let deserializer = de::value::MapAccessDeserializer::new(access);
                visitor.visit_enum(deserializer)
            }
            _ => Err(self.invalid_type(node, &"an enum")),
        }
        .map_err(|err| self.locate(err, Some(node)))
    }

    fn deserialize_ignored_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        match self.node()? {
            Some(_) => self.deserialize_any(visitor),
            None => visitor.visit_unit(),
        }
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
/// A [`MapAccess`] yielding those `fields` of a struct which are present under `key.<field>`.
///
/// Missing fields are left to the [`Deserialize`] impl of the struct (so [`Option`]s become
/// [`None`]s, and everything else is a "missing field" error).
struct CfgStructAccess<'a> {
    cfg: &'a DuckCfg,
    key: DottedKey,
    fields: slice::Iter<'static, &'static str>,
    value: Option<DottedKey>,
}

impl<'a> CfgStructAccess<'a> {
    /// Create a new [`CfgStructAccess`].
    fn new(cfg: &'a DuckCfg, key: &DottedKey, fields: &'static [&'static str]) -> Self {
        Self {
            cfg,
            key: key.clone(),
            fields: fields.iter(),
            value: None,
        }
    }
}

impl<'de> MapAccess<'de> for CfgStructAccess<'de> {
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        for &field in self.fields.by_ref() {
            let key = self.key.child(field);
            if self.cfg.inner.get(&key)?.is_some() {
                self.value = Some(key);
                return seed.deserialize(field.into_deserializer()).map(Some);
            }
        }
        Ok(None)
    }

    fn next_value_seed<V>(&mut self, seed: V) -> Result<V::Value, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        let key = self
            .value
            .take()
            .unwrap_or_else(|| panic!("`next_value_seed` without `next_key_seed`"));
        seed.deserialize(CfgDeserializer::new(self.cfg, key))
    }
}

#[derive(Debug)]
/// A [`MapAccess`] yielding every key of a map under `key`, and their values as
/// [`CfgDeserializer`]s under `key.<map key>`.
struct CfgMapAccess<'a> {
    cfg: &'a DuckCfg,
    key: DottedKey,
    iter: Option<hash_map::Iter<'a, String, Node>>,
    value: Option<DottedKey>,
}

impl<'a> CfgMapAccess<'a> {
    /// Create a new [`CfgMapAccess`] over `map`, which is under `key`.
    fn new(cfg: &'a DuckCfg, key: &DottedKey, map: &'a HashMap<String, Node>) -> Self {
        Self {
            cfg,
            key: key.clone(),
            iter: Some(map.iter()),
            value: None,
        }
    }

    /// Create a new [`CfgMapAccess`] for an absent map under `key`.
    fn empty(cfg: &'a DuckCfg, key: &DottedKey) -> Self {
        Self {
            cfg,
            key: key.clone(),
            iter: None,
            value: None,
        }
    }
}

impl<'de> MapAccess<'de> for CfgMapAccess<'de> {
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        let Some((key, _)) = self.iter.as_mut().and_then(Iterator::next) else {
            return Ok(None);
        };
        self.value = Some(self.key.child(key));
        seed.deserialize(BorrowedStrDeserializer::new(key.as_str()))
            .map(Some)
    }

    fn next_value_seed<V>(&mut self, seed: V) -> Result<V::Value, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        let key = self
            .value
            .take()
            .unwrap_or_else(|| panic!("`next_value_seed` without `next_key_seed`"));
        seed.deserialize(CfgDeserializer::new(self.cfg, key))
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

#[cfg(test)]
mod tests {
    use std::collections::HashMap;
    use std::fmt;

    use serde::{Deserialize, de};

    use super::{DottedKey, DuckCfg, Node, Source, Sourced};
    use crate::QuackResult;

    const SOURCE: Source = Source::Builtin;

    fn make_cfg(content: &str) -> DuckCfg {
        let value: serde_yaml_ng::Value = serde_yaml_ng::from_str(content).unwrap();
        assert!(value.is_mapping(), "{value:?} not a mapping");
        DuckCfg {
            inner: Node::from_yaml(value, SOURCE).unwrap().unwrap(),
            ..Default::default()
        }
    }

    fn get<'de, T: Deserialize<'de>>(cfg: &'de DuckCfg, key: &str) -> QuackResult<T> {
        cfg.deserialize(DottedKey::split(key))
    }

    fn err<'de, T: Deserialize<'de> + fmt::Debug>(cfg: &'de DuckCfg, key: &str) -> String {
        get::<T>(cfg, key).unwrap_err().display().to_string()
    }

    #[derive(Deserialize, Eq, PartialEq, Debug)]
    struct Foo {
        bar: String,
        xd: Option<String>,
        nonexistent: Option<i32>,
    }

    #[derive(Deserialize, Eq, PartialEq, Debug)]
    struct A {
        a: i32,
    }

    #[derive(Deserialize, Eq, PartialEq, Debug)]
    struct FooWithA {
        bar: String,
        xd: Option<String>,
        nonexistent: Option<i32>,
        a: A,
    }

    #[derive(Deserialize, Eq, PartialEq, Debug)]
    struct Qux {
        qux: i32,
    }

    #[derive(Deserialize, Eq, PartialEq, Debug, Default)]
    struct AllOptional {
        a: Option<i32>,
        b: Option<A>,
    }

    #[derive(Eq, PartialEq, Debug)]
    enum IntOrString {
        Int(i32),
        String(String),
    }

    impl<'de> de::Deserialize<'de> for IntOrString {
        fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
        where
            D: serde::Deserializer<'de>,
        {
            serde_untagged::UntaggedEnumVisitor::new()
                .expecting("an int or a string")
                .i32(|x| Ok(Self::Int(x)))
                .string(|str| Ok(Self::String(str.into())))
                .deserialize(deserializer)
        }
    }

    const CONTENT: &str = r#"
a: 1
c: xd
d: dx
foo:
  bar: xd
  xd: c
  a:
    a: 1
list: [1, 2, "three"]
"#;

    #[test]
    fn deserializes_values() {
        let cfg = make_cfg(CONTENT);
        assert_eq!(get::<i32>(&cfg, "a").unwrap(), 1);
        assert_eq!(get::<Option<i32>>(&cfg, "a").unwrap(), Some(1));
        assert_eq!(
            get::<Option<Vec<i32>>>(&cfg, "nonexistentkey").unwrap(),
            None
        );
        assert_eq!(
            get::<Foo>(&cfg, "foo").unwrap(),
            Foo {
                bar: "xd".into(),
                xd: Some("c".into()),
                nonexistent: None
            }
        );
        assert_eq!(get::<A>(&cfg, "foo.a").unwrap(), A { a: 1 });
        assert_eq!(
            get::<FooWithA>(&cfg, "foo").unwrap(),
            FooWithA {
                bar: "xd".into(),
                xd: Some("c".into()),
                nonexistent: None,
                a: A { a: 1 },
            }
        );
        assert_eq!(get::<IntOrString>(&cfg, "a").unwrap(), IntOrString::Int(1));
        assert_eq!(
            get::<IntOrString>(&cfg, "c").unwrap(),
            IntOrString::String("xd".into())
        );
        assert_eq!(
            get::<Sourced<IntOrString>>(&cfg, "a").unwrap(),
            Sourced {
                value: IntOrString::Int(1),
                source: SOURCE
            }
        );
        assert_eq!(
            get::<Vec<Sourced<IntOrString>>>(&cfg, "list").unwrap()[2],
            Sourced {
                value: IntOrString::String("three".into()),
                source: SOURCE
            }
        );
        assert_eq!(
            get::<Option<IntOrString>>(&cfg, "nonexistentkey").unwrap(),
            None
        );
    }

    #[test]
    fn absent_tables_are_empty() {
        let cfg = make_cfg(CONTENT);
        // A struct with only optional fields exists, even if its table does not.
        assert_eq!(
            get::<AllOptional>(&cfg, "nonexistent").unwrap(),
            AllOptional::default()
        );
        assert_eq!(
            get::<AllOptional>(&cfg, "foo.nonexistent.deeper").unwrap(),
            AllOptional::default()
        );
        // But an optional struct does not.
        assert_eq!(
            get::<Option<AllOptional>>(&cfg, "nonexistent").unwrap(),
            None
        );
        // A missing map is empty.
        assert!(
            get::<HashMap<String, i32>>(&cfg, "nonexistent")
                .unwrap()
                .is_empty()
        );
    }

    #[test]
    fn errors_name_their_keys() {
        let cfg = make_cfg(CONTENT);
        assert_eq!(
            err::<FooWithA>(&cfg, "a"),
            "failed to deserialize the key `a` from the builtin configuration: invalid type: integer `1`, expected struct FooWithA"
        );
        assert_eq!(
            err::<IntOrString>(&cfg, "foo"),
            "failed to deserialize the key `foo` from the builtin configuration: invalid type: map, expected an int or a string"
        );
        // The innermost key is reported.
        assert_eq!(
            err::<HashMap<String, String>>(&cfg, "foo.a"),
            "failed to deserialize the key `foo.a.a` from the builtin configuration: invalid type: integer `1`, expected a string"
        );
        // Sequence elements have no keys, so the key of the sequence is reported.
        assert_eq!(
            err::<Vec<i32>>(&cfg, "list"),
            "failed to deserialize the key `list` from the builtin configuration: invalid type: string \"three\", expected an integer"
        );
        // A missing required field of a present table.
        assert_eq!(
            err::<Qux>(&cfg, "foo"),
            "failed to deserialize the key `foo` from the builtin configuration: missing field `qux`"
        );
        // A missing required field of an absent table.
        assert_eq!(
            err::<A>(&cfg, "nonexistent"),
            "failed to deserialize the key `nonexistent`: missing field `a`"
        );
        // A missing required value.
        assert_eq!(
            err::<i32>(&cfg, "foo.nonexistent"),
            "failed to deserialize the key `foo` from the builtin configuration: missing field `nonexistent`"
        );
        assert_eq!(err::<i32>(&cfg, "nonexistent"), "missing key `nonexistent`");
        // A part of the key is not a table.
        assert_eq!(
            err::<Option<i32>>(&cfg, "a.b"),
            "failed to deserialize the key `a` from the builtin configuration: invalid type: integer `1`, expected a table"
        );
    }
}
