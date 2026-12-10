// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`UnitTaskGenerator`] describes which [`Unit`]s to compile and creates appropriate [`Task`]s for them.
//!
//! [`Task`]: multipackage_schema::PackageCompilationTask

use std::fmt::Debug;

pub mod default;
pub mod dvm;
pub mod single_pass;

use super::duckc::multipackage_schema;
use super::unit::Unit;
use super::unit_runner::UnitRunner;
use crate::QuackResult;

/// A generic duckc driver.
pub trait UnitTaskGenerator: Debug {
    /// Callback invoked at the very start of [`run`].
    ///
    /// Right now, this function performs [`assert`]sions about the mode (f.e. that
    /// [`DvmTaskGenerator`] actually tries to compile DVM packages).
    ///
    /// It's allowed that this function will return an [`Err`], which is not a logic error, but a
    /// normal _user_ error (f.e. linking against external libraries on DVM).
    ///
    /// [`run`]: super::UnitRunner::run
    /// [`DvmTaskGenerator`]: dvm::DvmTaskGenerator
    fn pre_compilation(&self, runner: &UnitRunner<'_, '_>) -> QuackResult<()>;

    /// Whether any tasks should be generated for the given [`Unit`].
    fn run_unit(&self, unit: &Unit, runner: &UnitRunner) -> bool;

    /// Create tasks which will be used for compiling the given [`Unit`].
    fn create_tasks(
        &self,
        unit: &Unit,
        runner: &UnitRunner<'_, '_>,
    ) -> Vec<multipackage_schema::Task>;
}
