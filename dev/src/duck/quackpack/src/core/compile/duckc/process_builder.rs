// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`Command`]-based backend communicating with the compiler.

use std::convert::Infallible;
use std::ffi::OsStr;
use std::fmt;
use std::path::Path;
use std::process::{Command, ExitStatus, Output};

use duck_core::error::add_path_hint_for_a_missing_binary;
use tracing::{debug, trace, warn};

use super::Duckc;
use crate::core::Package;
use crate::core::compile::profiles::OptLevel;
use crate::util::command_ext::CommandExt;
use crate::{QuackResult, QuackResultContext};

#[non_exhaustive]
#[derive(Debug, Clone, Copy, Eq, PartialEq)]
/// Supported subcommands passed to the duckc.
pub enum DuckcSubcommand {
    CompilePackage,
    CompileScript,
    CompilePackages,
    Repl,
}

impl DuckcSubcommand {
    /// Convert [`DuckcSubcommand`] to a valid duckc's subcommand string.
    fn as_argument(self) -> &'static str {
        match self {
            Self::CompilePackage => "compile_package",
            Self::CompileScript => "compile_script",
            Self::Repl => "repl",
            Self::CompilePackages => "compile_packages",
        }
    }
}

#[derive(Debug)]
/// Wrapper around [`Command`], handles specific duckc options.
pub struct DuckcProcessBuilder {
    inner: Command,
}

impl DuckcProcessBuilder {
    /// Create new [`DuckcProcessBuilder`] from the data in [`Duckc`].
    pub fn new(duckc: &Duckc) -> Self {
        Self {
            inner: Command::new(duckc.program_name),
        }
    }

    /// Set [`DuckcSubcommand`] as a main subcommand.
    pub fn set_subcommand(&mut self, subcmd: DuckcSubcommand) -> &mut Self {
        self.inner.arg(subcmd.as_argument());
        self
    }

    /// Set path to the manifest.
    pub fn set_manifest_path(&mut self, path: &Path) -> &mut Self {
        self.inner.arg(path);
        self
    }

    /// Set path to the script to compile.
    pub fn set_script_path(&mut self, path: &Path) -> &mut Self {
        self.inner.arg(path);
        self
    }

    /// Set package name of the currently compiling package.
    pub fn set_package_name(&mut self, package: &Package) -> &mut Self {
        let name = package.manifest().name();
        self.inner.arg("-n").arg(name);
        self
    }

    /// Set source directory of the currently compiling package.
    ///
    /// # Panics
    /// Panics if called on the global package.
    pub fn set_src_dir(&mut self, package: &Package) -> &mut Self {
        let Some(source_directory) = package.source_directory() else {
            panic!("asked for src directory of the global package: {package:#?}")
        };
        self.inner.arg(source_directory);
        self
    }

    /// Set the number of workers to be used by duckc.
    pub fn set_workers_count(&mut self, workers: usize) -> &mut Self {
        if workers == 0 {
            warn!("attempted to set the worker count to 0, ignoring");
            return self;
        }

        if workers == 1 {
            trace!("worker count is 1, not passing `--workers`");
            return self;
        }
        self.inner.arg("--workers").arg(workers.to_string());
        self
    }

    /// Set artifacts directory of the currently compiling package.
    pub fn set_package_artifacts_dir(&mut self, package: &Package) -> &mut Self {
        let dir = package.artifacts_directory();
        self.set_artifacts_dir(dir)
    }

    /// Set artifacts directory of the currently compiling package.
    pub fn set_artifacts_dir(&mut self, dir: &Path) -> &mut Self {
        self.inner.arg("-a").arg(dir);
        self
    }

    /// Set the root of the standard library sources.
    pub fn set_custom_std_path(&mut self, path: &Path) -> &mut Self {
        self.inner.arg("--custom-std-path").arg(path);
        self
    }

    /// Set the directory with the compiled standard library, to reuse instead of compiling it.
    pub fn set_custom_std_artifacts_path(&mut self, path: &Path) -> &mut Self {
        self.inner.arg("--custom-std-artifacts-path").arg(path);
        self
    }

    /// Set LLVM optimization level.
    pub fn set_opt_level(&mut self, opt_level: OptLevel) -> &mut Self {
        self.inner.arg("-O").arg(opt_level.to_string());
        self
    }

    /// Set not to use cached compilation artifacts.
    pub fn set_incremental(&mut self, value: bool) -> &mut Self {
        if !value {
            self.inner.arg("--no-incremental");
        }
        self
    }

    /// Ask for the version of `duckc`.
    pub fn ask_for_verbose_version(&mut self) -> &mut Self {
        self.inner.arg("--version-verbose");
        self
    }

    /// Add additional arguments to the `duckc`.
    pub fn args<I, S>(&mut self, args: I) -> &mut Self
    where
        I: IntoIterator<Item = S>,
        S: AsRef<OsStr>,
    {
        self.inner.args(args);
        self
    }

    /// Execute the built command.
    pub fn execute(&mut self) -> QuackResult<ExitStatus> {
        debug!("executing `{self}`");
        self.inner
            .status()
            .context("failed to spawn duckc")
            .map_err(|err| add_path_hint_for_a_missing_binary(err, "duckc"))
    }

    /// Execute the built command by replacing current process.
    pub fn execute_and_replace(&mut self) -> QuackResult<Infallible> {
        debug!("replacing the current process with `{self}`");
        self.inner
            .exec_replace()
            .context("failed to spawn duckc")
            .map_err(|err| add_path_hint_for_a_missing_binary(err, "duckc"))
    }

    /// Execute the built command and get its output.
    pub fn output(&mut self) -> QuackResult<Output> {
        debug!("executing `{self}`");
        self.inner
            .output()
            .context("failed to spawn duckc")
            .map_err(|err| add_path_hint_for_a_missing_binary(err, "duckc"))
    }
}

impl fmt::Display for DuckcProcessBuilder {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        self.inner.display().fmt(f)
    }
}
