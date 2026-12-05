// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! A single config node.
//!
//! For nuances about deserialization, see [`de`].

use std::collections::HashMap;
use std::path::PathBuf;
use std::{fmt, io};

use serde::Deserialize;
use tracing::{debug, trace};

use crate::util::filesystem::read_from_path_to_string;
use crate::{QuackError, QuackResult, QuackResultContext, qp_bail, qp_bail_internal, qp_err};

pub mod de;
mod error;
pub use de::Sourced;

#[derive(Debug, Clone, Eq, PartialEq, Hash, Default)]
/// Source of the [`Node`].
pub enum Source {
    /// This is a builtin value.
    #[default]
    Builtin,
    /// We've loaded this value from the given path.
    Path(PathBuf),
}

impl fmt::Display for Source {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Builtin => write!(f, "builtin source"),
            Self::Path(path_buf) => write!(f, "file at `{}`", path_buf.display()),
        }
    }
}

#[derive(Debug, Clone, Eq, PartialEq)]
/// A node in a user's config file.
pub enum Node {
    Integer(i64, Source),
    Boolean(bool, Source),
    String(String, Source),
    Seq(Vec<Node>, Source),
    Map(HashMap<String, Node>, Source),
}

impl Default for Node {
    fn default() -> Self {
        Self::Map(Default::default(), Default::default())
    }
}

impl Node {
    /// Try to parse a [`Node`] from the given path.
    ///
    /// If there was no file, returns [`None`].
    ///
    /// Always returns [`Node::Map`].
    pub fn from_path(path: PathBuf) -> QuackResult<Option<Self>> {
        trace!("parsing the user config at `{}`", path.display());
        let content = match read_from_path_to_string(&path) {
            Ok(string) => string,
            Err(e) => {
                if let Some(err) = e.downcast_ref_in_chain::<io::Error>()
                    && err.kind() == io::ErrorKind::NotFound
                {
                    trace!("no user config at `{}`", path.display());
                    return Ok(None);
                } else {
                    return Err(e).context(format!(
                        "failed to read the user config at `{}`",
                        path.display()
                    ));
                }
            }
        };

        debug!("found user config at `{}`", path.display());
        let content: serde_yaml_ng::Value =
            serde_yaml_ng::from_str(&content).with_context(|| {
                format!(
                    "failed to parse the user config at `{}` into a YAML value",
                    path.display()
                )
            })?;
        match content {
            serde_yaml_ng::Value::Mapping(..) => {}
            // Make empty files work.
            serde_yaml_ng::Value::Null => return Ok(None),
            _ => qp_bail!("user config at `{}` is not a YAML table", path.display()),
        };
        let source = Source::Path(path);
        Self::from_yaml(content, source.clone())
            .with_context(|| format!("failed to parse the configuration from the {source}"))
    }

    /// Create a [`Node`] from a YAML [`Value`].
    ///
    /// [`Value`]: serde_yaml_ng::Value
    #[track_caller]
    fn from_yaml(value: serde_yaml_ng::Value, source: Source) -> QuackResult<Option<Self>> {
        match value {
            serde_yaml_ng::Value::Null => Ok(None),
            serde_yaml_ng::Value::Bool(bool) => Ok(Some(Self::Boolean(bool, source))),
            serde_yaml_ng::Value::Number(number) => {
                if let Some(i64) = number.as_i64() {
                    return Ok(Some(Self::Integer(i64, source)));
                }
                let ty = if number.is_u64() {
                    "an unsigned integer"
                } else if number.is_f64() {
                    "a float"
                } else {
                    unreachable!("unknown YAML number type `{number:?}` from the {source}")
                };

                Err(add_note_about_source(
                    qp_err!("{ty} is an unsupported YAML number"),
                    &source,
                ))
            }
            serde_yaml_ng::Value::String(str) => Ok(Some(Self::String(str, source))),
            serde_yaml_ng::Value::Sequence(seq) => {
                let list = seq
                    .into_iter()
                    .flat_map(|value| Self::from_yaml(value, source.clone()).transpose())
                    .collect::<QuackResult<Vec<_>>>()?;
                Ok(Some(Self::Seq(list, source)))
            }
            serde_yaml_ng::Value::Mapping(map) => {
                let map = map
                    .into_iter()
                    .map(|(key, value)| {
                        let serde_yaml_ng::Value::String(key) = key else {
                            return Err(add_note_about_source(
                                qp_err!(
                                    "{} as a key in a YAML mapping is unsupported",
                                    describe_yaml(&key)
                                ),
                                &source,
                            ));
                        };
                        let value = Self::from_yaml(value, source.clone())?;
                        Ok((key, value))
                    })
                    .filter_map(|result| {
                        let (key, value) = match result {
                            Ok((key, value)) => (key, value),
                            Err(e) => return Some(Err(e)),
                        };
                        let value = value?;
                        Some(Ok((key, value)))
                    })
                    .collect::<QuackResult<HashMap<_, _>>>()?;
                Ok(Some(Self::Map(map, source)))
            }
            serde_yaml_ng::Value::Tagged(..) => Err(add_note_about_source(
                qp_err!("YAML tags are unsupported"),
                &source,
            )),
        }
    }

