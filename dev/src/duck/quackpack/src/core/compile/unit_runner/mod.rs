// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`UnitRunner`] takes a [`UnitGraph`] and a [`UnitTaskGenerator`] and drives the compilation
//! process using them.

use core::fmt;
use std::cell::{OnceCell, RefCell};
use std::collections::HashMap;
use std::io::Write;
use std::path::PathBuf;
use std::process::ExitStatus;
use std::time::SystemTime;

use duck_core::schemas::config::BuildConfig;
use tracing::{debug, instrument, trace};

use self::incremental::ExclusiveFingerprintGuard;
use crate::core::compile::BuildContext;
use crate::core::compile::artifacts_layout::shared::SharedArtifactsLayout;
use crate::core::compile::artifacts_layout::standard::StandardArtifactsLayout;
use crate::core::compile::artifacts_layout::{ArtifactsLayout, DependencyLayout, ProfileLayout};
use crate::core::compile::duckc::process_builder::{self, DuckcSubcommand};
use crate::core::compile::duckc::{Duckc, multipackage_schema};
use crate::core::compile::profiles::Profile;
use crate::core::compile::unit::graph::{GraphNodeId, UnitGraph};
use crate::core::compile::unit::{Unit, UnitType};
use crate::core::compile::unit_runner::incremental::{BuildData, IncrementalData};
use crate::core::compile::unit_task_generator::UnitTaskGenerator;
use crate::core::compile::unit_task_generator::default::DefaultTaskGenerator;
use crate::core::compile::unit_task_generator::dvm::DvmTaskGenerator;
use crate::util::filesystem::LockedFile;
use crate::{DuckContext, QuackResult, QuackResultContext, qp_bail};

pub mod external_libs;
pub mod incremental;
pub mod outputs;

#[cfg(test)]
mod tests;

#[derive(Debug)]
/// A runner of [`Unit`]s.
pub struct UnitRunner<'duck, 'ctx> {
    pub graph: UnitGraph,
    pub task_generator: Box<dyn UnitTaskGenerator>,
    unit_statuses: RefCell<HashMap<GraphNodeId, UnitStatus>>,
    pub bcx: &'ctx BuildContext<'duck, 'ctx>,
    pub artifacts_layout: Box<dyn ArtifactsLayout>,
    pub profile_layout: Box<dyn ProfileLayout>,
    pub build_config: &'ctx BuildConfig,
    /// [`BuildData`] valid for this [`UnitRunner`] pass.
    pub build_data: OnceCell<BuildData>,
    /// [`IncrementalData`] valid for this [`UnitRunner`] pass.
    pub incremental_data: OnceCell<IncrementalData>,
}

impl<'duck, 'ctx> UnitRunner<'duck, 'ctx> {
    /// Create a new [`UnitRunner`].
    pub fn new(graph: UnitGraph, bcx: &'ctx BuildContext<'duck, 'ctx>) -> QuackResult<Self> {
        let build_config = bcx
            .pcx
            .ctx()
            .duck_cfg()
            .build()
            .context("failed to read the build configuration")?;
        let task_generator = bcx.task_generator();
        let unit_statuses = RefCell::new(build_initial_unit_statuses(&graph));
        let artifacts_layout = bcx.artifacts_layout(&graph);
        let profile_layout = artifacts_layout.for_profile(bcx.profile);
        Ok(Self {
            graph,
            task_generator,
            unit_statuses,
            bcx,
            artifacts_layout,
            profile_layout,
            build_config,
            build_data: OnceCell::new(),
            incremental_data: OnceCell::new(),
        })
    }

    /// Panics
    /// ------
    /// Panics if `build_data` is uninitialized.
    pub fn build_data(&self) -> &BuildData {
        self.build_data
            .get()
            .expect("tried to obtain unitialized build data")
    }

    /// Panics
    /// ------
    /// Panics if `build_data` is uninitialized.
    pub fn build_data_mut(&mut self) -> &mut BuildData {
        self.build_data
            .get_mut()
            .expect("tried to obtain unitialized build data")
    }

    /// Panics
    /// ------
    /// Panics if `build_data` is uninitialized.
    pub fn take_build_data(&mut self) -> BuildData {
        self.build_data
            .take()
            .expect("tried to obtain unitialized build data")
    }

