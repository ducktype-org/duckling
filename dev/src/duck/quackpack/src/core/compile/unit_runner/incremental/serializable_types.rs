// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! An easily serializable counterpart to [`UnitGraph`], to be used in build fingerprints.

use std::collections::{HashMap, HashSet};
use std::path::PathBuf;

use serde::{Deserialize, Serialize};

use crate::StrId;
use crate::core::compile::unit::graph::{
    CompilationInput, CompilationInputData, GraphNodeId, UnitGraph, UnitGraphNode,
};
use crate::core::compile::unit::{PackageData, Unit, UnitType};
use crate::core::compile::unit_runner::UnitRunner;
use crate::core::identity::Identity;
use crate::core::{DependencyKind, FeatureName, Version};

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
/// A simplified, easily serializable version of [`UnitGraph`].
pub struct SerializableUnitGraph {
    pub root_id: GraphNodeId,
    pub nodes: Vec<SerializableGraphNode>,
    pub dependencies: Vec<Vec<GraphNodeId>>,
    pub packages: HashMap<Identity, SerializablePackageData>,
}

// NOTE: This type can have derived {Partial,}{Eq,Ord}, as it forwards.
#[derive(Clone, Copy, Debug, Serialize, Deserialize, PartialOrd, Ord, PartialEq, Eq)]
#[serde(rename_all = "kebab-case")]
/// A simplified, easily serializable version of [`UnitGraphNodeData`].
pub enum SerializableGraphNode {
    Unit(SerializableUnit),
    Input(SerializableCompilationInput),
}

impl SerializableGraphNode {
    /// Get the [`GraphNodeId`] of this [`SerializableGraphNode`].
    pub fn id(&self) -> GraphNodeId {
        match self {
            Self::Unit(unit) => unit.id,
            Self::Input(input) => input.id,
        }
    }

    /// Get the [`Identity`] of the underlying package.
    pub fn identity(&self) -> Identity {
        match self {
            Self::Input(input) => {
                let SerializableCompilationInputData::PackageSourceCode(identity) = input.data;
                identity
            }
            Self::Unit(unit) => unit.identity,
        }
    }
}

// NOTE: This type cannot have derived {Partial,}{Eq,Ord}, as it discards id. Also, it can't derive `Hash`.
#[derive(Clone, Copy, Debug, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
/// A simplified, easily serializable version of [`Unit`].
pub struct SerializableUnit {
    pub identity: Identity,
    pub unit_type: UnitType,
    pub id: GraphNodeId,
}

impl PartialOrd for SerializableUnit {
    fn partial_cmp(&self, other: &Self) -> Option<std::cmp::Ordering> {
        Some(self.cmp(other))
    }
}

impl Ord for SerializableUnit {
    fn cmp(&self, other: &Self) -> std::cmp::Ordering {
        (&self.identity, self.unit_type).cmp(&(&other.identity, other.unit_type))
    }
}

impl PartialEq for SerializableUnit {
    fn eq(&self, other: &Self) -> bool {
        self.identity == other.identity && self.unit_type == other.unit_type
    }
}
impl Eq for SerializableUnit {}

// NOTE: This type cannot have derived {Partial,}{Eq,Ord}, as it discards id. Also, it can't derive `Hash`.
#[derive(Clone, Copy, Debug, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
/// A simplified, easily serializable version of [`CompilationInput`].
pub struct SerializableCompilationInput {
    pub data: SerializableCompilationInputData,
    pub id: GraphNodeId,
}

impl Ord for SerializableCompilationInput {
    fn cmp(&self, other: &Self) -> std::cmp::Ordering {
        self.data.cmp(&other.data)
    }
}

impl PartialOrd for SerializableCompilationInput {
    fn partial_cmp(&self, other: &Self) -> Option<std::cmp::Ordering> {
        Some(self.cmp(other))
    }
}

impl PartialEq for SerializableCompilationInput {
    fn eq(&self, other: &Self) -> bool {
        self.data == other.data
    }
}