    /// Get the [`Source`] of this [`Node`].
    pub fn source(&self) -> &Source {
        match self {
            Node::Integer(_, source)
            | Node::Boolean(_, source)
            | Node::String(_, source)
            | Node::Seq(_, source)
            | Node::Map(_, source) => source,
        }
    }

    /// Try to deserialize a `T` from the given `key`.
    ///
    /// Returns [`None`] if the key was not found.
    ///
    /// Use [`deserialize_or_default`] if you want a fallback.
    ///
    /// [`deserialize_or_default`]: Self::deserialize_or_default
    pub fn deserialize<'de, T>(&'de self, key: &str) -> QuackResult<Option<T>>
    where
        T: Deserialize<'de>,
    {
        let node = match self.get(key)? {
            Some(node) => node,
            None => return Ok(None),
        };

        T::deserialize(de::NodeDeserializer { node })
            .map_err(Into::into)
            .map(Some)
    }

    /// Try to deserialize `T` from the given `key`.
    ///
    /// If `key` was not found, returns `Ok(Default::default())`.
    pub fn deserialize_or_default<'de, T>(&'de self, key: &str) -> QuackResult<T>
    where
        T: Deserialize<'de> + Default,
    {
        let value = self.deserialize(key)?.unwrap_or_default();
        Ok(value)
    }

    #[track_caller]
    /// Get the value from the dotted key.
    fn get(&self, key: &str) -> QuackResult<Option<&Node>> {
        trace!(%key, ?self);
        if key.is_empty() {
            qp_bail_internal!("empty key in `get`")
        }
        let parts = key.split('.').collect::<Vec<_>>();
        let [ref parts @ .., last] = parts[..] else {
            unreachable!(
                "we've just asserted that the key is not empty, so split should return at least one element"
            )
        };
        let mut current = match self {
            Node::Map(map, _) => map,
            _ => unreachable!("Node {self:?} is not a map"),
        };
        for (i, &part) in parts.iter().enumerate() {
            if part.is_empty() {
                return Err(make_empty_key_fragment_error(i, key));
            }
            let Some(next) = current.get(part) else {
                debug!(
                    table = %part,
                    chain = ?parts[0..=i],
                    "there is no table in chain",
                );
                return Ok(None);
            };
            let Node::Map(next, _) = next else {
                return Err(add_note_about_source(
                    qp_err!(
                        "in the chain `{}` expected a table, not {}",
                        parts[0..=i].join("."),
                        describe_node_with_article(next)
                    ),
                    next.source(),
                ));
            };
            current = next;
        }
        Ok(current.get(last))
    }

    /// Try to cast this [`Node`] to an [`i64`].
    pub fn as_i64(&self) -> Option<i64> {
        match self {
            Self::Integer(i64, _) => Some(*i64),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`bool`].
    pub fn as_bool(&self) -> Option<bool> {
        match self {
            Self::Boolean(bool, _) => Some(*bool),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`str`].
    pub fn as_str(&self) -> Option<&str> {
        match self {
            Self::String(string, _) => Some(string),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a slice.
    pub fn as_seq(&self) -> Option<&[Node]> {
        match self {
            Self::Seq(seq, _) => Some(seq),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`HashMap`].
    pub fn as_map(&self) -> Option<&HashMap<String, Node>> {
        match self {
            Self::Map(map, _) => Some(map),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`String`].
    pub fn as_str_mut(&mut self) -> Option<&mut String> {
        match self {
            Self::String(string, _) => Some(string),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`Vec`].
    pub fn as_seq_mut(&mut self) -> Option<&mut Vec<Node>> {
        match self {
            Self::Seq(seq, _) => Some(seq),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`HashMap`].
    pub fn as_map_mut(&mut self) -> Option<&mut HashMap<String, Node>> {
        match self {
            Self::Map(map, _) => Some(map),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`String`].
    pub fn to_string(self) -> Option<String> {
        match self {
            Self::String(string, _) => Some(string),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`Vec`].
    pub fn to_seq(self) -> Option<Vec<Node>> {
        match self {
            Self::Seq(seq, _) => Some(seq),
            _ => None,
        }
    }

    /// Try to cast this [`Node`] to a [`HashMap`].
    pub fn to_map(self) -> Option<HashMap<String, Node>> {
        match self {
            Self::Map(map, _) => Some(map),
            _ => None,
        }
    }

    /// Try to merge this [`Node`] with another.
    /// Some rules:
    /// * if there's a type mismatch, an error is returned,
    /// * integers, booleans, and strings are *unchanged*,
    /// * lists are merged,
    /// * for maps, if a key is:
    ///   * in both maps, we [`merge`] their values,
    ///   * in `other` but not in `self`, we insert a new value,
    ///   * in `self` but not in `other`, we do nothing.
    pub fn merge(&mut self, other: Self) -> QuackResult<()> {
        match (self, other) {
            // Ignore
            (Self::Integer(..), Self::Integer(..))
            | (Self::Boolean(..), Self::Boolean(..))
            | (Self::String(..), Self::String(..)) => Ok(()),
            // Merge
            (Self::Seq(this_seq, _), Self::Seq(other_seq, _)) => {
                this_seq.extend(other_seq);
                Ok(())
            }
            (Self::Map(this_map, _), Self::Map(other_map, _)) => {
                for (other_key, other_value) in other_map {
                    if let Some(this_value) = this_map.get_mut(&other_key) {
                        this_value.merge(other_value)?;
                    } else {
                        this_map.insert(other_key, other_value);
                    }
                }
                Ok(())
            }
            (this, other) => {
                qp_bail!(
                    "expected {} (from the {}), but got {} (from the {})",
                    describe_node_with_article(this),
                    this.source(),
                    describe_node_with_article(&other),
                    other.source()
                )
            }
        }
    }
}

/// Describe [`Value`] without an article.
///
/// [`Value`]: serde_yaml_ng::Value
fn describe_yaml(value: &serde_yaml_ng::Value) -> &'static str {
    match value {
        serde_yaml_ng::Value::Null => "null",
        serde_yaml_ng::Value::Bool(..) => "boolean",
        serde_yaml_ng::Value::Number(n) => {
            if n.is_f64() {
                "float"
            } else if n.is_u64() {
                "positive integer"
            } else {
                "integer"
            }
        }
        serde_yaml_ng::Value::String(..) => "string",
        serde_yaml_ng::Value::Sequence(..) => "array",
        serde_yaml_ng::Value::Mapping(..) => "table",
        serde_yaml_ng::Value::Tagged(..) => "tagged value",
    }
}

/// Describe [`Node`] with a correct article.
fn describe_node_with_article(node: &Node) -> &'static str {
    match node {
        Node::Integer(..) => "an integer",
        Node::Boolean(..) => "a boolean",
        Node::String(..) => "a string",
        Node::Seq(..) => "a sequence",
        Node::Map(..) => "a map",
    }
}

/// Make an error message, if i-th part of the key is empty (there are two consecutive dots).
fn make_empty_key_fragment_error(mut i: usize, key: &str) -> QuackError {
    i += 1;
    let last_two = i % 100;
    let digit = last_two % 10;
    let decimal = last_two - digit;
    let suffix = match digit {
        1 if decimal != 10 => "st",
        2 if decimal != 10 => "nd",
        3 if decimal != 10 => "rd",
        _ => "th",
    };
    qp_err!("{i}{suffix} part of the key `{key}` is empty")
}

/// Add a note about source to the [`QuackError`].
fn add_note_about_source(mut err: QuackError, source: &Source) -> QuackError {
    err.add_note(format!("encountered in the {source}"));
    err
}

#[cfg(test)]
mod tests {
    use super::*;

    const SOURCE: Source = Source::Builtin;

    fn make_node(content: &str) -> Node {
        let value: serde_yaml_ng::Value = serde_yaml_ng::from_str(content).unwrap();
        assert!(value.is_mapping(), "{value:?} not a mapping");
        Node::from_yaml(value, SOURCE).unwrap().unwrap()
    }

    #[test]
    fn test_empty() {
        let node = Node::default();
        let value = node.get("a").unwrap();
        assert_eq!(value, None);
    }

    #[test]
    fn test_basic() {
        let node = make_node(
            r#"
a: 1
c: xd
foo:
  bar: xd
  xd: c
  a:
    a: 1
"#,
        );
        let a = node.get("foo.a.a").unwrap().unwrap();
        assert_eq!(a, &Node::Integer(1, SOURCE));
        let c = node.get("c").unwrap().unwrap();
        assert_eq!(c, &Node::String("xd".into(), SOURCE));
    }

    #[test]
    fn deserializer_tests() {
        use serde::de;

        let node = make_node(
            r#"

a: 1
c: xd
d: dx
foo:
  bar: xd
  xd: c
  a:
    a: 1
"#,
        );
        let a = node.deserialize::<i32>("a").unwrap();
        assert_eq!(a, Some(1));
        let empty = node.deserialize::<Vec<i32>>("nonexistentkey").unwrap();
        assert_eq!(empty, None);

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

        let foo = node.deserialize::<Foo>("foo").unwrap();
        assert_eq!(
            foo,
            Some(Foo {
                bar: "xd".into(),
                xd: Some("c".into()),
                nonexistent: None
            })
        );

        let a = node.deserialize::<A>("foo.a").unwrap();
        assert_eq!(a, Some(A { a: 1 }));

        let fooa = node.deserialize::<FooWithA>("foo").unwrap();
        assert_eq!(
            fooa,
            Some(FooWithA {
                bar: "xd".into(),
                xd: Some("c".into()),
                nonexistent: None,
                a: A { a: 1 },
            })
        );

        let err = node.deserialize::<FooWithA>("a").unwrap_err();
        assert_eq!(
            err.display().to_string(),
            "failed to deserialize a key from the builtin source: invalid type: integer `1`, expected struct FooWithA"
        );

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

        let a = node.deserialize::<IntOrString>("a").unwrap();
        assert_eq!(a, Some(IntOrString::Int(1)));
        let c = node.deserialize::<IntOrString>("c").unwrap();
        assert_eq!(c, Some(IntOrString::String("xd".into())));

        let a = node.deserialize::<Sourced<IntOrString>>("a").unwrap();
        assert_eq!(
            a,
            Some(Sourced {
                value: IntOrString::Int(1),
                source: SOURCE
            })
        );

        let err = node.deserialize::<IntOrString>("foo").unwrap_err();
        assert_eq!(
            err.display().to_string(),
            "failed to deserialize a key from the builtin source: invalid type: map, expected an int or a string"
        );

        let value = node.deserialize::<IntOrString>("nonexistentkey").unwrap();
        assert_eq!(value, None);
    }

    #[test]
    fn alias_errors_name_their_file_once() {
        use crate::duck_context::Alias;

        let make_node_from = |content: &str| {
            let value: serde_yaml_ng::Value = serde_yaml_ng::from_str(content).unwrap();
            Node::from_yaml(value, Source::Path(PathBuf::from("/config.yaml")))
                .unwrap()
                .unwrap()
        };

        // A bad element of a list.
        let node = make_node_from("aliases:\n  bu: [1]\n");
        let err = node.deserialize::<Alias>("aliases.bu").unwrap_err();
        assert_eq!(
            err.display().to_string(),
            "failed to deserialize a key from the file at `/config.yaml`: invalid type: integer `1`, expected a string"
        );

        // A bad scalar, with no list around it.
        let node = make_node_from("aliases:\n  st: 5\n");
        let err = node.deserialize::<Alias>("aliases.st").unwrap_err();
        assert_eq!(
            err.display().to_string(),
            "failed to deserialize a key from the file at `/config.yaml`: invalid type: integer `5`, expected a string or a list of strings"
        );

        let alias = node.deserialize::<Alias>("aliases.nonexistent").unwrap();
        assert!(alias.is_none());
    }
}
