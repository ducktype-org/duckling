// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! An error type used by [`NodeDeserializer`]s.
//!
//! [`NodeDeserializer`]: super::de::NodeDeserializer

use std::error::Error as StdError;
use std::fmt;

use serde::de::{Error as SerdeError, Expected, Unexpected};

use super::Source;
use crate::QuackError;

#[derive(Debug)]
/// An error used by [`NodeDeserializer`] and friends.
///
/// [`NodeDeserializer`]: super::de::NodeDeserializer
pub struct DeserializerError {
    error: QuackError,
    source: Option<Source>,
}

impl DeserializerError {
    /// Create a new [`DeserializerError`], without any source.
    pub fn new<E: Into<QuackError>>(error: E) -> Self {
        Self {
            error: error.into(),
            source: None,
        }
    }

    /// Register another error in [`Source`].
    pub fn with_source(mut self, source: Source) -> Self {
        if self.source.is_none() {
            self.source = Some(source);
        }
        self
    }

    // -----------------------------------------------------------------------------
    // `serde::de::Error` wrappers, which attach source automatically.
    // -----------------------------------------------------------------------------

    pub fn invalid_type(unexp: Unexpected<'_>, exp: &dyn Expected, source: Source) -> Self {
        Self {
            error: QuackError::message(format_args!("invalid type: {}, expected {}", unexp, exp)),
            source: Some(source),
        }
    }

    pub fn missing_field(field: impl fmt::Display) -> Self {
        Self {
            error: QuackError::message(format_args!("missing field `{field}`")),
            source: None,
        }
    }

    pub fn missing_field_with_source(field: impl fmt::Display, source: Source) -> Self {
        Self {
            error: QuackError::message(format_args!("missing field `{field}`")),
            source: Some(source),
        }
    }
}

impl fmt::Display for DeserializerError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let error = self.error.display();
        match self.source {
            Some(ref source) => write!(f, "failed to deserialize a key from the {source}: {error}"),
            None => error.fmt(f),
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
        Self {
            error: value,
            source: None,
        }
    }
}
