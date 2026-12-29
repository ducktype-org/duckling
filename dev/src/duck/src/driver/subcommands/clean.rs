// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use clap::{ArgMatches, Command};
use duck_core::cli::{flag, optional};
use quackpack::core::{AllowGlobalPackage, PackageLoader};
use quackpack::subcommands::info::info;

use crate::cli::subcommand;
use crate::{DuckContext, QuackResult};

/// Creates parser for the `info` subcommand.
pub fn get_parser() -> Command {
    subcommand("clean")
        .about("Clean build artifacts of the package/CWD")
        .arg(
            flag(
                "all",
                "Clean shared artifacts as well. This can have unpredictable results when run in parallel with `duck build`"
            )
        )
        .arg(
            optional("profile", "Clean only the artifacts for the given profile")
            .conflicts_with("all")
        )
}

/// Logic for executing the `info` subcommand.
pub fn execute(ctx: &DuckContext, _matches: &ArgMatches) -> QuackResult<()> {
    let pkg_ctx = PackageLoader::find_from_cwd(ctx, AllowGlobalPackage::No)?;
    info(pkg_ctx)
}
