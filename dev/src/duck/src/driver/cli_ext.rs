// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`clap`] helpers specific to the `duck` CLI
use std::any::Any;
use std::path::PathBuf;

use clap::{Arg, ArgMatches, Command, value_parser};
use duck_core::package_root::PackageNotFound;
use quackpack::core::{AllowGlobalPackage, PackageLoader};
use tracing::warn;

use crate::cli::{flag, optional};
use crate::{DuckContext, QuackResult, StrId};

/// Name of the default profile.
const DEFAULT_PROFILE: &str = "dev";

pub trait CommandExt: Sized {
    fn _arg_impl(self, arg: Arg) -> Self;

    /// Adds `--profile` flag, conflicting with `--release`.
    fn add_profile(self) -> Self {
        self._arg_impl(
            optional("profile", "Select the compilation profile").conflicts_with("release"),
        )
    }

    /// Adds `--release` flag, conflicting with `--profile`.
    fn add_release(self) -> Self {
        self._arg_impl(flag("release", "Alias for `--profile=release`").conflicts_with("profile"))
    }

    /// Adds `-j`/`--jobs` flags, for specifying number of threads to use.
    fn add_jobs(self) -> Self {
        self._arg_impl(
            optional(
                "jobs",
                "Specify the number of threads to use by the compiler",
            )
            .short('j')
            .value_name("N")
            .value_parser(value_parser!(usize)),
        )
    }
}

impl CommandExt for Command {
    fn _arg_impl(self, arg: Arg) -> Self {
        self.arg(arg)
    }
}

/// Get selected profile from `args`.
/// Note:
/// -----
/// This function is only for selecting the profile for building/running packages.
/// Running scripts uses different logic.
pub fn profile_from_matches(args: &ArgMatches) -> StrId {
    if args.get_flag("release") {
        "release".into()
    } else if let Some(profile) = args.get_one::<String>("profile") {
        profile.into()
    } else {
        DEFAULT_PROFILE.into()
    }
}

/// Get the number of `jobs` from `args`.
pub fn jobs_from_matches(args: &ArgMatches) -> usize {
    let jobs = args.get_one("jobs");
    match jobs {
        None => 1,
        Some(0) => get_available_parallelism(),
        Some(n) => *n,
    }
}

/// Get the number of available threads in the system.
/// This will return 1 in case of an error.
fn get_available_parallelism() -> usize {
    match std::thread::available_parallelism() {
        Ok(value) => value.get(),
        Err(e) => {
            warn!(
                error = %e,
                "failed to determine the number of available threads, falling back to 1"
            );
            1
        }
    }
}

/// Get appropriate storage path from [`ArgMatches`].
///
/// If no package is found, the global storage is used as a fallback.
pub fn storage_path_from_matches(
    matches: &ArgMatches,
    flag_name: &str,
    ctx: &DuckContext,
) -> QuackResult<PathBuf> {
    let use_global_storage = matches.safe_get_flag(flag_name);
    if use_global_storage {
        return Ok(ctx.default_storage_root().into_not_locked_path());
    }
    let pcx = PackageLoader::find_from_cwd(ctx, AllowGlobalPackage::No);
    match pcx {
        Ok(pcx) => Ok(pcx.storage_path().to_path_buf()),
        Err(err) if err.has_in_chain::<PackageNotFound>() => {
            Ok(ctx.default_storage_root().into_not_locked_path())
        }
        Err(mut err) => {
            err.add_hint(format!(
                "to use the global storage pass `--{flag_name}` flag"
            ));
            Err(err)
        }
    }
}

pub trait ArgMatchesExt {
    /// Safe wrapper around [`get_flag`](ArgMatches::get_flag), with a fallback.
    fn safe_get_flag(&self, name: &str) -> bool;
    /// Safe wrapper around [`try_get_one`](ArgMatches::try_get_one), with a fallback.
    fn safe_get_one<T: Any + Send + Sync + Clone + Default + 'static>(&self, id: &str) -> T;
}

impl ArgMatchesExt for ArgMatches {
    fn safe_get_flag(&self, name: &str) -> bool {
        ignore_clap_errors(self.try_get_one::<bool>(name))
            .copied()
            .unwrap_or_default()
    }

    fn safe_get_one<T: Any + Send + Sync + Clone + Default + 'static>(&self, id: &str) -> T {
        ignore_clap_errors(self.try_get_one(id))
            .cloned()
            .unwrap_or_default()
    }
}

#[track_caller]
/// Ignore [`UnknownArgument`](clap::parser::MatchesError::UnknownArgument), returning the default value,
/// and panic on other errors.
fn ignore_clap_errors<T: Default>(result: Result<T, clap::parser::MatchesError>) -> T {
    match result {
        Ok(val) => val,
        Err(clap::parser::MatchesError::UnknownArgument { .. }) => T::default(),
        Err(e) => panic!("cli flag used incorrectly: {e}"),
    }
}
