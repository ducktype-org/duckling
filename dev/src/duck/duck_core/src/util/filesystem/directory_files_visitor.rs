// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Utilities for visiting Duckling source files inside a [`PathBuf`].

use std::collections::VecDeque;
use std::ops::ControlFlow;
use std::path::PathBuf;

use super::metadata;
use crate::QuackResult;
use crate::util::duckling_consts::{DUCKLING_MODULE_EXT, DUCKLING_SCRIPT_EXT};
use crate::util::filesystem::create_dir_iterator;

/// A visitor of [`PathBuf`].
///
/// Its implementors can be used by [visit_tree].
pub trait TryFileVisitor {
    /// Value reported by visitor if it stops visiting, for any reason.
    type Break;

    /// Visits a file at `path`.
    fn visit(&mut self, path: PathBuf) -> QuackResult<ControlFlow<Self::Break>>;
}

impl<V: TryFileVisitor + ?Sized> TryFileVisitor for &mut V {
    type Break = V::Break;

    fn visit(&mut self, path: PathBuf) -> QuackResult<ControlFlow<Self::Break>> {
        (*self).visit(path)
    }
}

impl<V: TryFileVisitor + ?Sized> TryFileVisitor for Box<V> {
    type Break = V::Break;

    fn visit(&mut self, path: PathBuf) -> QuackResult<ControlFlow<Self::Break>> {
        (**self).visit(path)
    }
}

#[derive(Debug, Clone, Copy, Default)]
#[repr(transparent)]
/// A wrapper around [`TryFileVisitor`] which visits only Duckling source files.
pub struct DucklingFilesVisitor<V: ?Sized>(pub V);

impl<V: TryFileVisitor + ?Sized> TryFileVisitor for DucklingFilesVisitor<V> {
    type Break = V::Break;

    fn visit(&mut self, path: PathBuf) -> QuackResult<ControlFlow<Self::Break>> {
        if let Some(extension) = path.extension()
            && [DUCKLING_MODULE_EXT, DUCKLING_SCRIPT_EXT]
                .iter()
                .any(|&e| e == extension)
        {
            self.0.visit(path)
        } else {
            Ok(ControlFlow::Continue(()))
        }
    }
}

/// Visit all files inside a [`PathBuf`].
///
/// If visitor returns an `Err(e)`, we short circuit to `Err(e)`
///
/// If it returns `Ok(ControlFlow::Break(b))`, we short circuit to `Ok(Some(b))`.
///
/// Otherwise (no errors + no breaks), we return `Ok(None)`
pub fn visit_tree<V: TryFileVisitor>(
    path: PathBuf,
    visitor: &mut V,
) -> QuackResult<Option<V::Break>> {
    let mut paths_to_visit: VecDeque<PathBuf> = [path].into();
    while let Some(path) = paths_to_visit.pop_front() {
        // `path_ops::metadata` traverses symlinks.
        let metadata = metadata(&path)?;
        if metadata.is_dir() {
            // If a directory, mark all its entries as to be visited.
            for entry in create_dir_iterator(&path)? {
                let entry = entry?;
                paths_to_visit.push_back(entry.path());
            }
        }
        // Treat every non-directory file as a regular file.
        else if let ControlFlow::Break(b) = visitor.visit(path)? {
            return Ok(Some(b));
        }
    }
    Ok(None)
}

/// Visit all Duckling source files inside a [`PathBuf`].
///
/// Otherwise this function is equivalent to [`visit_tree`].
pub fn visit_duckling_source_files<V: TryFileVisitor>(
    path: PathBuf,
    visitor: &mut V,
) -> QuackResult<Option<V::Break>> {
    visit_tree(path, &mut DucklingFilesVisitor(visitor))
}
