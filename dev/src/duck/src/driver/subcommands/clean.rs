// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use clap::{ArgMatches, Command};
use duck_core::cli::{flag, optional};
use quackpack::core::{AllowGlobalPackage, PackageLoader};
use quackpack::subcommands::clean::{CleanMode, CleanOptions, clean};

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

/// Logic for executing the `clean` subcommand.
pub fn execute(ctx: &DuckContext, matches: &ArgMatches) -> QuackResult<()> {
    let pcx = PackageLoader::find_from_cwd(ctx, AllowGlobalPackage::No)?;
    let mode = match (
        matches.get_flag("all"),
        matches.get_one::<String>("profile"),
    ) {
        (false, None) => CleanMode::NonShared,
        (true, None) => CleanMode::All,
        (false, Some(profile)) => CleanMode::Profile(profile.into()),
        (true, Some(_)) => panic!("guarded by the parser"),
    };
    let options = CleanOptions { mode, pcx: &pcx };
    clean(options)
}
