// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`Node`]-based deserialization.
//!
//! This is old deserialization method. You can get here through [`NodeSeqAccess`] created in
//! [`CfgDeserializer::deserialize_any`]. Since our [`DottedKey`] API does not allow to index into a
//! list (yet), we need to have a fallback to a [`Node`]-based deserialization.
//!
//! [`DottedKey`]: crate::duck_context::dotted_key::DottedKey
//! [`Source`]: crate::duck_context::Source
//! [`CfgDeserializer`]: super::CfgDeserializer
//! [`CfgDeserializer::deserialize_any`]: super::CfgDeserializer::deserialize_any

use std::borrow::Cow;
use std::collections::{HashMap, hash_map};
use std::slice;

use serde::de::{self, DeserializeSeed, IntoDeserializer, MapAccess, SeqAccess, Visitor};
use serde::{Deserializer, forward_to_deserialize_any};

use super::error::DeserializerError;
use super::{SOURCED_FIELDS, SOURCED_NAME, SourcedMapAccess};
use crate::duck_context::Node;

#[derive(Debug)]
/// A deserializer of a single [`Node`].
pub(super) struct NodeDeserializer<'a> {
    pub(super) node: &'a Node,
}

/// Forward a simple deserialize method to a cast on the [`Node`].
macro_rules! forward_to_node {
    ($($serde:ident $visit:ident $cast:ident $expected:literal)*) => {
        $(
            fn $serde<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                let value = self.node
                            .$cast()
                            .ok_or_else(|| {
                                DeserializerError::invalid_type(
                                    self.node.unexpected(),
                                    &$expected,
                                    self.node.source().clone()
                                )
                            })?;
                visitor.$visit(value).map_err(|err: DeserializerError| err.with_source(self.node.source().clone()))
            }
        )*
    };
}

impl<'de> Deserializer<'de> for NodeDeserializer<'de> {
    type Error = DeserializerError;

    fn deserialize_any<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        match self.node {
            Node::Integer(i64, _) => visitor.visit_i64(*i64),
            Node::Boolean(bool, _) => visitor.visit_bool(*bool),
            Node::String(str, _) => visitor.visit_str(str),
            Node::Seq(seq, _) => visitor.visit_seq(NodeSeqAccess::new(seq)),
            Node::Map(map, _) => visitor.visit_map(NodeMapAccess::new(map)),
        }
        .map_err(|err: DeserializerError| err.with_source(self.node.source().clone()))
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
            let source = self.node.source();
            visitor.visit_map(SourcedMapAccess::new(self, Cow::Borrowed(source)))
        } else {
            self.deserialize_any(visitor)
        }
    }

    fn deserialize_option<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        // A node always exists, `null`s are dropped while parsing.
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
                let access = NodeMapAccess::new(map);
                let deserializer = de::value::MapAccessDeserializer::new(access);
                visitor.visit_enum(deserializer)
            }
            _ => Err(DeserializerError::invalid_type(
                self.node.unexpected(),
                &"an enum",
                self.node.source().clone(),
            )),
        }
        .map_err(|err: DeserializerError| err.with_source(self.node.source().clone()))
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
/// A [`SeqAccess`] yielding [`NodeDeserializer`]s.
pub(super) struct NodeSeqAccess<'a> {
    iter: slice::Iter<'a, Node>,
}

impl<'a> NodeSeqAccess<'a> {
    /// Create a new [`NodeSeqAccess`].
    pub(super) fn new(slice: &'a [Node]) -> Self {
        Self { iter: slice.iter() }
    }
}

impl<'de> SeqAccess<'de> for NodeSeqAccess<'de> {
    type Error = DeserializerError;

    fn next_element_seed<T>(&mut self, seed: T) -> Result<Option<T::Value>, Self::Error>
    where
        T: DeserializeSeed<'de>,
    {
        match self.iter.next() {
            Some(node) => seed.deserialize(NodeDeserializer { node }).map(Some),
            None => Ok(None),
        }
    }
}

#[derive(Debug)]
/// A [`MapAccess`] yielding [`NodeDeserializer`]s.
struct NodeMapAccess<'a> {
    iter: hash_map::Iter<'a, String, Node>,
    value: Option<&'a Node>,
}

impl<'a> NodeMapAccess<'a> {
    /// Create a new [`NodeMapAccess`].
    fn new(map: &'a HashMap<String, Node>) -> Self {
        Self {
            iter: map.iter(),
            value: None,
        }
    }
}

impl<'de> MapAccess<'de> for NodeMapAccess<'de> {
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        match self.iter.next() {
            Some((key, value)) => {
                self.value = Some(value);
                seed.deserialize(key.as_str().into_deserializer()).map(Some)
            }
            None => Ok(None),
        }
    }

    fn next_value_seed<V>(&mut self, seed: V) -> Result<V::Value, Self::Error>
    where
        V: DeserializeSeed<'de>,
    {
        let node = self
            .value
            .take()
            .unwrap_or_else(|| panic!("`next_value_seed` without `next_key_seed`"));

        seed.deserialize(NodeDeserializer { node })
    }
}
