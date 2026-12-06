// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Main entrypoint for compiling an entire project.
//!
//! Notable modules are:
//! - [`early_graph`][]: creating and modifying dependency graphs; notably, it checks for cycles,
//!   expands features, and removes disabled dependencies,
//! - [`duckc`][]: executing the compiler itself, it handles different compiler execution modes.
use std::fmt;

use tracing::trace;

use self::early_graph::creating_graph::create_early_graph_from_bcx;
use self::profiles::Profile;
use self::unit::graph::lower_early_graph;
use self::unit_runner::{CompilationOutput, UnitRunner};
use crate::core::identity::Identity;
use crate::core::solver::solver_freeze::SolverFreeze;
use crate::core::storage::paths::Storage;
use crate::core::{AnyPackage, FeatureName, PackageContext, PackageId};
use crate::{QuackResult, qp_bail_internal};

pub mod artifacts_layout;
pub mod compiler_package;
pub mod duckc;
pub mod early_graph;
pub mod profiles;
pub mod unit;
pub mod unit_runner;
pub mod unit_task_generator;

/// A common message for panicking when a manifest is missing a dependency.
pub fn missing_depenendcy_in_manifest(
    root_name: &str,
    dep_ename: &str,
    context: &dyn fmt::Debug,
) -> ! {
    panic!(
        "malformed manifest of `{root_name}`: missing dependency `{dep_ename}` in the manifest {context:#?}"
    )
}

/// A common message for panicking when any graph is missing a key.
pub fn missing_depenendcy_in_graph(id: Identity, context: &dyn fmt::Debug) -> ! {
    panic!("missing dependency `{id}` in the graph {context:#?}")
}

#[derive(Debug)]
/// All informations required to compile a project.
pub struct BuildContext<'duck, 'ctx> {
    /// Package to build or venv of the script.
    pub pcx: &'ctx PackageContext<'duck>,
    pub root_identity: Identity,
    pub freeze: SolverFreeze,
    pub storage: Storage,
    pub used_features: Vec<FeatureName>,
    pub profile: Profile,
    pub targets: Vec<CompilationTarget>,
    pub shared: bool,
    pub jobs: usize,
}

impl BuildContext<'_, '_> {
    /// Returns `true` if we should compile to DVM.
    pub fn is_backend_dvm(&self) -> bool {
        self.backend().is_dvm()
    }

    /// Returns [`CompilationBackend`] for this build.
    pub fn backend(&self) -> CompilationBackend {
        if self.profile.dvm_bytecode {
            CompilationBackend::DVM
        } else {
            CompilationBackend::LLVM
        }
    }
}

/// Compile project inside the [`BuildContext`].
/// Note:
/// -----
/// `pkgs` should be all packages present in the freeze, including the root package.
#[tracing::instrument(skip_all)]
pub fn compile(
    bcx: BuildContext<'_, '_>,
    pkgs: Vec<(PackageId, AnyPackage)>,
) -> QuackResult<CompilationOutput> {
    trace!(?bcx);
    // @TODO: #2900 Unmock this.
    if bcx.pcx.package().is_script() {
        qp_bail_internal!("compiling scripts via Unit and manifest.json is not (yet) supported")
    }
    let graph = create_early_graph_from_bcx(&bcx, pkgs)?;
    trace!(early_graph = ?graph, "created EarlyGraph");
    let unit_graph = lower_early_graph(graph, &bcx)?;
    trace!(?unit_graph, "created UnitGraph");
    let runner = UnitRunner::new(unit_graph, &bcx)?;
    runner.run()
}

#[derive(Debug, Clone, Copy)]
/// Target to be compiled.
pub enum CompilationTarget {
    /// Executable target.
    Executable,
    /// Static library.
    StaticLib,
    /// Shared/DVM library.
    SharedLib,
}

#[derive(Debug, Clone, Copy, Eq, PartialEq)]
/// Which compilation backend we compile to.
pub enum CompilationBackend {
    /// We are compiling to LLVM.
    LLVM,
    /// We are compiling to DVM.
    DVM,
}

impl CompilationBackend {
    /// Returns `true` if the backend is [`LLVM`].
    ///
    /// [`LLVM`]: CompilationBackend::LLVM
    #[must_use]
    pub fn is_llvm(self) -> bool {
        matches!(self, Self::LLVM)
    }

    /// Returns `true` if the backend is [`DVM`].
    ///
    /// [`DVM`]: CompilationBackend::DVM
    #[must_use]
    pub fn is_dvm(self) -> bool {
        matches!(self, Self::DVM)
    }
}
