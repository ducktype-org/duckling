// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`Unit`] is a single task to be performed during the compilation pipeline.
//! This is not to be misleaded with [`Task`](crate::core::compile::duckc::multipackage_schema::Task),
//! which represents a low-level duckc task.

use std::collections::HashSet;
use std::env::consts::{DLL_PREFIX, DLL_SUFFIX, EXE_SUFFIX};
use std::hash::Hash;
use std::sync::Arc;

use serde::{Deserialize, Serialize};

use self::graph::GraphNodeId;
use super::duckc::multipackage_schema;
use super::unit_runner::UnitRunner;
use crate::StrId;
use crate::core::compile::BuildContext;
use crate::core::compile::unit_runner::CompilationTarget;
use crate::core::identity::Identity;
use crate::core::valid_package_name::sanitize_duckc_package_id;
use crate::core::{AnyPackage, DependencyKind, FeatureName};
use crate::util::hash::sha256_string;

pub mod graph;
pub mod graph_visitor;

// Missing constants from [`std::env::consts`].
pub(crate) const STATIC_LIB_SUFFIX: &str = ".a";

// Duckling specific.
const DVM_SUFFIX: &str = ".dbc";

#[derive(Clone, Debug)]
/// A single action to be performed during the compilation process.
///
/// [`Unit`]s are internally linked to the [`UnitGraph`] and they should not be mixed, as it could
/// lead to weird results.
pub struct Unit {
    /// Necessary information about the package for which this [`Unit`] is constructed.
    package_data: Arc<PackageData>,
    /// Type of the task to perform.
    unit_type: UnitType,
    /// Id of this [`Unit`] in a [`UnitGraph`].
    id: GraphNodeId,
}

#[derive(Debug, Clone, Copy, Eq, PartialEq, Hash, Serialize, Deserialize, PartialOrd, Ord)]
/// What task to perform this [`Unit`] represents.
///
/// Note: Mapping to the [`Strategy`] is done by [`UnitTaskGenerator`].
///
/// [`Strategy`]: super::duckc::multipackage_schema::PackageCompilationStrategy
/// [`UnitTaskGenerator`]: super::unit_task_generator::UnitTaskGenerator
pub enum UnitType {
    /// Compile to a binary.
    /// Maps to the `Native` or `DvmExe` strategy.
    Binary,
    /// Compile to a library (`.dll`, `.so`, `.a`, etc).
    /// This type is (still) unsupported.
    Library,
    /// This [`Unit`] is a dependency and can produce only minimal artifacts.
    /// Maps to the `Lib` or `DvmLib` compilation strategy, and will produce only minimal archives:
    /// they might be incomplete, but linker will take care of this (when compiling the root package
    /// with [`Binary`](Self::Binary) or [`Library`](Self::Library) types).
    Dependency,
}

impl Unit {
    /// Create a new [`Unit`].
    pub fn new(package: Arc<PackageData>, unit_type: UnitType, id: GraphNodeId) -> Self {
        Self {
            package_data: package,
            unit_type,
            id,
        }
    }

    /// Get the package of this [`Unit`].
    pub fn package(&self) -> &AnyPackage {
        self.package_data().package()
    }

    /// Get the [`PackageData`] of the package of this [`Unit`].
    pub fn package_data(&self) -> &PackageData {
        &self.package_data
    }

    /// Get the enabled features of this [`Unit`].
    pub fn enabled_features(&self) -> &HashSet<FeatureName> {
        self.package_data().enabled_features()
    }

    /// Get the type of produced artifacts by this [`Unit`].
    pub fn unit_type(&self) -> UnitType {
        self.unit_type
    }

    /// Get the [`Identity`] of this [`Unit`].
    pub fn identity(&self) -> Identity {
        self.package_data().identity()
    }

    /// Get a unique (in terms of the current compilation graph) name of the underlying package.
    /// See [`PackageData::unique_name`].
    pub fn pkg_unique_name(&self) -> String {
        self.package_data().unique_name()
    }

    /// Get a descriptive name of the underlying package.
    ///
    /// It's a _nice_ name, which can be displayed to the user.
    pub fn pkg_descriptive_name(&self) -> String {
        let name = self.package().name();
        let version = self.package().version();
        format!("{name} version {version}")
    }

