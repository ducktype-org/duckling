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
use std::path::PathBuf;

use tracing::trace;

use self::early_graph::creating_graph::create_early_graph_from_bcx;
use self::profiles::Profile;
use self::unit::graph::lower_early_graph;
use self::unit_runner::{CompilationOutput, CompilationTarget, UnitRunner};
use crate::QuackResult;
use crate::core::compile::artifacts_layout::ArtifactsLayout;
use crate::core::identity::Identity;
use crate::core::solver::solver_freeze::SolverFreeze;
use crate::core::storage::paths::Storage;
use crate::core::{AnyPackage, FeatureName, PackageContext, PackageId};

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
    pub layout: Box<dyn ArtifactsLayout>,
    pub jobs: usize,
    /// Root of the standard library sources: the parent of `core/`, `std/` and `exp/`.
    /// See [`default_std_path`].
    pub std_path: PathBuf,
}

/// Name of the directory with the standard library, next to the `duck` binary, when the
/// `fixed-std-path` feature is disabled.
#[cfg(not(feature = "fixed-std-path"))]
const STD_DIR_NEXT_TO_BINARY: &str = "duck_lib";

/// Get the default root of the standard library sources, decided the same way as in `duckc`:
/// - with the `fixed-std-path` feature (default), it is `dev/src/lib` of the source tree this
///   binary was built from;
/// - without it, it is the `duck_lib/` directory next to the `duck` binary.
pub fn default_std_path() -> QuackResult<PathBuf> {
    #[cfg(feature = "fixed-std-path")]
    {
        // `CARGO_MANIFEST_DIR` is `dev/src/duck/quackpack`.
        let src_dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .ancestors()
            .nth(2)
            .expect("`CARGO_MANIFEST_DIR` is `dev/src/duck/quackpack`");
        Ok(src_dir.join("lib"))
    }
    #[cfg(not(feature = "fixed-std-path"))]
    {
        use crate::QuackResultContext;

        let exe = std::env::current_exe().context("failed to find the path of `duck`")?;
        let dir = exe
            .parent()
            .with_context(|| format!("`{}` has no parent directory", exe.display()))?;
        Ok(dir.join(STD_DIR_NEXT_TO_BINARY))
    }
}

impl BuildContext<'_, '_> {
    /// Returns `true` if we should compile to DVM.
    pub fn targets_dvm(&self) -> bool {
        self.compilation_target().is_dvm()
    }

    /// Returns [`CompilationTarget`] for this build.
    pub fn compilation_target(&self) -> CompilationTarget {
        if self.profile.dvm_bytecode {
            CompilationTarget::DVM
        } else {
            CompilationTarget::LLVM
        }
    }
}

/// Compile project inside the [`BuildContext`].
/// Note:
/// -----
/// `pkgs` should be all packages present in the freeze, including the root package.
///
/// # Panics
/// Panics if we're compiling a script.
#[tracing::instrument(skip_all)]
pub fn compile(
    bcx: BuildContext<'_, '_>,
    pkgs: Vec<(PackageId, AnyPackage)>,
) -> QuackResult<CompilationOutput> {
    trace!(?bcx);
    // @TODO: #2900 Unmock this.
    if bcx.pcx.package().is_script() {
        panic!("compiling scripts via Unit and manifest.json is not (yet) supported")
    }
    let graph = create_early_graph_from_bcx(&bcx, pkgs)?;
    trace!(early_graph = ?graph, "created EarlyGraph");
    let unit_graph = lower_early_graph(graph, bcx.std_path.clone());
    trace!(?unit_graph, "created UnitGraph");
    let runner = UnitRunner::new(unit_graph, &bcx)?;
    runner.run()
}
