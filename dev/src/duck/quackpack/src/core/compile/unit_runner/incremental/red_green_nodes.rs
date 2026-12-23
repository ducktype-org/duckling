// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Logic for deciding whether a node is green (we can reuse previous build artifacts) or red (we cannot do that).
//! Node is green if:
//! 1. It was present in the previous build graph.
//! 2. All of its dependencies are green.
//! 3. Node-specific check passed.
//!
//! Node-specific check
//! -------------------
//! For source code inputs the check is that:
//! - all Duckling files in the package have mtime and ctime (change time) earlier than previous build start timestamp and
//! - the number of Duckling files inside the package remained the same.
//!
//! The standard library sources are checked the same way, over the [`STD_SOURCE_DIRS`] of the std path.
//!
//! We need the second check, because the first check cannot detect deleting files.
//! Two checks are sufficient, since the first one detects adding new files.
//!
//! We check ctime, to take renames and moves into account.
//!
//! For units the check is that artifacts for the unit exist and have mtime and ctime earlier than previous build end timestamp.
//!
//! Why two timestamps
//! ------------------
//! Notice that we need two timestamps, since artifacts produced during the compilation have mtime later than the start,
//! and source code files should have mtime earlier than the start.

use std::convert::Infallible;
use std::ops::ControlFlow;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use duck_core::util::filesystem::{TryFileVisitor, visit_duckling_source_files};

use crate::QuackResult;
use crate::core::compile::unit::Unit;
use crate::core::compile::unit::graph::{
    CompilationInput, CompilationInputData, GraphNodeId, STD_SOURCE_DIRS, UnitGraph, UnitGraphNode,
};
use crate::core::compile::unit_runner::UnitRunner;
use crate::core::compile::unit_runner::incremental::{BuildData, IncrementalData};
use crate::util::filesystem::{change_time, modification_time};

impl UnitGraphNode {
    /// Main logic for checking whether a [`UnitGraphNode`] is green or red.
    ///
    /// Important
    /// ---------
    /// This function also updates `current_build_data` with the number of Duckling source code files for the appropriate packages.
    pub fn is_green(
        &self,
        runner: &UnitRunner<'_, '_>,
        incremental_data: &mut IncrementalData,
        current_build_data: &mut BuildData,
    ) -> QuackResult<bool> {
        let node_id = self.id();

        // For source code inputs we first do the local check
        // (to update `current_build_data` with the number of Duckling files for all packages).
        // For units we first do basic checks, which are probably faster than the local check and realistically fail far more often.
        let is_green = match self {
            Self::Input(input) => {
                input.node_specific_check(incremental_data, &runner.graph, current_build_data)?
                    && meets_trivial_green_preconditions(incremental_data, node_id, &runner.graph)
            }
            Self::Unit(unit) => {
                meets_trivial_green_preconditions(incremental_data, node_id, &runner.graph)
                    && unit.node_specific_check(incremental_data.prev_build_end(), runner)?
            }
        };

        if is_green {
            incremental_data.mark_as_green(node_id);
            Ok(true)
        } else {
            Ok(false)
        }
    }
}

/// Helper for [`UnitGraphNode::is_green`].
/// Performs the obvious checks, namely that:
/// - the node is common with the previous build graph and
/// - all node's dependencies are green.
fn meets_trivial_green_preconditions(
    incremental_data: &IncrementalData,
    node_id: GraphNodeId,
    graph: &UnitGraph,
) -> bool {
    // If node was not in the previous build then it is red.
    if !incremental_data.common_nodes().contains(&node_id) {
        return false;
    }

    // Check that all dependencies are green.
    graph
        .deps_for(node_id)
        .iter()
        .all(|dep_id| incremental_data.green_nodes().contains(dep_id))
}

