// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Removing files from a storage.
use std::collections::HashSet;
use std::fs::DirEntry;
use std::path::Path;

use duck_core::schemas::config::HumanDuration;
use jiff::Timestamp;
use storage::paths::Storage;
use storage::{locks, paths};
use tracing::{debug, trace, warn};

use crate::core::storage::venv::Venv;
use crate::core::storage::venv_id::{ToVenvId, VenvId};
use crate::core::{PackageId, storage};
use crate::error::ErrorsLogger;
use crate::util::filesystem::{remove_file, remove_tree};
use crate::{DuckContext, QuackResult, QuackResultContext, qp_bail};

#[derive(Debug)]
/// An output of a [`clean_storage`].
pub struct CleanOutput {
    /// Ids of removed venvs.
    pub removed_venvs: Vec<VenvId>,
    /// Errors encountered during this clean operation.
    pub encountered_errors: ErrorsLogger,
}

/// Delete a virtual environment from storage, assuming that the caller holds venv's [`TrySyncLock`](storage::locks::TrySyncLock).
pub fn delete_venv_with_sync_lock_held(
    ctx: &DuckContext,
    storage: &Storage,
    venv_id: VenvId,
) -> QuackResult<()> {
    let data_lock = storage.data_locks().open_exclusive(venv_id, ctx)?;
    if !storage.venv_dir(venv_id).is_dir() {
        debug!("venv `{venv_id}` does not exist, nothing to delete");
        return Ok(());
    }
    remove_tree(storage.venv_dir(venv_id))?;
    remove_file(data_lock.path())?;
    ctx.info(format!("successfully removed venv `{venv_id}`"))
}

/// Delete a virtual environment from storage.
#[tracing::instrument(skip_all, fields(root = %storage_root.display(), id = %venv.to_venv_id()))]
pub fn delete_venv(ctx: &DuckContext, storage_root: &Path, venv: impl ToVenvId) -> QuackResult<()> {
    let storage = paths::Storage::new(storage_root);
    let venv_id = venv.to_venv_id();

    let _sync_lock = {
        // First context is for IO results, second for unpacking Option (None = would block).
        let lock = locks::TrySyncLock::new(&storage, venv_id)
            .with_context(|| format!("failed to acquire a lock for venv `{venv_id}`"))?;
        let Some(lock) = lock else {
            qp_bail!("another synchronization operation is ongoing in venv `{venv_id}`")
        };
        lock
    };
    remove_file(storage.sync_locks_path().join(venv_id))?;
    delete_venv_with_sync_lock_held(ctx, &storage, venv_id)
}

/// Remove orphaned packages and expired temporary virtual environments from storage.
#[tracing::instrument(skip_all, fields(root = %storage_root.display()))]
pub fn clean_storage(ctx: &DuckContext, storage_root: &Path) -> QuackResult<CleanOutput> {
    let temporary_lifetime = ctx.storage_tmp_lifetime()?;
    let storage = paths::Storage::new(storage_root);
    let mut removed_venvs = vec![];
    let _lock = locks::CleanLock::new(&storage, ctx).context("failed to acquire a clean lock")?;
    let mut all_deps = HashSet::new();
    let now = Timestamp::now();
    let venvs = {
        let venvs = storage.iter_venvs()?;
        venvs.into_iter().collect::<Result<Vec<_>, _>>()?
    };
    trace!(?venvs, "checking venvs");
    let mut logger = ErrorsLogger::default();
    for venv in venvs {
        let _ = logger.log_result(clean_venv_from_storage(
            venv,
            &storage,
            temporary_lifetime,
            now,
            &mut removed_venvs,
            &mut all_deps,
            ctx,
        ));
    }
    removed_venvs.sort_by(|lhs, rhs| lhs.compare_lexicographically(rhs));
    debug!(?removed_venvs);
    let _ =
        logger.log_result(locks::cleanup_locks(&storage).context("failed to cleanup some locks"));
    trace!(?all_deps, "used dependencies");
    ctx.info("successfully cleaned the storage")?;
    Ok(CleanOutput {
        removed_venvs,
        encountered_errors: logger,
    })
}

/// Remove a single venv from a storage.
/// A helper for [`clean_storage`].
#[tracing::instrument(skip_all, fields(id = %dir.file_name().to_venv_id()))]
fn clean_venv_from_storage(
    dir: DirEntry,
    storage: &Storage,
    temporary_lifetime: &HumanDuration,
    now: Timestamp,
    removed_venvs: &mut Vec<VenvId>,
    all_deps: &mut HashSet<PackageId>,
    ctx: &DuckContext,
) -> QuackResult<()> {
    let venv_id = dir.file_name().to_venv_id();
    let venv = Venv::fix_and_load(storage, venv_id, ctx)?;
    let Some(mut venv) = venv else {
        warn!("failed to fix and load the venv, removing it anyway");
        remove_tree(dir.path()).with_context(|| {
            format!(
                "failed to remove the venv `{venv_id}` at `{}`",
                dir.path().display()
            )
        })?;
        removed_venvs.push(venv_id);
        return Ok(());
    };
    let mut requires_save = false;
    let data = venv.data_mut();
    // last_synchronization can exceed current_time only if there was a system time change.
    // If ephemeral venv's previous last_synchronization is far in the future, we may never
    // clean it. Choosing to truncate the last_access to the present time may instead
    // cause premature cleanups (when measured in real time), but that should
    // not be problem for ephemeral venv.
    if data.last_synchronization() > now {
        data.set_last_synchronization(now);
        requires_save = true;
        debug!("last synchronization is in the future, truncating it to now");
    }

    let is_too_old = match data
        .last_synchronization()
        .checked_add(**temporary_lifetime)
    {
        Ok(updated_last_synchronization) => updated_last_synchronization < now,
        Err(err) => {
            warn!(
                ?err,
                "`{venv_id}` last synchronization would overflow; `{}`, `{:?}`",
                data.last_synchronization(),
                temporary_lifetime
            );
            let warning = format!(
                "not removing venv `{venv_id}`, as adding temporary lifetime `{}` to the last synchronization time would overflow",
                temporary_lifetime.human_description(),
            );
            ctx.term().warning(warning)?;
            false
        }
    };
    let should_remove_venv = data.is_ephemeral() && is_too_old;
    trace!(
        ephemeral = %data.is_ephemeral(),
        last_synchronization = %data.last_synchronization(),
        %now,
        ?temporary_lifetime,
        %is_too_old,
    );
    if should_remove_venv {
        debug!("removing the venv, as it is ephemeral and too old");
        remove_tree(dir.path()).with_context(|| {
            format!(
                "failed to remove the venv `{venv_id}` at `{}`",
                dir.path().display()
            )
        })?;
        removed_venvs.push(venv_id);
        return Ok(());
    }
    // We're done mutating data, let's make borrow checker happy.
    let data = venv.data();
    if requires_save {
        venv.save_to(storage, ctx)?;
    }
    all_deps.extend(data.freeze().dependencies().iter().filter_map(|dep| {
        if dep.identity().origin().kind().is_local() {
            None
        } else {
            Some(dep.to_package_id())
        }
    }));
    Ok(())
}
