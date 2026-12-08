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
    pub fn with_key(mut self, key: DottedKey) -> Self {
        if self.key.is_none() {
            self.key = Some(key);
        }
        self
    }

    /// Attach the `key` of the value which failed and the [`Source`] of its table (if it has one),
    /// unless this error already has them.
    pub fn at(self, key: DottedKey, source: Option<Source>) -> Self {
        let err = self.with_key(key);
        match source {
            Some(source) => err.with_source(source),
            None => err,
        }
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

    /// There is no value under `key`.
    pub fn missing(key: DottedKey) -> Self {
        Self::new(QuackError::message("the key is missing")).with_key(key)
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
