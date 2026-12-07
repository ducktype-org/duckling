// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::panic;

use clap::{ArgMatches, Command};
use quackpack::core::compile::CompilationTarget;
use quackpack::core::{AllowGlobalPackage, PackageLoader};
use quackpack::subcommands::build::{BuildOptions, compile};

use super::features_from_matches;
use crate::cli::{flag, multi, subcommand};
use crate::driver::cli_ext::{CommandExt, jobs_from_matches, profile_from_matches};
use crate::{DuckContext, QuackResult};

/// Creates parser for the `build` subcommand.
pub fn get_parser() -> Command {
    subcommand("build")
        .about("Build the current package")
        .add_profile()
        .add_release()
        .arg(
            multi("features", "Build the current package with these features")
                .short('F')
                .conflicts_with("all-features"),
        )
        .arg(
            flag(
                "all-features",
                "Build the current package with all possible features",
            )
            .conflicts_with("features"),
        )
        .add_jobs()
        .arg(flag("frozen", "Don't update the freezefile"))
        .arg(flag(
            "overwrite",
            "Overwrite any existing virtual environments with the same name",
        ))
        .arg(flag(
            "external-errors",
            "Halt computation after encountering errors in foreign manifests",
        ))
        .arg(flag(
            "shared-artifacts",
            "Compile dependencies where their code is located",
        ))
        .arg(flag("static-lib", "Build the package as a static library").conflicts_with("lib"))
        .arg(flag("lib", "Build the package as a shared/dvm library").conflicts_with("static-lib"))
}

/// Logic for executing the `build` subcommand.
pub fn execute(ctx: &DuckContext, matches: &ArgMatches) -> QuackResult<()> {
    // We do not allow to build the global package.
    // It has no src folder and is purely for running scripts.
    let pcx = PackageLoader::find_from_cwd(ctx, AllowGlobalPackage::No)?;
    let features = features_from_matches(matches, pcx.package().get_package());
    let profile = profile_from_matches(matches);
    let target = match (matches.get_flag("lib"), matches.get_flag("static-lib")) {
        (false, false) => CompilationTarget::Executable,
        (true, false) => CompilationTarget::SharedLib,
        (false, true) => CompilationTarget::StaticLib,
        (true, true) => panic!("guarded by the parser"),
    };
    let opts = BuildOptions {
        pcx,
        used_features: features,
        profile,
        shared: matches.get_flag("shared-artifacts"),
        targets: vec![target],
        overwrite: matches.get_flag("overwrite"),
        frozen: matches.get_flag("frozen"),
        strict_errors: matches.get_flag("external-errors"),
        jobs: jobs_from_matches(matches),
    };
    compile(opts)?;
    Ok(())
}
