// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use crate::core::DependencyKind;

#[derive(Debug, Clone, Copy, Eq, PartialEq)]
/// What is the intent of this compilation process.
///
/// Values of this enum control which dependencies are left in the graph.
// @TODO: #4197 Add some `test` intent which does *not* remove dev dependencies.
pub enum BuildIntent {
    /// We want to compile everything.
    Build,
}

impl BuildIntent {
    /// Returns `true` if a dependency with `kind` should be left in the dependencies' graph.
    pub fn enables_kind_for_compilation(self, kind: DependencyKind) -> bool {
        match (self, kind) {
            (Self::Build, DependencyKind::Normal) => true,
            (Self::Build, DependencyKind::Dev) => false,
        }
    }
}
