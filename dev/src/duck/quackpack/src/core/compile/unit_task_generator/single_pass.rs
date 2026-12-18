// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! An implementation of [`UnitTaskGenerator`], which puts all task in the graph root unit.

use crate::QuackResult;
use crate::core::compile::duckc::multipackage_schema;
use crate::core::compile::unit::graph::UnitGraphNode;
use crate::core::compile::unit::{Unit, UnitType};
use crate::core::compile::unit_runner::UnitRunner;
use crate::core::compile::unit_task_generator::UnitTaskGenerator;

/// Single pass task generator for LLVM.
/// Creates all tasks for the root [`Unit`].
#[derive(Debug, Clone, Copy)]
pub struct SinglePassTaskGenerator;

impl UnitTaskGenerator for SinglePassTaskGenerator {
    #[track_caller]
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
        _: &Unit,
        runner: &UnitRunner<'_, '_>,
    ) -> Vec<multipackage_schema::Task> {
        let mut tasks = vec![];
        for node in runner.graph.compilation_order() {
            if let UnitGraphNode::Unit(unit) = node {
                tasks.push(create_task(unit, runner));
            }
        }
        tasks
    }

    fn run_unit(&self, unit: &Unit, runner: &UnitRunner) -> bool {
        runner.graph.is_root(unit)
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
                output_file: runner.unit_output(unit),
                linking_options: runner.get_linker_options(unit),
            }
        }
        UnitType::Dependency => multipackage_schema::PackageCompilationStrategy::Lib {
            output_file: runner.unit_output(unit),
            archive_options: None,
        },
        UnitType::Library => unreachable!("library tasks are unsupported"),
    };
    multipackage_schema::Task {
        package_id: unit.pkg_unique_name().into(),
        strategy,
    }
}
