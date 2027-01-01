// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Synchronization helpers.

use std::sync::LockResult;

use tracing::warn;

/// Gets the guarded value out of a lock result, even when the lock is poisoned.
pub trait UnwrapFromPoison<T> {
    /// Returns the value. When the lock is poisoned, logs a warning and returns the value anyway.
    fn unwrap_from_poison(self) -> T;
}

impl<T> UnwrapFromPoison<T> for LockResult<T> {
    fn unwrap_from_poison(self) -> T {
        match self {
            Self::Ok(value) => value,
            Self::Err(poison) => {
                warn!(error = %poison, "the mutex is poisoned, using its data anyway");
                poison.into_inner()
            }
        }
    }
}
