// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::collections::BTreeMap;
use std::io::Write;
use std::path::Path;
use std::time::SystemTime;

use serde::{Deserialize, Serialize};
use tracing::debug;

use crate::core::compile::duckc::Duckc;
use crate::core::compile::unit_runner::UnitRunner;
use crate::core::compile::unit_runner::incremental::serializable_types::{
    SerializableBuildMetadata, SerializableUnitGraph,
};
use crate::core::compile::unit_runner::incremental::{IncrementalData, RedGreenData};
use crate::core::identity::Identity;
use crate::util::filesystem::{read_from_path, touch};
use crate::util::hash::sha256_string;
use crate::{QuackResult, QuackResultContext};

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
/// Struct containing information about the current build.
/// This information is stored on the disk, to be used for incremental compilation in the future builds.
pub struct BuildData {
    /// Time of the start of the build.
    build_start: SystemTime,
    /// Time of the end of the build. If yet unknown (the build is ongoing), set to UNIX epoch.
    build_end: SystemTime,
    /// Hash of the version of `duckc` used in the build.
    /// It is important to use the verbose version, so that for example changing LLVM version forces recompilation in the incremental setting.
    duckc_version_hash: String,
    /// Unit graph of the build (in an easily serializable version).
    unit_graph: SerializableUnitGraph,
    /// Hash of the profile of the build.
    profile_hash: String,
    /// Artifacts type (which implementation of [`ArtifactsLayout`](crate::core::compile::artifacts_layout::ArtifactsLayout) this compilation uses).
    artifacts_type: String,
    /// Mapping from packages to the number of Duckling source code files inside them.
    /// This might seem weird, but consult [`red_green_nodes`](super::red_green_nodes) module documentation for explanation.
    /// We use [`BTreeMap`] to make the fingerprints stable.
    number_of_source_files: BTreeMap<Identity, u32>,
    /// Number of Duckling source code files of the standard library, like [`Self::number_of_source_files`].
    /// `None` if they were not counted (fingerprints from before the std unit).
    #[serde(default)]
    number_of_std_source_files: Option<u32>,
    /// Additional build metadata.
    build_metadata: SerializableBuildMetadata,
}

impl BuildData {
    /// Get a [`BuildData`] from [`UnitGraph`] and [`Profile`].
    /// Should be used for getting [`BuildData`] for the current build process.
    /// `number_of_source_files` is empty and should be filled up during local checks for source code inputs.
    pub fn for_current_build(runner: &UnitRunner<'_, '_>) -> QuackResult<Self> {
        let duckc_version = Duckc::get_version(runner.ctx())?;
        let profile_hash = sha256_string(runner.bcx.profile.serialize_raw());
        Ok(Self {
            build_start: SystemTime::now(),
            // Unknown so UNIX epoch.
            build_end: SystemTime::UNIX_EPOCH,
            duckc_version_hash: duckc_version.hash_sha256(),
            unit_graph: SerializableUnitGraph::from_graph(&runner.graph),
            profile_hash,
            artifacts_type: runner.bcx.layout.name().into(),
            number_of_source_files: BTreeMap::new(),
            number_of_std_source_files: None,
            build_metadata: SerializableBuildMetadata::new(runner),
        })
    }

    /// Get a [`BuildData`] from serialized artifacts.
    /// Should be used for getting [`BuildData`] for the previous build process.
    pub(super) fn from_fingerprint(fingerprint: &Path) -> QuackResult<Self> {
        let fingerprint_content = read_from_path(fingerprint).with_context(|| {
            format!(
                "failed to read the previous fingerprint at `{}`",
                fingerprint.display()
            )
        })?;
        let result =
            serde_json::from_slice::<BuildData>(&fingerprint_content).with_context(|| {
                format!(
                    "failed to parse the previous fingerprint at `{}`",
                    fingerprint.display()
                )
            })?;
        result.unit_graph.check_correctness()?;
        Ok(result)
    }

    /// Store a fingerprint with [`BuildData`] on the disk.
    /// Should be called on [`BuildData`] generated for the current build.
    pub(super) fn write_fingerprint(&self, fingerprint: &Path) -> QuackResult<()> {
        let fingerprint_json = serde_json::to_vec(self).unwrap_or_else(|e| {
            panic!("failed to convert fingerprint into a JSON string: {self:#?} {e}")
        });
        let mut file = touch(fingerprint)?;
        file.set_len(0)
            .with_context(|| format!("failed to truncate `{}`", fingerprint.display()))?;
        file.write_all(fingerprint_json.as_slice())
            .with_context(|| format!("failed to write fingerprint to `{}`", fingerprint.display()))
    }

    /// Get [`RedGreenData`] (information about which graph nodes are common and their artifacts can be reused)
    /// generated from the current [`BuildData`] and previous build's [`BuildData`].
    pub fn get_incremental_data(&self, other: Self) -> IncrementalData {
        let red_green_data = if self.has_trivial_changes_invalidating_entire_graph(&other) {
            RedGreenData::default()
        } else {
            self.unit_graph.get_red_green_data(&other.unit_graph)
        };
        IncrementalData::new(
            red_green_data,
            other.build_start,
            other.build_end,
            other.number_of_source_files,
            other.number_of_std_source_files,
        )
    }

    /// Check if there are any trivial changes between `self` and `other`, which disallow reusing
    /// any data.
    fn has_trivial_changes_invalidating_entire_graph(&self, other: &Self) -> bool {
        let profile_changed = self.profile_hash != other.profile_hash;
        let layout_changed = self.artifacts_type != other.artifacts_type;
        let duckc_changed = self.duckc_version_hash != other.duckc_version_hash;
        let metadata_changed = self.build_metadata != other.build_metadata;
        if profile_changed {
            debug!("the profile changed since the previous build");
        }
        if layout_changed {
            debug!(
                "the artifacts layout changed from `{}` to `{}`",
                other.artifacts_type, self.artifacts_type
            );
        }
        if duckc_changed {
            debug!("the `duckc` version changed since the previous build");
        }
        if metadata_changed {
            debug!("build metadata has changed");
        }
        profile_changed || layout_changed || duckc_changed || metadata_changed
    }

    /// Set the timestamp of the end of compilation.
    pub fn set_end_timestamp(&mut self, timestamp: SystemTime) {
        self.build_end = timestamp;
    }

    /// Register that `package` has a given number of source files.
    pub fn add_number_of_source_files(&mut self, package: Identity, number_of_source_files: u32) {
        self.number_of_source_files
            .insert(package, number_of_source_files);
    }

    /// Register that the standard library has a given number of source files.
    pub fn set_number_of_std_source_files(&mut self, number_of_source_files: u32) {
        self.number_of_std_source_files = Some(number_of_source_files);
    }
}
