// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! An implementation of [`UnitTaskGenerator`] for DVM builds: every dependency is compiled into a
//! `dvm_lib`, and the root package into a `dvm_exe` that links them.

use crate::core::compile::duckc::multipackage_schema;
use crate::core::compile::unit::{Unit, UnitType};
use crate::core::compile::unit_runner::UnitRunner;
use crate::core::compile::unit_runner::external_libs::ExternalLibrariesFound;
use crate::core::compile::unit_task_generator::UnitTaskGenerator;
use crate::{QuackResult, qp_bail, qp_err};

/// Task generator for DVM.
#[derive(Debug, Clone, Copy)]
pub struct DvmTaskGenerator;

impl UnitTaskGenerator for DvmTaskGenerator {
    #[track_caller]
    fn pre_compilation(&self, runner: &UnitRunner<'_, '_>) -> QuackResult<()> {
        if let Some(ExternalLibrariesFound { unit, lib }) =
            runner.has_external_libraries(runner.graph.root_unit())
        {
            qp_bail!(
                "package {} links against `{lib}`, which is not supported on the DVM",
                unit.pkg_descriptive_name()
            )
        }
        Ok(())
    }

    fn create_tasks(
        &self,
        unit: &Unit,
        runner: &UnitRunner<'_, '_>,
    ) -> QuackResult<Vec<multipackage_schema::Task>> {
        let task = create_task(unit, runner)?;
        Ok(vec![task])
    }
}

/// Create a task for a single [`Unit`].
fn create_task(unit: &Unit, runner: &UnitRunner<'_, '_>) -> QuackResult<multipackage_schema::Task> {
    let strategy = match unit.unit_type() {
        UnitType::Binary => multipackage_schema::PackageCompilationStrategy::DvmExe {
            output_file: runner.unit_output(unit)?,
            dvm_linking_options: runner.get_dvm_linking_options(unit)?,
        },
        UnitType::Dependency => multipackage_schema::PackageCompilationStrategy::DvmLib {
            output_file: runner.unit_output(unit)?,
            // The executable links every dependency.
            dvm_linking_options: None,
        },
        UnitType::StaticLib => {
            let mut err = qp_err!("cannot build a static library on DVM");
            err.add_hint("to build a DVM library use `duck build --lib` instead");
            qp_bail!(err);
        }
        UnitType::SharedLib => multipackage_schema::PackageCompilationStrategy::DvmLib {
            output_file: runner.unit_output(unit)?,
            dvm_linking_options: runner.get_dvm_linking_options(unit)?,
        },
    };
    Ok(multipackage_schema::Task {
        package_id: unit.pkg_unique_name().into(),
        strategy,
    })
}
