// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! An error type used by [`NodeDeserializer`]s.
//!
//! [`NodeDeserializer`]: super::de::NodeDeserializer

use crate::QuackError;

use super::Source;

use std::error::Error as StdError;

use serde::de::{Error as SerdeError, Expected, Unexpected};

use std::fmt;

#[derive(Debug)]
/// An error used by [`NodeDeserializer`] and friends.
///
/// The [`Source`] survives only while the error keeps this type. An error that goes through
/// [`SerdeError::custom`] (e.g. because a `Deserialize` impl erases the error type, like the `seq`
/// and `map` arms of `serde_untagged`) keeps only its message, with the source already printed in
/// it.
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

    /// Create a new [`DeserializerError`], with a given [`Source`].
    pub fn new_with_source<E: Into<QuackError>>(error: E, source: Source) -> Self {
        Self {
            error: error.into(),
            source: Some(source),
        }
    }

    /// Register another error in [`Source`].
    pub fn with_source(mut self, source: Source) -> Self {
        if self.source.is_none() {
            self.source = Some(source);
            return self;
        }
        // If we have the same source, don't attach anything.
        if self
            .source
            .as_ref()
            .is_some_and(|my_source| *my_source == source)
        {
            return self;
        }
        Self {
            error: self.into(),
            source: Some(source),
        }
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
}

impl fmt::Display for DeserializerError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let error = self.error.display_with("\n  Caused by:\n    ");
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
