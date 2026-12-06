// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! An implementation of [`UnitTaskGenerator`], which creates a single task per package.

use crate::QuackResult;
use crate::core::compile::duckc::multipackage_schema;
use crate::core::compile::unit::{Unit, UnitType};
use crate::core::compile::unit_runner::UnitRunner;
use crate::core::compile::unit_task_generator::UnitTaskGenerator;

/// Default task generator for LLVM.
/// Creates a single task for each [`Unit`].
#[derive(Debug, Clone, Copy)]
pub struct DefaultTaskGenerator;

impl UnitTaskGenerator for DefaultTaskGenerator {
    #[track_caller]
    fn pre_compilation(&self, runner: &UnitRunner<'_, '_>) -> QuackResult<()> {
        runner.validate_external_libraries(runner.graph.root_unit())?;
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
        UnitType::Binary => {
            assert!(
                runner.graph.is_root(unit),
                "only root should be compiled to binary"
            );
            multipackage_schema::PackageCompilationStrategy::Binary {
                output_file: runner.unit_output(unit)?,
                linking_options: runner.get_linker_options(unit)?,
            }
        }
        UnitType::Dependency => multipackage_schema::PackageCompilationStrategy::Lib {
            output_file: runner.unit_output(unit)?,
            archive_options: None,
        },
        UnitType::StaticLib => {
            assert!(
                runner.graph.is_root(unit),
                "only the root should be compiled to static library"
            );
            multipackage_schema::PackageCompilationStrategy::Lib {
                output_file: runner.unit_output(unit)?,
                archive_options: runner.get_archiver_options(unit)?,
            }
        }
        UnitType::SharedLib => {
            todo!("@TODO: #4279 implement this")
        }
    };
    Ok(multipackage_schema::Task {
        package_id: unit.pkg_unique_name().into(),
        strategy,
    })
}
