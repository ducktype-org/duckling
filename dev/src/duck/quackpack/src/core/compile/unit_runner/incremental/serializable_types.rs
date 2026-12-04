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
use crate::core::identity::Identity;
use crate::core::{FeatureName, Version};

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

    /// Get a copy of this [`SerializableUnit`], but with another [`GraphNodeId`].
    pub fn with_id(&self, id: GraphNodeId) -> Self {
        match self {
            Self::Unit(unit) => Self::Unit(unit.with_id(id)),
            Self::Input(input) => Self::Input(input.with_id(id)),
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

impl SerializableUnit {
    /// Get a copy of this [`SerializableUnit`], but with another [`GraphNodeId`].
    /// [`GraphNodeId`].
    pub fn with_id(&self, id: GraphNodeId) -> Self {
        Self { id, ..*self }
    }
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

impl SerializableCompilationInput {
    /// Get a copy of this [`SerializableUnit`], but with another [`GraphNodeId`].
    pub fn with_id(&self, id: GraphNodeId) -> Self {
        Self { id, ..*self }
    }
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
    pub deps_realization: Vec<(Identity, Option<StrId>)>,
    pub enabled_features: HashSet<FeatureName>,
    pub identity: Identity,
    pub version: Version,
}

impl SerializableGraphNode {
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

impl From<&UnitGraph> for SerializableUnitGraph {
    fn from(value: &UnitGraph) -> Self {
        Self {
            root_id: value.root_id(),
            nodes: value.compilation_order().iter().map(Into::into).collect(),
            dependencies: value.all_deps().to_vec(),
            packages: value
                .all_pkgs()
                .iter()
                .map(|(k, v)| (*k, v.as_ref().into()))
                .collect(),
        }
    }
}

impl From<&UnitGraphNode> for SerializableGraphNode {
    fn from(value: &UnitGraphNode) -> Self {
        match value {
            UnitGraphNode::Unit(unit) => Self::Unit(unit.into()),
            UnitGraphNode::Input(input) => Self::Input(input.into()),
        }
    }
}

impl From<&Unit> for SerializableUnit {
    fn from(value: &Unit) -> Self {
        Self {
            identity: value.identity(),
            unit_type: value.unit_type(),
            id: value.id(),
        }
    }
}

impl From<&CompilationInput> for SerializableCompilationInput {
    fn from(value: &CompilationInput) -> Self {
        let id = value.id();
        let CompilationInputData::PackageSourceCode(identity) = *value.data();
        Self {
            data: SerializableCompilationInputData::PackageSourceCode(identity),
            id,
        }
    }
}

impl From<&PackageData> for SerializablePackageData {
    fn from(value: &PackageData) -> Self {
        Self {
            root_path: value.package().root().to_path_buf(),
            deps_realization: value.deps_realization().to_vec(),
            enabled_features: value.enabled_features().clone(),
            identity: value.identity(),
            version: value.package().version(),
        }
    }
}
