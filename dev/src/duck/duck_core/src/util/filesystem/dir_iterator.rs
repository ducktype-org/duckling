// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Module for iterating over directory contents.

use std::fs::{DirEntry, ReadDir};
use std::path::{Path, PathBuf};

use crate::{QuackResult, QuackResultContext};

/// Type of an iterator over contents of a directory.
pub enum DirContents {
    Empty,
    NonEmpty { iter: ReadDir, path: PathBuf },
}

impl Iterator for DirContents {
    type Item = QuackResult<DirEntry>;

    fn next(&mut self) -> Option<Self::Item> {
        match self {
            DirContents::Empty => None,
            DirContents::NonEmpty { iter, path } => iter.next().map(|r| {
                r.with_context(|| format!("failed to read an entry from `{}`", path.display()))
            }),
        }
    }
}

/// Returns iterator over files in a directory.
/// If the directory does not exist, returns an empty iterator.
pub fn create_dir_iterator(path: &Path) -> QuackResult<DirContents> {
    match path.read_dir() {
        Ok(read_dir) => Ok(DirContents::NonEmpty {
            iter: read_dir,
            path: path.to_path_buf(),
        }),
        Err(e) => match e.kind() {
            std::io::ErrorKind::NotFound => Ok(DirContents::Empty),
            _ => Err(e)
                .with_context(|| format!("failed to read the entries in `{}`", path.display())),
        },
    }
}
