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
    fn pre_compilation(&self, runner: &UnitRunner<'_, '_>) -> QuackResult<()> {
        let root = runner.graph.root_unit();
        assert_eq!(
            root.unit_type(),
            UnitType::Binary,
            "debug executor supports only compiling to the binary; got {:?}",
            root.unit_type(),
        );
        runner.validate_external_libraries(runner.graph.root_unit())?;
        Ok(())
    }

    fn create_tasks(
        &self,
        unit: &Unit,
        runner: &UnitRunner<'_, '_>,
    ) -> Vec<multipackage_schema::Task> {
        if unit.is_std() {
            // `duckc` compiles the standard library on its own, before any task.
            return vec![];
        }
        let task = create_task(unit, runner);
        vec![task]
    }
}

/// Create a task for a single [`Unit`].
fn create_task(unit: &Unit, runner: &UnitRunner<'_, '_>) -> multipackage_schema::Task {
    let strategy = match unit.unit_type() {
        UnitType::Binary => {
            assert!(
                runner.graph.is_root(unit),
                "only root should be compiled to binary"
            );
            multipackage_schema::PackageCompilationStrategy::Binary {
                output_file: runner.single_unit_output(unit),
                linking_options: runner.get_linker_options(unit),
            }
        }
        UnitType::Dependency => multipackage_schema::PackageCompilationStrategy::Lib {
            output_file: runner.single_unit_output(unit),
            archive_options: None,
        },
        UnitType::Library => unreachable!("library tasks are unsupported"),
        UnitType::Std => unreachable!("the std unit has no tasks"),
    };
    multipackage_schema::Task {
        package_id: unit.pkg_unique_name().into(),
        strategy,
    }
}
