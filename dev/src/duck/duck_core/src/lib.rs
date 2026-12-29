// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! The base shared by `duck`, QuackPack and the other tools of the duck ecosystem.
//!
//! It holds what gives every tool the same UX and behaviour, and nothing that is specific to
//! package management://! - [`cli`]: shared [`clap`] helpers and styles,
//! - [`duck_context`]: [`DuckContext`], with the terminal, the environment, the user configuration and
//!   the duck home,
//! - [`package_root`]: locating a package root, without parsing its manifest
//! - [`pipeline`]: the common pipeline of a duck tool (logger setup, error printing, exit code),
//! - [`schemas`]: the schema of [`DuckCfg`](duck_context::DuckCfg),
//! - universal utilities, for example [`filesystem`] helpers, [`interning`] ([`StrId`]), [`hash`]ing
//!   and wording ([`pluralize`]).

pub mod cli;
pub mod command_ext;
pub mod duck_context;
pub mod duckling_consts;
pub mod edit_distance;
pub mod error;
pub mod extend;
pub mod extract;
pub mod filesystem;
pub mod hash;
pub mod hex;
pub mod indent;
pub mod interning;
pub mod once_ext;
pub mod package_root;
pub mod pipeline;
pub mod pluralize;
pub mod schemas;
pub mod set_once;
pub mod test_utils;

pub use duck_context::DuckContext;
pub use error::{QuackError, QuackResultContext};
pub use interning::StrId;

/// A common [`Result`] type used widely throughout the project.
pub type QuackResult<T> = Result<T, QuackError>;
