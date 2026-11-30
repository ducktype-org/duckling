// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::convert::Infallible;
use std::ffi::OsStr;
use std::path::Path;
use std::process::Command;

use duck_core::QuackError;
use duck_core::error::add_path_hint_for_a_missing_binary;

use super::compile::unit_runner::CompilationOutput;
use crate::core::compile::unit_runner::CompilationTarget;
use crate::util::command_ext::CommandExt;
use crate::{QuackResult, QuackResultContext};

/// Execute an executable file (either .exe or .dbc).
pub fn run(output: CompilationOutput, args: Vec<&OsStr>) -> QuackResult<Infallible> {
    let (_unit, path) = output.root;
    match output.target {
        CompilationTarget::LLVM => run_exe(&path, args),
        CompilationTarget::DVM => run_dvm(&path, args),
    }
}

/// Execute a .exe file.
fn run_exe(path: &Path, args: Vec<&OsStr>) -> QuackResult<Infallible> {
    let mut command = Command::new(path);
    command.args(args);
    command
        .exec_replace()
        .context("failed to run the produced binary")
}

/// Execute a .dbc file.
fn run_dvm(path: &Path, args: Vec<&OsStr>) -> QuackResult<Infallible> {
    // Assuming that VM is in PATH.
    let mut command = Command::new("VM");
    command.arg("run");
    if !args.is_empty() {
        let args_string = args.join(OsStr::new(","));
        command.arg("-c").arg(args_string);
    }
    command.arg(path);
    command
        .exec_replace()
        .map_err(add_path_hint_to_missing_vm)
        .context("failed to run the produced binary")
}

/// Add a hint that `VM` is not in `$PATH`.
fn add_path_hint_to_missing_vm(error: QuackError) -> QuackError {
    add_path_hint_for_a_missing_binary(error, "VM")
}
