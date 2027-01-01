// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`Url`] helpers: checking the scheme, and converting between URLs and paths.

use std::path::{Path, PathBuf};

use duck_core::qp_err;
use thiserror::Error;
use url::Url;

use crate::QuackResult;

pub trait HasFileUrlScheme {
    /// Check whether this URL has the `file` scheme.
    fn has_file_url_scheme(&self) -> bool;
}

impl HasFileUrlScheme for Url {
    fn has_file_url_scheme(&self) -> bool {
        self.scheme() == "file"
    }
}

pub trait ToPathBuf {
    fn to_path_buf(&self) -> QuackResult<PathBuf>;
}

impl ToPathBuf for Url {
    fn to_path_buf(&self) -> QuackResult<PathBuf> {
        self.to_file_path()
            .map_err(|_| qp_err!("failed to convert url into a path: {self:?}"))
    }
}

#[derive(Debug, Error)]
pub enum ToUrlError {
    #[error("`{input}` is not a valid URL")]
    Parse {
        input: String,
        #[source]
        source: url::ParseError,
    },
    #[error("failed to turn `{}` into a URL", .0.display())]
    NotAFileUrl(PathBuf),
}

pub trait ToUrl {
    fn to_url(&self) -> Result<Url, ToUrlError>;
}

impl ToUrl for str {
    fn to_url(&self) -> Result<Url, ToUrlError> {
        Url::parse(self).map_err(|err| ToUrlError::Parse {
            input: self.to_string(),
            source: err,
        })
    }
}

impl ToUrl for Path {
    fn to_url(&self) -> Result<Url, ToUrlError> {
        Url::from_file_path(self).map_err(|_| ToUrlError::NotAFileUrl(self.to_path_buf()))
    }
}

impl ToUrl for PathBuf {
    fn to_url(&self) -> Result<Url, ToUrlError> {
        self.as_path().to_url()
    }
}