    /// Panics
    /// ------
    /// Panics if `uncremental_data` is uninitialized.
    pub fn incremental_data(&self) -> &IncrementalData {
        self.incremental_data
            .get()
            .expect("tried to obtain unitialized incremental data")
    }

    /// Panics
    /// ------
    /// Panics if `uncremental_data` is uninitialized.
    pub fn incremental_data_mut(&mut self) -> &mut IncrementalData {
        self.incremental_data
            .get_mut()
            .expect("tried to obtain unitialized incremental data")
    }

    /// Get the underlying [`DuckContext`].
    fn ctx(&self) -> &DuckContext {
        self.bcx.pcx.ctx()
    }

    #[instrument(skip_all)]
    /// Drive the compilation with [`UnitRunner`].
    pub fn run(self) -> QuackResult<CompilationOutput> {
        let mut manager = self.profile_layout.fingerprint();
        let guard = manager.lock(self.ctx())?;
        self.run_with_locked_fprint(guard)
    }

    /// Drive the compilation with [`UnitRunner`], with locked fingerprint.
    fn run_with_locked_fprint(
        mut self,
        guard: ExclusiveFingerprintGuard<'_>,
    ) -> QuackResult<CompilationOutput> {
        self.manage_fingerprint(&guard)?;
        self.task_generator.pre_compilation(&self)?;
        self.run_all_needed_units()?;
        let end = SystemTime::now();
        let output = self.get_compiler_output();
        // Update timestamp, so all produced artifacts have earlier modification time that the timestamp.
        self.build_data_mut().set_end_timestamp(end);
        if let Err(e) = guard.write_build_data(self.take_build_data()) {
            self.ctx().warning(format!(
                "failed to update fingerprint at `{}`: {}",
                guard.fingerprint_path().display(),
                e.display(),
            ))?;
        }
        Ok(output)
    }

    #[instrument(skip_all)]
    /// Read the previous build fingerprint, generating [`RedGreenData`] from it.
    /// The results are written into `self.build_data` and `self.incremental_data`.
    /// Saving the new fingerprint (`self.build_data`) is postponed to the end of the whole build,
    /// so that we can record build end time as well.
    ///
    /// Note:
    /// -----
    /// Sets empty [`IncrementalData`] if there was no previous fingerprint found,
    /// parsing it returned an error or profile prohibits incremental.
    ///
    /// Panics
    /// ------
    /// Panics if `self.build_data` or `self.incremental_data` is already initialized.
    /// Thus should be called only once, at the beginning of the [`UnitRunner`] pass.
    fn manage_fingerprint(&mut self, guard: &ExclusiveFingerprintGuard<'_>) -> QuackResult<()> {
        let fprint_path = guard.fingerprint_path();
        let prev_fingerprint_exists = fprint_path.exists();
        let cur_build_data = BuildData::for_current_build(self)?;
        trace!(?cur_build_data);
        if !self.bcx.profile.incremental {
            debug!("the profile disables incremental compilation, rebuilding everything");
            self.build_data
                .set(cur_build_data)
                .expect("should be uninitialized");
            self.incremental_data
                .set(IncrementalData::default())
                .expect("should be uninitialized");
            return Ok(());
        }
        if !prev_fingerprint_exists {
            debug!(
                "no previous fingerprint at `{}`, rebuilding everything",
                fprint_path.display()
            );
            self.build_data
                .set(cur_build_data)
                .expect("should be uninitialized");
            self.incremental_data
                .set(IncrementalData::default())
                .expect("should be uninitialized");
            return Ok(());
        }
        let incremental_data = match guard.read_build_data() {
            Ok(prev_build_data) => {
                trace!(?prev_build_data);
                // Previous fingerprint is well-formed, we can use it.
                self.ctx()
                    .info_verbose("successfully loaded previous build fingerprint")?;
                cur_build_data.get_incremental_data(prev_build_data)
            }
            Err(e) => {
                // Previous fingerprint was malformed, so return empty result.
                self.ctx().warning(format!(
                    "previous fingerprint at {} is malformed: {}",
                    fprint_path.display(),
                    e.display(),
                ))?;
                IncrementalData::default()
            }
        };
        trace!(?incremental_data);
        self.build_data
            .set(cur_build_data)
            .expect("should be uninitialized");
        self.incremental_data
            .set(incremental_data)
            .expect("should be uninitialized");
        Ok(())
    }

