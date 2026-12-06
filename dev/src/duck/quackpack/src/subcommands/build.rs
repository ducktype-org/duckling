// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! `build` subcommand execution logic.
use crate::core::compile::profiles::Profile;
use crate::core::compile::unit_runner::CompilationOutput;
use crate::core::compile::{self, BuildContext, CompilationTarget};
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
    /// List of targets to compile.
    pub targets: Vec<CompilationTarget>,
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
        targets,
        overwrite,
        frozen,
        strict_errors,
        jobs,
    } = options;
    let root_identity = pcx.package().as_a_local_identity()?;
    let SyncOutput {
        new_freeze,
        loaded_packages,
        sync_lock: lock,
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
    let _compile_lock = lock.into_compile_lock();
    let profile = Profile::construct_profile(profile, pcx.package().manifest().profiles())?;
    let bcx = BuildContext {
        pcx: &pcx,
        root_identity,
        freeze: new_freeze,
        storage,
        used_features,
        targets,
        profile,
        shared,
        jobs,
    };
    compile::compile(bcx, loaded_packages)
}