    /// Get the filename of the output of this [`Unit`].
    pub fn output_file_name(&self, bcx: &BuildContext<'_, '_>) -> String {
        let name = self.package().name();
        match (self.unit_type(), bcx.compilation_target()) {
            // LLVM
            (UnitType::Binary, CompilationTarget::LLVM) => format!("{}{}", name, EXE_SUFFIX),
            (UnitType::Library, CompilationTarget::LLVM) => {
                format!("{}{}{}", DLL_PREFIX, name, DLL_SUFFIX)
            }
            (UnitType::Dependency, CompilationTarget::LLVM) => {
                format!("{}{}", self.pkg_unique_name(), STATIC_LIB_SUFFIX)
            }

            // DVM
            (UnitType::Binary | UnitType::Library, CompilationTarget::DVM) => {
                format!("{}{}", name, DVM_SUFFIX)
            }
            (UnitType::Dependency, CompilationTarget::DVM) => {
                format!("{}{}", self.pkg_unique_name(), DVM_SUFFIX)
            }
        }
    }

    /// Get the [`GraphNodeId`] of this [`Unit`].
    pub fn id(&self) -> GraphNodeId {
        self.id
    }
}

/// All compilation-necessary information about a singular package.
#[derive(Clone, Debug)]
pub struct PackageData {
    package: AnyPackage,
    deps_realization: Vec<DependencyRealization>,
    enabled_features: HashSet<FeatureName>,
    identity: Identity,
}

impl PackageData {
    /// Get the underlying [`AnyPackage`].
    pub fn package(&self) -> &AnyPackage {
        &self.package
    }

    /// Get the underlying mapping for dependencies' realizations.
    pub fn deps_realization(&self) -> &[DependencyRealization] {
        &self.deps_realization
    }

    /// Get the underlying enabled features.
    pub fn enabled_features(&self) -> &HashSet<FeatureName> {
        &self.enabled_features
    }

    /// Get the underlying [`Identity`].
    pub fn identity(&self) -> Identity {
        self.identity
    }

    /// Get a unique (in terms of the current compilation graph) name of the package. It is the
    /// package id passed to duckc and the name of the directory with the package's artifacts.
    ///
    /// duckc mangles the id into symbol names, so it is restricted to the characters allowed
    /// there (see [`sanitize_duckc_package_id`]). It stays unique, as the hash of the origin of
    /// the package is a part of it.
    // @TODO: #4312 For a local package the origin is its absolute path, so the same project gets
    // different symbol names in different folders.
    pub fn unique_name(&self) -> String {
        let id = sha256_string(self.identity.origin().to_string());
        let name = self.package.name();
        let version = self.package.version();
        sanitize_duckc_package_id(&format!("{}-{}-{}", name, version, id))
    }

    /// Get a single [`multipackage_schema::Package`] for this package.
    pub fn multipackage_schema_package(
        &self,
        runner: &UnitRunner<'_, '_>,
    ) -> multipackage_schema::Package {
        let package = &self.package;
        let import_name = package.normalised_name();
        let version = package.version();
        let features = {
            let mut features = self.enabled_features.iter().copied().collect::<Vec<_>>();
            features.sort();
            features
        };
        let dependencies = self
            .deps_realization
            .iter()
            .filter(|dep| runner.bcx.intent.enables_kind_for_compilation(dep.kind))
            .map(|dep| multipackage_schema::Dependency {
                id: runner.graph.package_data(dep.identity).unique_name().into(),
                alias: dep.alias.map(|alias| alias.to_string()),
            })
            .collect();
        let Some(source_directory) = package.src() else {
            panic!("asked for src directory of the global package or a script: {package:#?}")
        };
        multipackage_schema::Package {
            id: self.unique_name().into(),
            import_name,
            version,
            features,
            path_to_the_src_directory: source_directory.to_path_buf(),
            dependencies,
        }
    }
}

#[derive(Debug, Clone, Copy)]
/// A single dependency realization of a package.
pub struct DependencyRealization {
    identity: Identity,
    alias: Option<StrId>,
    ename: StrId,
    kind: DependencyKind,
}

impl DependencyRealization {
    pub fn identity(&self) -> Identity {
        self.identity
    }

    pub fn alias(&self) -> Option<StrId> {
        self.alias
    }

    pub fn ename(&self) -> StrId {
        self.ename
    }

    pub fn kind(&self) -> DependencyKind {
        self.kind
    }
}