    /// Compile all [`Unit`]s whose previous artifacts cannot be reused.
    fn run_all_needed_units(&mut self) -> QuackResult<()> {
        let compilation_order = self.graph.compilation_order().to_vec();
        for node in compilation_order {
            // The order is important, we want to run `is_green` for all nodes, since it updates `current_build_data`.
            let is_green = node.is_green(self)?;
            let Some(unit) = node.as_unit() else {
                continue;
            };
            // Task generator wants to skip this unit.
            if !self.task_generator.run_unit(unit, self) {
                continue;
            }
            if is_green {
                self.ctx().info(format!(
                    "reusing previous build artifacts for `{}`",
                    unit.package().name()
                ))?;
                continue;
            }
            match unit.unit_type() {
                UnitType::Binary | UnitType::Library | UnitType::Dependency => {
                    self.compile_unit(unit)?;
                }
            }
        }
        Ok(())
    }

    #[instrument(skip_all, fields(name = %unit.package().name(), id = %unit.id(), version = %unit.package().version(), identity = %unit.identity()))]
    /// Compile a single [`Unit`].
    fn compile_unit(&self, unit: &Unit) -> QuackResult<()> {
        debug!("starting compilation of the unit");
        self.set_unit_status(unit, UnitStatus::InProgress);
        let tasks = self.task_generator.create_tasks(unit, self);
        self.compile_unit_with_tasks(unit, tasks)?;
        self.set_unit_status(unit, UnitStatus::Finished);
        Ok(())
    }

    /// Compile a single [`Unit`] with its finished tasks.
    fn compile_unit_with_tasks(
        &self,
        unit: &Unit,
        tasks: Vec<multipackage_schema::Task>,
    ) -> QuackResult<()> {
        trace!(?tasks);
        let packages = self.collect_packages(unit);
        let schema = multipackage_schema::MultiPackage { packages, tasks };
        trace!(?schema);
        self.compile_unit_with_schema(unit, schema)
    }

    /// Compile a single [`Unit`] with its finished schema.
    fn compile_unit_with_schema(
        &self,
        unit: &Unit,
        schema: multipackage_schema::MultiPackage,
    ) -> QuackResult<()> {
        let name = unit.package().name();
        let status = (|| {
            let unit_layout = self.profile_layout.for_dependency(unit.id(), &self.graph);
            let builder =
                self.finished_builder_for_layout_and_profile(&*unit_layout, self.bcx.profile);
            let _lock = unit_layout.acquire_lock(self.ctx())?;
            let locked_manifest_file = unit_layout
                .dependency_json(self.ctx())
                .context("failed to open `deps.json`")?;
            write_schema(schema, &locked_manifest_file)?;
            // Ensure we flush, by dropping the inner `File`.
            drop(locked_manifest_file);
            self.compile_and_print(builder, name)
        })()
        .with_context(|| format!("failed to compile `{name}`"))?;
        if !status.success() {
            debug!(%status, "`duckc` failed to compile `{name}`");
            qp_bail!("failed to compile `{name}`")
        }
        debug!("successfully compiled the unit");
        Ok(())
    }

    /// Create a basic and reusable [`process_builder::DuckcProcessBuilder`].
    fn finished_builder_for_layout_and_profile(
        &self,
        layout: &dyn DependencyLayout,
        profile: Profile,
    ) -> process_builder::DuckcProcessBuilder {
        let mut builder = Duckc::new(self.ctx()).process_builder();
        builder
            .set_subcommand(DuckcSubcommand::CompilePackages)
            .set_manifest_path(&layout.dependency_json_path())
            .set_artifacts_dir(&layout.compiler_artifacts())
            .set_opt_level(profile.opt_level)
            .set_incremental(profile.incremental)
            .set_workers_count(self.bcx.jobs)
            .args(self.build_config.duckcflags.iter().flatten());
        builder
    }

    /// Execute a builder, and print messages.
    fn compile_and_print(
        &self,
        mut builder: process_builder::DuckcProcessBuilder,
        name: impl fmt::Display,
    ) -> QuackResult<ExitStatus> {
        self.ctx().info(format!("compiling `{name}`..."))?;
        self.ctx().info_verbose(format!("Running `{}`", builder))?;
        builder.execute()
    }

