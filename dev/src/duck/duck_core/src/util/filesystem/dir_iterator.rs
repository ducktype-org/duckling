// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Module for iterating over directory contents.

use std::fs::{DirEntry, ReadDir};
use std::io;
use std::path::{Path, PathBuf};

use thiserror::Error;

use crate::{QuackResult, QuackResultContext};

/// Type of an iterator over contents of a directory.
#[derive(Debug)]
pub enum DirContents {
    Empty,
    NonEmpty { iter: ReadDir, path: PathBuf },
}

#[derive(Debug, Error)]
#[error("failed to read an entry from `{}`", path.display())]
/// Error type returned by [`DirContents::next`].
pub struct ReadDirError {
    path: PathBuf,
    source: io::Error,
}

impl Iterator for DirContents {
    type Item = Result<DirEntry, ReadDirError>;

    fn next(&mut self) -> Option<Self::Item> {
        match self {
            DirContents::Empty => None,
            DirContents::NonEmpty { iter, path } => iter.next().map(|r| {
                r.map_err(|err| ReadDirError {
                    source: err,
                    path: path.to_path_buf(),
                })
            }),
        }
    }
}

/// Returns iterator over files in a directory.
/// If the directory does not exist, returns an empty iterator.
pub fn create_dir_iterator(path: impl AsRef<Path>) -> QuackResult<DirContents> {
    let path = path.as_ref();
    match path.read_dir() {
        Ok(read_dir) => Ok(DirContents::NonEmpty {
            iter: read_dir,
            path: path.to_path_buf(),
        }),
        Err(e) => match e.kind() {
            io::ErrorKind::NotFound => Ok(DirContents::Empty),
            _ => Err(e)
                .with_context(|| format!("failed to read the entries in `{}`", path.display())),
        },
    }
}