impl CompilationInput {
    /// Local check for [`CompilationInput`].
    /// Checks that no Duckling file of the package ([`CompilationInputData::PackageSourceCode`])
    /// or of the standard library ([`CompilationInputData::StdSourceCode`]) was updated, added or removed.
    fn node_specific_check(
        &self,
        incremental_data: &IncrementalData,
        graph: &UnitGraph,
        current_build_data: &mut BuildData,
    ) -> QuackResult<bool> {
        let prev_build_start = incremental_data.prev_build_start();
        match self.data() {
            CompilationInputData::PackageSourceCode(identity) => {
                let src_path = graph
                    .package_data(*identity)
                    .package()
                    .src()
                    .expect("always package"); // @TODO: #2900 make script-units work.
                let check = check_source_files([src_path], prev_build_start)?;
                current_build_data
                    .add_number_of_source_files(*identity, check.number_of_source_files);
                let prev_number = incremental_data.prev_number_of_source_files().get(identity);
                Ok(check.is_unchanged(prev_number.copied()))
            }
            CompilationInputData::StdSourceCode => {
                let std_path = graph.std_path();
                // Missing directories are skipped: `duckc` reports them when it compiles std.
                let dirs = STD_SOURCE_DIRS.map(|dir| std_path.join(dir));
                let dirs = dirs.iter().map(PathBuf::as_path).filter(|dir| dir.exists());
                let check = check_source_files(dirs, prev_build_start)?;
                current_build_data.set_number_of_std_source_files(check.number_of_source_files);
                Ok(check.is_unchanged(incremental_data.prev_number_of_std_source_files()))
            }
        }
    }
}

/// Visit the Duckling files in every directory of `dirs` with an [`InputCheckVisitor`] comparing
/// them against `timestamp`.
fn check_source_files<'a>(
    dirs: impl IntoIterator<Item = &'a Path>,
    timestamp: SystemTime,
) -> QuackResult<InputCheckVisitor> {
    let mut check_visitor = InputCheckVisitor::new(timestamp);
    for dir in dirs {
        visit_duckling_source_files(dir.to_path_buf(), &mut check_visitor)?;
    }
    Ok(check_visitor)
}

/// Implementor of [`TryFileVisitor`] used by [`CompilationInput::node_specific_check`].
/// Checks if a single Duckling file has mtime and ctime earlier than a given timestamp,
/// and counts the number of visited Duckling files.
struct InputCheckVisitor {
    all_mtimes_ok: bool,
    number_of_source_files: u32,
    timestamp: SystemTime,
}

impl InputCheckVisitor {
    /// Create new [`InputCheckVisitor`].
    fn new(timestamp: SystemTime) -> Self {
        Self {
            all_mtimes_ok: true,
            number_of_source_files: 0,
            timestamp,
        }
    }

    /// Whether all visited files predate the timestamp and their number is `prev_number_of_source_files`.
    fn is_unchanged(&self, prev_number_of_source_files: Option<u32>) -> bool {
        self.all_mtimes_ok && prev_number_of_source_files == Some(self.number_of_source_files)
    }
}

impl TryFileVisitor for InputCheckVisitor {
    type Break = Infallible;

    fn visit(&mut self, path: PathBuf) -> QuackResult<ControlFlow<Self::Break>> {
        let mtime = modification_time(&path)?;
        let ctime = change_time(&path)?;
        let mtime_ok = mtime < self.timestamp && ctime < self.timestamp;
        self.all_mtimes_ok &= mtime_ok;
        self.number_of_source_files += 1;
        Ok(ControlFlow::Continue(()))
    }
}

impl Unit {
    /// Local check for [`Unit`].
    /// Checks that artifacts for the unit exist and have mtime earlier than timestamp.
    fn node_specific_check(
        &self,
        previous_timestamp: SystemTime,
        runner: &UnitRunner<'_, '_>,
    ) -> QuackResult<bool> {
        let artifacts_file = runner.unit_output(self);
        if artifacts_file.exists() {
            let mtime = modification_time(&artifacts_file)?;
            let ctime = change_time(artifacts_file)?;
            Ok(mtime < previous_timestamp && ctime < previous_timestamp)
        } else {
            Ok(false)
        }
    }
}
