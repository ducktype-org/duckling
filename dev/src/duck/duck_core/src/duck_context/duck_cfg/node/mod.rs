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

use crate::duck_context::Env;
use crate::util::filesystem::read_from_path_to_string;
use crate::{QuackError, QuackResult, QuackResultContext, qp_bail, qp_bail_internal, qp_err};

pub mod de;
pub use de::Sourced;

#[derive(Debug, Clone, Eq, PartialEq, Hash, Default)]
/// Source of the [`Node`].
pub enum Source {
    /// This is a builtin value.
    #[default]
    Builtin,
    /// We've loaded this value from the given path.
    Path(PathBuf),
    /// We've loaded this value from the environment variable with the given name.
    Env(String),
}

impl fmt::Display for Source {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Builtin => write!(f, "builtin source"),
            Self::Path(path_buf) => write!(f, "file at `{}`", path_buf.display()),
            Self::Env(name) => write!(f, "environment variable `{name}`"),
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
        debug!("parsing the user config at `{}`", path.display());
        let content = match read_from_path_to_string(&path) {
            Ok(string) => string,
            Err(e) => {
                if let Some(err) = e.downcast_ref_in_chain::<io::Error>()
                    && err.kind() == io::ErrorKind::NotFound
                {
                    debug!("no user config at `{}`", path.display());
                    return Ok(None);
                } else {
                    return Err(e).context(format!(
                        "failed to read the user config at `{}`",
                        path.display()
                    ));
                }
            }
        };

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
    /// Keys missing from this [`Node`] are read from the environment variables in `env` (see
    /// [`de`]); [`None`] reads no variables. Returns [`None`] if the key was found in neither.
    ///
    /// Use [`deserialize_or_default`] if you want a fallback.
    ///
    /// [`deserialize_or_default`]: Self::deserialize_or_default
    pub fn deserialize<'de, T>(&'de self, key: &str, env: Option<&Env>) -> QuackResult<Option<T>>
    where
        T: Deserialize<'de>,
    {
        let node = match (self.get(key)?, env) {
            (Some(node), _) => node,
            (None, Some(env)) => {
                return de::deserialize_from_env(env, key)
                    .context("failed to parse the configuration from the environment variables");
            }
            (None, None) => return Ok(None),
        };

        let deserializer = match env {
            Some(env) => de::NodeDeserializer::with_env(node, env, key),
            None => de::NodeDeserializer::new(node),
        };
        T::deserialize(deserializer)
            // @TODO: #4243 Move this to `de.rs` (and make more precise).
            // Also use internal errors when appropriate.
            .with_context(|| {
                format!(
                    "failed to parse the configuration from the {}",
                    self.source()
                )
            })
            .map(Some)
    }

    /// Try to deserialize `T` from the given `key`, like [`deserialize`].
    ///
    /// If `key` was not found, returns `Ok(Default::default())`.
    ///
    /// [`deserialize`]: Self::deserialize
    pub fn deserialize_or_default<'de, T>(&'de self, key: &str, env: Option<&Env>) -> QuackResult<T>
    where
        T: Deserialize<'de> + Default,
    {
        let value = self.deserialize(key, env)?.unwrap_or_default();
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
        // cSpell:disable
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
        let a = node.deserialize::<i32>("a", None).unwrap();
        assert_eq!(a, Some(1));
        let empty = node
            .deserialize::<Vec<i32>>("nonexistentkey", None)
            .unwrap();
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

        let foo = node.deserialize::<Foo>("foo", None).unwrap();
        assert_eq!(
            foo,
            Some(Foo {
                bar: "xd".into(),
                xd: Some("c".into()),
                nonexistent: None
            })
        );

        let a = node.deserialize::<A>("foo.a", None).unwrap();
        assert_eq!(a, Some(A { a: 1 }));

        let fooa = node.deserialize::<FooWithA>("foo", None).unwrap();
        assert_eq!(
            fooa,
            Some(FooWithA {
                bar: "xd".into(),
                xd: Some("c".into()),
                nonexistent: None,
                a: A { a: 1 },
            })
        );

        let err = node.deserialize::<FooWithA>("a", None).unwrap_err();
        assert_eq!(
            err.to_string(),
            "failed to parse the configuration from the builtin source
invalid type: integer `1`, expected struct FooWithA"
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

        let a = node.deserialize::<IntOrString>("a", None).unwrap();
        assert_eq!(a, Some(IntOrString::Int(1)));
        let c = node.deserialize::<IntOrString>("c", None).unwrap();
        assert_eq!(c, Some(IntOrString::String("xd".into())));

        let a = node.deserialize::<Sourced<IntOrString>>("a", None).unwrap();
        assert_eq!(
            a,
            Some(Sourced {
                value: IntOrString::Int(1),
                source: SOURCE
            })
        );

        let err = node.deserialize::<IntOrString>("foo", None).unwrap_err();
        assert_eq!(
            err.to_string(),
            "failed to parse the configuration from the builtin source
invalid type: map, expected an int or a string"
        );

        let value = node
            .deserialize::<IntOrString>("nonexistentkey", None)
            .unwrap();
        assert_eq!(value, None);
    }

    fn make_env<const N: usize>(vars: [(&str, &str); N]) -> Env {
        vars.into_iter()
            .map(|(key, value)| (key.into(), value.into()))
            .collect()
    }

    #[derive(Deserialize, Eq, PartialEq, Debug, Default)]
    #[serde(rename_all = "kebab-case")]
    struct Typos {
        max: Option<i64>,
        max_fix_dist: Option<u64>,
        name: Option<String>,
        enabled: Option<bool>,
    }

    #[derive(Deserialize, Eq, PartialEq, Debug, Default)]
    struct Security {
        typos: Option<Typos>,
        level: Option<u8>,
    }

    #[test]
    fn env_var_names() {
        assert_eq!(
            de::env_var_name("security.typos.max-fix-dist"),
            "DUCK_SECURITY_TYPOS_MAX_FIX_DIST"
        );
        assert_eq!(de::env_var_name("network"), "DUCK_NETWORK");
    }

    #[test]
    fn env_fills_missing_options() {
        let node = make_node(
            r#"
security:
  typos:
    max: 1
"#,
        );
        let env = make_env([
            // The file wins.
            ("DUCK_SECURITY_TYPOS_MAX", "2"),
            ("DUCK_SECURITY_TYPOS_MAX_FIX_DIST", "3"),
            ("DUCK_SECURITY_TYPOS_NAME", "duckling"),
            ("DUCK_SECURITY_LEVEL", "4"),
            // Unknown keys are ignored.
            ("DUCK_SECURITY_TYPOS_UNKNOWN", "5"),
        ]);
        let security = node
            .deserialize::<Security>("security", Some(&env))
            .unwrap();
        assert_eq!(
            security,
            Some(Security {
                typos: Some(Typos {
                    max: Some(1),
                    max_fix_dist: Some(3),
                    name: Some("duckling".into()),
                    enabled: None,
                }),
                level: Some(4),
            })
        );

        // Without the environment, the missing keys stay `None`.
        let security = node.deserialize::<Security>("security", None).unwrap();
        let typos = security.unwrap().typos.unwrap();
        assert_eq!(typos.max_fix_dist, None);
        assert_eq!(typos.name, None);
    }

    #[test]
    fn env_makes_missing_tables() {
        let node = Node::default();
        let env = make_env([("DUCK_SECURITY_TYPOS_MAX_FIX_DIST", "3")]);
        let security = node
            .deserialize::<Security>("security", Some(&env))
            .unwrap();
        assert_eq!(
            security,
            Some(Security {
                typos: Some(Typos {
                    max_fix_dist: Some(3),
                    ..Default::default()
                }),
                level: None,
            })
        );

        // Nothing is set, so there is no table.
        let env = make_env([("DUCK_SECURITYX", "1"), ("DUCK_NETWORK_URL", "x")]);
        let security = node
            .deserialize::<Security>("security", Some(&env))
            .unwrap();
        assert_eq!(security, None);
    }

    #[test]
    fn env_variable_of_a_longer_sibling_is_not_a_table() {
        let node = make_node("typos: {}");
        // `DUCK_TYPOS_MAX_FIX_DIST` starts with `DUCK_TYPOS_MAX_`, but sets `max-fix-dist`.
        let env = make_env([("DUCK_TYPOS_MAX_FIX_DIST", "3")]);
        let typos = node.deserialize::<Typos>("typos", Some(&env)).unwrap();
        assert_eq!(
            typos,
            Some(Typos {
                max_fix_dist: Some(3),
                ..Default::default()
            })
        );
    }

    #[test]
    fn env_sourced() {
        let node = make_node("typos: {}");
        let env = make_env([("DUCK_TYPOS_MAX", "3")]);

        #[derive(Deserialize, Eq, PartialEq, Debug)]
        struct SourcedTypos {
            max: Option<Sourced<i64>>,
        }

        let typos = node
            .deserialize::<SourcedTypos>("typos", Some(&env))
            .unwrap();
        assert_eq!(
            typos,
            Some(SourcedTypos {
                max: Some(Sourced {
                    value: 3,
                    source: Source::Env("DUCK_TYPOS_MAX".into()),
                })
            })
        );
    }

    #[test]
    fn env_errors() {
        let node = make_node("typos: {}");

        let env = make_env([("DUCK_TYPOS_MAX", "ala")]);
        let err = node.deserialize::<Typos>("typos", Some(&env)).unwrap_err();
        assert_eq!(
            err.to_string(),
            "failed to parse the configuration from the builtin source
in the environment variable `DUCK_TYPOS_MAX`: invalid type: string \"ala\", expected an integer"
        );

        let env = make_env([("DUCK_TYPOS_MAX_FIX_DIST", "-1")]);
        let err = node.deserialize::<Typos>("typos", Some(&env)).unwrap_err();
        assert_eq!(
            err.to_string(),
            "failed to parse the configuration from the builtin source
in the environment variable `DUCK_TYPOS_MAX_FIX_DIST`: invalid value: integer `-1`, expected u64"
        );

        let env = make_env([("DUCK_TYPOS_ENABLED", "true")]);
        let err = node.deserialize::<Typos>("typos", Some(&env)).unwrap_err();
        assert_eq!(
            err.to_string(),
            "failed to parse the configuration from the builtin source
the environment variable `DUCK_TYPOS_ENABLED` cannot set a boolean: only integers and strings are supported"
        );

        let env = make_env([("DUCK_TYPOS_MAX_X", "1")]);
        let err = node.deserialize::<Typos>("typos", Some(&env)).unwrap_err();
        assert_eq!(
            err.to_string(),
            "failed to parse the configuration from the builtin source
found environment variables starting with `DUCK_TYPOS_MAX_`, but `typos.max` is not a table"
        );

        let node = Node::default();
        let env = make_env([("DUCK_SECURITY_TYPOS", "1")]);
        let err = node
            .deserialize::<Security>("security", Some(&env))
            .unwrap_err();
        assert_eq!(
            err.to_string(),
            "failed to parse the configuration from the environment variables
the environment variable `DUCK_SECURITY_TYPOS` cannot set a table: only integers and strings are supported"
        );
    }
}
