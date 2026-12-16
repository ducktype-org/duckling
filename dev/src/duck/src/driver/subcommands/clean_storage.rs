// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::path::PathBuf;

use clap::{ArgMatches, Command};
use duck_core::package_root::PackageNotFound;
use quackpack::core::storage::venv_id::ToVenvId;
use quackpack::core::{AllowGlobalPackage, PackageLoader};
use quackpack::subcommands::clean_storage::{CleanStorageMode, CleanStorageOptions, clean_storage};

use crate::cli::{flag, optional, subcommand};
use crate::{DuckContext, QuackResult};

/// Creates parser for the `clean-storage` subcommand.
pub fn get_parser() -> Command {
    subcommand("clean-storage")
        .about("Clean the expired ephemeral venvs and unused packages")
        .arg(optional(
            "venv",
            "Remove only the venv with such name (regardless of whether it is ephemeral or not), do not clean packages",
        ))
        .arg(flag("global-storage", "Clean the global storage"))
}

/// Logic for executing the `clean-storage` subcommand.
pub fn execute(ctx: &DuckContext, matches: &ArgMatches) -> QuackResult<()> {
    let clean_mode = match matches.get_one::<String>("venv") {
        None => CleanStorageMode::CleanStorage,
        Some(venv) => CleanStorageMode::RemoveVenv(venv.to_venv_id()),
    };
    let storage_path = get_storage_path(
        /*use_global_storage=*/ matches.get_flag("global-storage"),
        ctx,
    )?;
    let options = CleanStorageOptions {
        ctx,
        mode: clean_mode,
        storage_path,
    };
    clean_storage(options)
}

fn get_storage_path(use_global_storage: bool, ctx: &DuckContext) -> QuackResult<PathBuf> {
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
            err.add_hint("to clean the global storage use `--global-storage` flag");
            Err(err)
        }
    }
}