    /// Set a [`UnitStatus`] for the given [`Unit`].
    fn set_unit_status(&self, unit: &Unit, status: UnitStatus) {
        let id = unit.id();
        debug_assert!(
            self.unit_statuses.borrow().contains_key(&id),
            "missing status for unit {unit:?}, but we set an initial status for every unit"
        );
        self.unit_statuses.borrow_mut().insert(id, status);
    }
}

#[derive(Debug)]
/// Output of [`run`].
///
/// [`run`]: UnitRunner::run
pub struct CompilationOutput {
    /// Root [`Unit`] and path to its output.
    pub root: (Unit, PathBuf),
    /// To which target have we compiled.
    pub target: CompilationTarget,
}

#[derive(Debug, Clone, Copy, Eq, PartialEq)]
/// Which compilation backend we target.
pub enum CompilationTarget {
    /// We have compiled to LLVM.
    LLVM,
    /// We have compiled to DVM.
    DVM,
}

impl CompilationTarget {
    /// Returns `true` if the compilation target is [`LLVM`].
    ///
    /// [`LLVM`]: CompilationTarget::LLVM
    #[must_use]
    pub fn is_llvm(self) -> bool {
        matches!(self, Self::LLVM)
    }

    /// Returns `true` if the compilation target is [`DVM`].
    ///
    /// [`DVM`]: CompilationTarget::DVM
    #[must_use]
    pub fn is_dvm(self) -> bool {
        matches!(self, Self::DVM)
    }
}

/// Write a manifest into a file.
fn write_schema(
    schema: multipackage_schema::MultiPackage,
    locked_manifest_file: &LockedFile,
) -> QuackResult<()> {
    let manifest_json = serde_json::to_string_pretty(&schema).unwrap_or_else(|e| {
        panic!("failed to convert multipackage schema into a JSON string: {schema:#?} {e}")
    });
    locked_manifest_file.file().set_len(0).with_context(|| {
        format!(
            "failed to truncate `{}`",
            locked_manifest_file.path().display()
        )
    })?;
    locked_manifest_file
        .file()
        .write_all(manifest_json.as_bytes())
        .with_context(|| {
            format!(
                "failed to write manifest to `{}`",
                locked_manifest_file.path().display()
            )
        })?;
    Ok(())
}

impl BuildContext<'_, '_> {
    /// Get an appropriate [`UnitTaskGenerator`].
    pub fn task_generator(&self) -> Box<dyn UnitTaskGenerator> {
        if self.targets_dvm() {
            debug!("using `DvmTaskGenerator`");
            return Box::new(DvmTaskGenerator);
        }
        debug!("using `DefaultTaskGenerator`");
        Box::new(DefaultTaskGenerator)
    }

    /// Get an appropriate [`ArtifactsLayout`] implementation.
    pub fn artifacts_layout(&self, graph: &UnitGraph) -> Box<dyn ArtifactsLayout> {
        let root_package = graph.root_unit().package().get_package();
        let root_package_artifacts = root_package.artifacts_directory().to_path_buf();
        debug!(shared_artifacts = %self.shared);
        if self.shared {
            Box::new(SharedArtifactsLayout::new(root_package_artifacts))
        } else {
            Box::new(StandardArtifactsLayout::new(root_package_artifacts))
        }
    }
}

#[derive(Debug, Clone, Copy, Eq, PartialEq)]
/// Status of [`Unit`] during [`run`] pass.
///
/// [`run`]: UnitRunner::run
enum UnitStatus {
    /// This [`Unit`] hasn't been started.
    NotStarted,
    /// We're in progress of running this [`Unit`].
    InProgress,
    /// This [`Unit`] has finished compiling.
    Finished,
}

/// Create an initial map with statuses of all known [`Unit`]s.
///
/// By default all are [`NotStarted`]
///
/// [`NotStarted`]: UnitStatus::NotStarted
fn build_initial_unit_statuses(graph: &UnitGraph) -> HashMap<GraphNodeId, UnitStatus> {
    graph
        .compilation_order()
        .iter()
        .filter_map(|node| node.as_unit().map(|_| (node.id(), UnitStatus::NotStarted)))
        .collect()
}