impl Eq for SerializableCompilationInput {}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize, PartialOrd, Ord)]
#[serde(rename_all = "kebab-case")]
/// A simplified, easily serializable version of [`CompilationInput`].
pub enum SerializableCompilationInputData {
    /// Source code of a package.
    PackageSourceCode(Identity),
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
/// A simplified, easily serializable version of [`PackageData`].
pub struct SerializablePackageData {
    pub root_path: PathBuf,
    pub deps_realization: Vec<SerializableDependencyRealization>,
    pub enabled_features: HashSet<FeatureName>,
    pub identity: Identity,
    pub version: Version,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SerializableDependencyRealization {
    pub identity: Identity,
    pub alias: Option<StrId>,
    pub ename: StrId,
    pub kind: SerializableDependencyKind,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum SerializableDependencyKind {
    Normal,
    Dev,
}

impl From<DependencyKind> for SerializableDependencyKind {
    fn from(value: DependencyKind) -> Self {
        match value {
            DependencyKind::Normal => Self::Normal,
            DependencyKind::Dev => Self::Dev,
        }
    }
}

impl SerializableUnitGraph {
    pub fn from_graph(graph: &UnitGraph) -> Self {
        Self {
            root_id: graph.root_id(),
            nodes: graph
                .compilation_order()
                .iter()
                .map(SerializableGraphNode::from_node)
                .collect(),
            dependencies: graph.all_deps().to_vec(),
            packages: graph
                .all_pkgs()
                .iter()
                .map(|(k, v)| (*k, SerializablePackageData::from_package_data(v)))
                .collect(),
        }
    }
}

impl SerializableGraphNode {
    fn from_node(node: &UnitGraphNode) -> Self {
        match node {
            UnitGraphNode::Unit(unit) => Self::Unit(SerializableUnit::from_unit(unit)),
            UnitGraphNode::Input(input) => {
                Self::Input(SerializableCompilationInput::from_input(input))
            }
        }
    }
}

impl SerializableUnit {
    pub fn from_unit(unit: &Unit) -> Self {
        Self {
            identity: unit.identity(),
            unit_type: unit.unit_type(),
            id: unit.id(),
        }
    }
}

impl SerializableCompilationInput {
    pub fn from_input(input: &CompilationInput) -> Self {
        let id = input.id();
        let CompilationInputData::PackageSourceCode(identity) = *input.data();
        Self {
            data: SerializableCompilationInputData::PackageSourceCode(identity),
            id,
        }
    }
}

impl SerializablePackageData {
    pub fn from_package_data(data: &PackageData) -> Self {
        Self {
            root_path: data.package().root().to_path_buf(),
            deps_realization: data
                .deps_realization()
                .iter()
                .map(|dep| SerializableDependencyRealization {
                    identity: dep.identity(),
                    alias: dep.alias(),
                    ename: dep.ename(),
                    kind: dep.kind().into(),
                })
                .collect(),
            enabled_features: data.enabled_features().clone(),
            identity: data.identity(),
            version: data.package().version(),
        }
    }
}

#[derive(Debug, Deserialize, Serialize, Clone, Default, Eq, PartialEq)]
/// Additional metadata for the build.
///
/// Right now contains only additional flags.
pub struct SerializableBuildMetadata {
    pub duckcflags: Vec<String>,
    pub linker: Option<PathBuf>,
    pub linkerflags: Vec<String>,
}

impl SerializableBuildMetadata {
    pub fn new(runner: &UnitRunner<'_, '_>) -> Self {
        let config = runner.build_config;
        let duckcflags = {
            let mut duckcflags = config.duckcflags.clone().unwrap_or_default();
            duckcflags.sort();
            duckcflags
        };
        let linker = config.linker.clone();
        let linkerflags = {
            let mut linkerflags = config.linkerflags.clone().unwrap_or_default();
            linkerflags.sort();
            linkerflags
        };
        Self {
            duckcflags,
            linker,
            linkerflags,
        }
    }
}
