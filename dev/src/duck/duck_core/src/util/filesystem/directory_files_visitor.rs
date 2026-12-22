// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Utilities for visiting Duckling source files inside a [`PathBuf`].

use std::collections::{HashSet, VecDeque};
use std::fs::Metadata;
use std::io;
use std::ops::ControlFlow;
use std::path::{Path, PathBuf};

use super::{metadata, symlink_metadata};
use crate::QuackResult;
use crate::util::duckling_consts::{DUCKLING_MODULE_EXT, DUCKLING_SCRIPT_EXT};
use crate::util::filesystem::{create_dir_iterator, realpath};

/// A visitor of [`PathBuf`].
///
/// Its implementors can be used by [`visit_tree`].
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

/// Visit all Duckling source files inside a [`PathBuf`].
///
/// Otherwise this function is equivalent to [`visit_tree`].
pub fn visit_duckling_source_files<V: TryFileVisitor>(
    path: PathBuf,
    visitor: &mut V,
) -> QuackResult<Option<V::Break>> {
    visit_tree(path, &mut DucklingFilesVisitor(visitor))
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
    let mut visited_directories = HashSet::new();
    while let Some(path) = paths_to_visit.pop_front() {
        let kind = get_path_kind(&path)?;
        if matches!(kind, FileKind::Directory) {
            let realpath = realpath(&path)?;
            if !visited_directories.insert(realpath.clone()) {
                continue;
            }
            // If it's a directory, mark all its entries as to be visited.
            for entry in create_dir_iterator(realpath)? {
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

#[derive(Debug, Clone, Copy)]
/// A generic kind of a file.
enum FileKind {
    File,
    Directory,
    Symlink,
    BrokenSymlink,
}

impl FileKind {
    /// Get a file kind from [`Metadata`].
    fn from_metadata(metadata: &Metadata) -> Self {
        if metadata.is_dir() {
            Self::Directory
        } else if metadata.is_symlink() {
            Self::Symlink
        } else {
            Self::File
        }
    }
}

/// Get a [`FileKind`] of a [`Path`].
fn get_path_kind(path: &Path) -> QuackResult<FileKind> {
    let symlink_metadata = symlink_metadata(path)?;
    // If it's not a symlink, short circuit.
    if !symlink_metadata.is_symlink() {
        return Ok(FileKind::from_metadata(&symlink_metadata));
    }
    // `path_ops::metadata` traverses symlinks.
    match metadata(path) {
        Ok(metadata) => Ok(FileKind::from_metadata(&metadata)),
        Err(err) => {
            if let Some(io_err) = err.downcast_ref_in_chain::<io::Error>()
                && is_broken_symlink(io_err)
            {
                Ok(FileKind::BrokenSymlink)
            } else {
                Err(err)
            }
        }
    }
}

/// Returns `true` if `err` describes a broken symlink.
fn is_broken_symlink(err: &io::Error) -> bool {
    // @TODO: #3318 Use also `FilesystemLoop` too, when stable.
    // Treat symlinks pointing to non-existent file as broken.
    if err.kind() == io::ErrorKind::NotFound {
        return true;
    }
    is_filesystem_loop(err)
}

#[cfg(unix)]
/// Helper for [`is_broken_symlink`].
fn is_filesystem_loop(err: &io::Error) -> bool {
    err.raw_os_error() == Some(libc::ELOOP)
}

#[cfg(windows)]
/// Helper for [`is_broken_symlink`].
fn is_filesystem_loop(err: &io::Error) -> bool {
    err.raw_os_error() == Some(windows_sys::Win32::Foundation::ERROR_CANT_RESOLVE_FILENAME)
}

#[cfg(not(any(unix, windows)))]
/// Helper for [`is_broken_symlink`].
fn is_filesystem_loop(_: &io::Error) -> bool {
    false
}
