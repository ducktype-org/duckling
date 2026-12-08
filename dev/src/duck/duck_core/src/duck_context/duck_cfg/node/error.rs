// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! An error type used by [`CfgDeserializer`] and [`NodeDeserializer`].
//!
//! [`CfgDeserializer`]: super::de::CfgDeserializer
//! [`NodeDeserializer`]: super::de::node::NodeDeserializer

use std::error::Error as StdError;
use std::fmt;

use serde::de::{Error as SerdeError, Expected, Unexpected};

use super::Source;
use super::dotted_key::DottedKey;
use crate::QuackError;

#[derive(Debug)]
/// An error used by [`CfgDeserializer`] and friends.
///
/// It remembers the innermost [`DottedKey`] and [`Source`] it was raised at, so that the user knows
/// which key in which file is wrong.
///
/// [`CfgDeserializer`]: super::de::CfgDeserializer
pub struct DeserializerError {
    error: QuackError,
    source: Option<Source>,
    key: Option<DottedKey>,
}

impl DeserializerError {
    /// Create a new [`DeserializerError`], without any source nor key.
    pub fn new<E: Into<QuackError>>(error: E) -> Self {
        Self {
            error: error.into(),
            source: None,
            key: None,
        }
    }

    /// Attach a [`Source`], unless this error already has one.
    pub fn with_source(mut self, source: Source) -> Self {
        if self.source.is_none() {
            self.source = Some(source);
        }
        self
    }

    /// Attach a [`DottedKey`], unless this error already has one.
    pub fn with_key(mut self, key: &DottedKey) -> Self {
        if self.key.is_none() {
            self.key = Some(key.clone());
        }
        self
    }

    // -----------------------------------------------------------------------------
    // `serde::de::Error` wrappers, which attach the source and the key.
    // -----------------------------------------------------------------------------

    /// An [`invalid_type`] error from the [`Node`] with the given [`Source`].
    ///
    /// [`invalid_type`]: SerdeError::invalid_type
    /// [`Node`]: super::Node
    pub fn invalid_type(unexp: Unexpected<'_>, exp: &dyn Expected, source: Source) -> Self {
        Self::new(QuackError::message(format_args!(
            "invalid type: {unexp}, expected {exp}"
        )))
        .with_source(source)
    }

    /// An [`invalid_type`] error from the value under `key`, coming from the given [`Source`].
    ///
    /// [`invalid_type`]: SerdeError::invalid_type
    pub fn invalid_type_at(
        unexp: Unexpected<'_>,
        exp: &dyn Expected,
        source: Source,
        key: &DottedKey,
    ) -> Self {
        Self::invalid_type(unexp, exp, source).with_key(key)
    }

    /// The table under `key` has no `field`.
    pub fn missing_field(field: impl fmt::Display, key: &DottedKey) -> Self {
        Self::new(QuackError::message(format_args!("missing field `{field}`"))).with_key(key)
    }

    /// The table under `key`, coming from the given [`Source`], has no `field`.
    pub fn missing_field_with_source(
        field: impl fmt::Display,
        source: Source,
        key: &DottedKey,
    ) -> Self {
        Self::missing_field(field, key).with_source(source)
    }
}

impl fmt::Display for DeserializerError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let error = self.error.display();
        match (&self.key, &self.source) {
            (Some(key), Some(source)) => {
                write!(
                    f,
                    "failed to deserialize the key `{key}` from the {source}: {error}"
                )
            }
            (Some(key), None) => write!(f, "failed to deserialize the key `{key}`: {error}"),
            (None, Some(source)) => {
                write!(f, "failed to deserialize a key from the {source}: {error}")
            }
            (None, None) => error.fmt(f),
        }
    }
}

impl StdError for DeserializerError {}

impl SerdeError for DeserializerError {
    fn custom<T>(msg: T) -> Self
    where
        T: fmt::Display,
    {
        Self::new(QuackError::message(msg))
    }
}

impl From<QuackError> for DeserializerError {
    fn from(value: QuackError) -> Self {
        Self::new(value)
    }
}
