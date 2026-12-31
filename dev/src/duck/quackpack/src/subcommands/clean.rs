// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::fs::FileType;
use std::path::Path;

use duck_core::util::filesystem::{create_dir_iterator, remove_tree};
use duck_core::{QuackResult, QuackResultContext, StrId, qp_bail};

use crate::core::PackageContext;
use crate::core::compile::artifacts_layout::ArtifactsLayout;
use crate::core::compile::artifacts_layout::shared::SharedProfileLayout;
use crate::core::compile::artifacts_layout::standard::StandardArtifactsLayout;
use crate::core::compile::profiles::Profile;
use crate::core::storage::paths::Storage;
use crate::core::storage::venv_id::ToVenvId;
use crate::core::storage::{delete_venv_with_sync_lock_held, locks};

/// Options for cleaning synchronization and compilation artifacts.
pub struct CleanOptions<'duck> {
    pub mode: CleanMode,
    pub pcx: &'duck PackageContext<'duck>,
}

/// Possible cleaning targets.
pub enum CleanMode {
    All,
    NonShared,
    Profile(StrId),
}

impl CleanMode {
    /// Whether to remove the package's venv from the storage.
    fn remove_synchronization_artifacts(&self) -> bool {
        !matches!(self, Self::Profile(_))
    }
}

/// Clean synchronization and build artifacts, given [`CleanOptions`].
pub fn clean(options: CleanOptions) -> QuackResult<()> {
    let CleanOptions { mode, pcx } = options;
    let storage = Storage::new(pcx.storage_path());
    let venv_id = pcx.to_venv_id();
    let _sync_lock = {
        // First context is for IO results, second for unpacking Option (None = would block).
        let lock = locks::TrySyncLock::new(&storage, venv_id)
            .with_context(|| format!("failed to acquire a lock for venv `{venv_id}`"))?;
        let Some(lock) = lock else {
            qp_bail!("another synchronization operation is ongoing in venv `{venv_id}`")
        };
        lock
    };
    if mode.remove_synchronization_artifacts() {
        delete_venv_with_sync_lock_held(pcx.ctx(), &storage, venv_id)?;
    }

    let artifacts_path = pcx.package().artifacts_directory();
    // Precise layout does not matter, as we only want to take the lock, which is the same for shared/standard layout.
    let _compile_artifacts_lock = StandardArtifactsLayout::new(artifacts_path.to_path_buf())
        .acquire_global_lock(pcx.ctx())
        .with_context(|| {
            format!(
                "failed to lock compilation artifacts at `{}`",
                artifacts_path.display()
            )
        })?;
    delete_compilation_artifacts(artifacts_path, mode, pcx)
}

/// Helper for [`clean`].
fn delete_compilation_artifacts(
    artifacts_dir: &Path,
    mode: CleanMode,
    pcx: &PackageContext,
) -> QuackResult<()> {
    match mode {
        CleanMode::All => {
            remove_tree(artifacts_dir).with_context(|| {
                format!(
                    "failed to delete compilation artifacts at `{}`",
                    artifacts_dir.display()
                )
            })?;
            pcx.ctx().info(format!("removed compilation artifacts of `{}`", pcx.package().name()))
        },
        CleanMode::Profile(profile_name) => {
            let profile = Profile::construct_profile(profile_name, pcx.package().manifest().profiles())?;

            // The precise layout does not matter, as we only care about profile layout path, which is the same for shared/standard layout.
            let layout =
                StandardArtifactsLayout::new(artifacts_dir.to_path_buf()).for_profile(profile);
            let profile_artifacts = layout.root_directory();
            remove_tree(profile_artifacts).with_context(|| {
                format!(
                    "failed to delete compilation artifacts at `{}`",
                    artifacts_dir.display()
                )
            })?;
            pcx.ctx().info(format!("removed compilation artifacts of `{}` for profile `{profile_name}`", pcx.package().name()))
        }
        CleanMode::NonShared => {
            for dir_entry in create_dir_iterator(artifacts_dir)? {
                let dir_entry = dir_entry?;
                // We only filter directories, since the only non-directory entry is the global artifacts lock, which must not be deleted here.
                if FileType::is_dir(&dir_entry.file_type()?) {
                    if !dir_entry
                        .file_name()
                        .to_string_lossy()
                        .starts_with(SharedProfileLayout::DIR_PREFIX) {
                            // `if` skips shared artifacts.
                            remove_tree(dir_entry.path()).with_context(|| {
                                format!(
                                    "failed to delete compilation artifacts at `{}`",
                                    dir_entry.path().display()
                                )
                            })?;
                    }
                }
            }
            pcx.ctx().info(format!("removed non-shared compilation artifacts of `{}`", pcx.package().name()))
        }
    }
}
