// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! `build` subcommand execution logic.
use tracing::debug;

use crate::core::compile::artifacts_layout::ArtifactsLayout;
use crate::core::compile::artifacts_layout::shared::SharedArtifactsLayout;
use crate::core::compile::artifacts_layout::standard::StandardArtifactsLayout;
use crate::core::compile::profiles::Profile;
use crate::core::compile::unit_runner::CompilationOutput;
use crate::core::compile::{self, BuildContext};
use crate::core::storage::{StorageSyncOptions, SyncOutput, sync};
use crate::core::{FeatureName, PackageContext};
use crate::{QuackResult, StrId};

#[derive(Debug)]
/// Options for compiling a project.
pub struct BuildOptions<'duck> {
    /// Package to compile.
    pub pcx: PackageContext<'duck>,
    /// Enabled features from the CLI.
    pub used_features: Vec<FeatureName>,
    /// Selected build profile.
    pub profile: StrId,
    /// Whether to compile all dependencies into single folder (`false`) or compile each one where its code is located (`true`).
    pub shared: bool,
    /// Artefact from [`StorageSyncOptions`].
    pub overwrite: bool,
    /// Artefact from [`StorageSyncOptions`].
    pub frozen: bool,
    /// Artefact from [`StorageSyncOptions`].
    pub strict_errors: bool,
    /// Number of threads to use.
    pub jobs: usize,
}

/// Compile given options.
pub fn compile(options: BuildOptions<'_>) -> QuackResult<CompilationOutput> {
    let BuildOptions {
        pcx,
        used_features,
        profile,
        shared,
        overwrite,
        frozen,
        strict_errors,
        jobs,
    } = options;
    let root_identity = pcx.package().as_a_local_identity()?;
    let SyncOutput {
        new_freeze,
        loaded_packages,
        sync_lock,
        new_venv: _,
        storage,
    } = sync(
        &pcx,
        StorageSyncOptions {
            overwrite,
            frozen,
            strict_errors,
        },
    )?;
    debug!(shared_artifacts = %shared);
    let layout = artifacts_layout(&pcx, shared);

    // Take the artifacts lock before `into_compile_lock` drops the sync lock: no exclusive
    // holder of the artifacts lock (e.g `duck clean`) can run between synchronization and compilation.
    let _artifacts_lock = layout.acquire_shared_global_lock(pcx.ctx())?;
    let _compile_lock = sync_lock.into_compile_lock();

    let profile = Profile::construct_profile(profile, pcx.package().manifest().profiles())?;
    let bcx = BuildContext {
        pcx: &pcx,
        root_identity,
        freeze: new_freeze,
        storage,
        used_features,
        profile,
        layout,
        jobs,
        std_path: compile::default_std_path()?,
    };
    compile::compile(bcx, loaded_packages)
}

/// Get the appropriate [`ArtifactsLayout`].
fn artifacts_layout(pcx: &PackageContext, shared: bool) -> Box<dyn ArtifactsLayout> {
    if shared {
        Box::new(SharedArtifactsLayout::new(
            pcx.package().artifacts_directory().to_path_buf(),
        ))
    } else {
        Box::new(StandardArtifactsLayout::new(
            pcx.package().artifacts_directory().to_path_buf(),
        ))
    }
}
