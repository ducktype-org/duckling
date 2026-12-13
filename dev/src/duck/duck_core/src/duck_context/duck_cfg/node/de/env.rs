use std::borrow::Cow;

use serde::de::value::StrDeserializer;
use serde::de::{self, DeserializeSeed, IntoDeserializer, MapAccess, Visitor};
use serde::{Deserializer, forward_to_deserialize_any};

use crate::duck_context::de::error::DeserializerError;
use crate::duck_context::de::{NodeSeqAccess, SOURCED_FIELDS, SOURCED_NAME, SourcedMapAccess};
use crate::duck_context::dotted_key::DottedKey;
use crate::duck_context::{DuckCfg, Env, Node};

#[derive(Debug)]
/// A deserializer of the value under a [`DottedKey`] of a [`DuckCfg`].
///
/// See [the module level documentation](self) for more information.
pub struct CfgEnvDeserializer<'a> {
    cfg: &'a DuckCfg,
    env: &'a Env,
    key: DottedKey,
}

impl<'a> CfgEnvDeserializer<'a> {
    /// Create a new [`CfgDeserializer`] for the value under `key`.
    pub fn new(cfg: &'a DuckCfg, env: &'a Env, key: DottedKey) -> Self {
        Self { cfg, env, key }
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
        Self::new(self.cfg, self.env, self.key.clone().child(part))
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

    fn not_found(self) -> DeserializerError {
        DeserializerError::missing(self.key)
    }
}

/// Forward a simple deserialize method to a cast on the [`Node`] under the key.
macro_rules! forward_to_node_env {
    ($($serde:ident $visit_node:ident $visit_env:ident $cast:ident $expected:literal)*) => {
        $(
            fn $serde<V>(self, visitor: V) -> Result<V::Value, Self::Error>
            where
                V: Visitor<'de>,
            {
                let node = self.maybe_node()?;
                let value = match node {
                    Some(node) => {
                        let Some(node) = node.$cast() else {
                            return Err(self.invalid_type(node, &$expected))
                        };
                        node
                    },
                    None => {
                        let Some(env) = self.env.$visit_env(self.key.as_env_key()) else {
                            return Err(self.not_found())
                        };
                        env
                    }
                };
                visitor.$visit_node(value)//.map_err(|err| self.locate(err, Some(node)))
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
        let node = self.node()?;
        match node {
            Node::Integer(i64, _) => visitor.visit_i64(*i64),
            Node::Boolean(bool, _) => visitor.visit_bool(*bool),
            Node::String(str, _) => visitor.visit_str(str),
            Node::Seq(seq, _) => visitor.visit_seq(NodeSeqAccess::new(seq)),
            Node::Map(map, _) => visitor.visit_map(CfgEnvMapAccess::new(
                &self,
                map.keys().map(Cow::Borrowed),
            )),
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
            visitor.visit_map(SourcedMapAccess::new(self, source))
        } else {
            self.deserialize_map(visitor)
        }
    }

    fn deserialize_map<V>(self, visitor: V) -> Result<V::Value, Self::Error>
    where
        V: Visitor<'de>,
    {
        let node = self.maybe_node()?;
        let keys = match node {
            // An absent map is an empty map.
            None => None,
            Some(Node::Map(map, _)) => Some(map.keys()),
            Some(node) => return Err(self.invalid_type(node, &"a table")),
        };
        let env_prefix = self.key.as_env_key_prefix();
        let env_keys = self.env.all_with_prefix(&env_prefix).map(|env| {
            let suffix = env.strip_prefix(&env_prefix).unwrap_or(env);
            Cow::Owned(suffix.replace("_", "-").to_lowercase())
        });
        let all_keys = keys
            .into_iter()
            .flatten()
            .map(Cow::Borrowed)
            .chain(env_keys);
        visitor
            .visit_map(CfgEnvMapAccess::new(&self, all_keys))
            .map_err(|err| self.locate(err, node))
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

    forward_to_node_env! {
        deserialize_bool visit_bool get_bool as_bool "a boolean"
        deserialize_i8 visit_i64 get_i64 as_i64 "an integer"
        deserialize_i16 visit_i64 get_i64 as_i64 "an integer"
        deserialize_i32 visit_i64 get_i64 as_i64 "an integer"
        deserialize_i64 visit_i64 get_i64 as_i64 "an integer"
        deserialize_u8 visit_i64 get_i64 as_i64 "an integer"
        deserialize_u16 visit_i64 get_i64 as_i64 "an integer"
        deserialize_u32 visit_i64 get_i64 as_i64 "an integer"
        deserialize_u64 visit_i64 get_i64 as_i64 "an integer"
        deserialize_str visit_borrowed_str get as_str "a string"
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
                let access = CfgEnvMapAccess::new(&self, map.keys().map(Cow::Borrowed));
                visitor.visit_enum(de::value::MapAccessDeserializer::new(access))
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
/// A [`MapAccess`] yielding the `keys` of a table, and their values as [`CfgDeserializer`]s of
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
    /// Create a new [`CfgMapAccess`] over the `keys` of the table deserialized by `de`.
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
    I: Iterator<Item = Cow<'de, String>>,
{
    type Error = DeserializerError;

    fn next_key_seed<K>(&mut self, seed: K) -> Result<Option<K::Value>, Self::Error>
    where
        K: DeserializeSeed<'de>,
    {
        let Some(part) = self.keys.next() else {
            return Ok(None);
        };
        self.value = Some(self.de.child(part.as_str()));
        seed.deserialize(StrDeserializer::new(part.as_str()))
            .map(Some)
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
