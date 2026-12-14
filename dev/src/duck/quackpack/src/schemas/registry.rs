// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Schemas used when communicating with a registry.
use std::collections::HashMap;
use std::path::PathBuf;

use serde::{Deserialize, Serialize};

use crate::core::Version;
use crate::schemas::OneEntryMap;

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case")]
/// Registry manifest schema.
pub struct Manifest {
    /// Package's metadata.
    pub metadata: Metadata,
    /// All direct package's dependencies.
    pub dependencies: Dependencies,
    /// Package's features.
    pub features: HashMap<String, Vec<String>>,
    /// Package's profiles.
    pub profiles: HashMap<String, Profile>,
}

#[derive(Clone, Debug, Default, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(transparent)]
/// Registry dependencies schema.
pub struct Dependencies(pub Vec<Dependency>);

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case")]
/// Registry metadata schema.
pub struct Metadata {
    /// Version of the package.
    pub version: Version,
    /// Package's authors.
    pub authors: Vec<String>,
    /// Package's license.
    pub license: String,
    /// Package's name.
    pub name: String,
    /// Package's description.
    pub description: String,
    /// Names of the external libraries this package links against.
    #[serde(default)]
    pub external_libs: Vec<String>,
    /// Directories searched for [`Metadata::external_libs`], relative to the package's root.
    #[serde(default)]
    pub external_lib_paths: Vec<PathBuf>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case")]
/// Single dependency of a package.
pub struct Dependency {
    /// Name of the dependency.
    pub name: String,
    /// Possible versions of the dependency.
    pub version: Vec<Version>,
    /// Source of the dependency.
    pub source: DependencySource,
    /// Type of this dependency.
    pub kind: DependencyKind,
    /// Dependency's features.
    pub features: Vec<DependencyFeature>,
    /// Is this dependency pinned to a specific version.
    pub pinned: bool,
    /// Conditions required for enabling this dependency.
    pub conditions: DependencyCondition,
    /// Whether it's aliased.
    pub alias: Option<String>,
}

#[derive(Debug, Clone, Copy, Eq, PartialEq, Ord, PartialOrd, Hash, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
/// A [`Dependency`] kind.
pub enum DependencyKind {
    /// A normal dependency, comes from `dependencies:` map.
    Normal,
    /// A dev dependency, comes from `dev-dependencies:` map.
    Dev,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case")]
/// Source of the dependency.
pub struct DependencySource {
    /// Python-compatibility artefact.
    pub inner: SourceInner,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case", tag = "type")]
/// Actual source of the dependency.
pub enum SourceInner {
    /// A registry dependency...
    #[serde(rename_all = "kebab-case")]
    Registry {
        /// ...from this url.
        registry_url: String,
    },
    /// A git dependency.
    #[serde(rename_all = "kebab-case")]
    Git {
        /// Url to a git repository.
        git_url: String,
        /// Specified commit.
        commit: Option<String>,
        /// Specified tag.
        tag: Option<String>,
        /// Specified branch.
        branch: Option<String>,
    },
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(untagged, rename_all = "kebab-case")]
/// A dependency feature.
pub enum DependencyFeature {
    /// Just a feature, without conditions.
    Simple(String),
    /// Single feature + its conditions.
    Detailed(OneEntryMap<String, DependencyCondition>),
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case")]
/// A single compilation profile.
pub struct Profile {
    /// Optimization level.
    pub opt_level: Option<OptLevel>,
    /// Whether should we emit DVM bytecode.
    pub dvm_bytecode: Option<bool>,
    /// Whether to use incremental compilation.
    pub incremental: Option<bool>,
    /// Whether to link C STD.
    pub c_std: Option<bool>,
    /// Whether this profile inherits other profile.
    pub inherits: Option<String>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case")]
/// Duckc optimization level.
pub enum OptLevel {
    Zero,
    One,
    Two,
    Three,
    S,
    Z,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[cfg_attr(test, derive(Eq, PartialEq))]
#[serde(rename_all = "kebab-case")]
/// Conditions of a dependency.
pub struct DependencyCondition {
    /// Required root package features.
    pub package_features: Option<Vec<String>>,
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A manifest as a registry sends it, with every kind of source, feature and profile.
    const MANIFEST_JSON: &str = r#"{
    "metadata": {
        "authors": ["Me"],
        "version": "1.2.3",
        "name": "quackpack",
        "license": "GPS",
        "description": "",
        "external-libs": ["m"]
    },
    "dependencies": [
        {
            "name": "pkg1",
            "version": ["2.3.4", "2.3.5"],
            "source": {
                "inner": {
                    "type": "registry",
                    "registry-url": "https://localhost:9001"
                }
            },
            "kind": "normal",
            "features": ["simple", {"detailed": {"package-features": ["foo"]}}],
            "pinned": false,
            "conditions": {
                "package-features": []
            }
        },
        {
            "name": "pkg2",
            "version": ["1.0.0"],
            "source": {
                "inner": {
                    "type": "git",
                    "git-url": "https://localhost/pkg2.git",
                    "commit": null,
                    "tag": "v1.0.0",
                    "branch": null
                }
            },
            "kind": "dev",
            "features": [],
            "pinned": true,
            "conditions": {
                "package-features": null
            },
            "alias": "renamed"
        }
    ],
    "features": {"foo": ["bar"], "bar": []},
    "profiles": {
      "dev": {
        "opt-level": "zero"
      },
      "foo": {
        "opt-level": "s",
        "inherits": "dev"
      }
    }
}"#;

    fn sample_manifest() -> Manifest {
        serde_json::from_str(MANIFEST_JSON).expect("statically known json")
    }

    #[test]
    fn deserializes_metadata() {
        let metadata = sample_manifest().metadata;
        assert_eq!(metadata.name, "quackpack");
        assert_eq!(metadata.version, Version::new(1, 2, 3));
        assert_eq!(metadata.authors, ["Me"]);
        assert_eq!(metadata.external_libs, ["m"]);
        assert_eq!(metadata.external_lib_paths, Vec::<PathBuf>::new());
    }

    #[test]
    fn deserializes_dependencies() {
        let Dependencies(dependencies) = sample_manifest().dependencies;
        let [registry_dep, git_dep] = dependencies.as_slice() else {
            panic!("expected two dependencies, got {dependencies:?}");
        };

        assert_eq!(registry_dep.name, "pkg1");
        assert_eq!(
            registry_dep.version,
            [Version::new(2, 3, 4), Version::new(2, 3, 5)]
        );
        assert_eq!(
            registry_dep.source.inner,
            SourceInner::Registry {
                registry_url: "https://localhost:9001".into()
            }
        );
        assert_eq!(registry_dep.kind, DependencyKind::Normal);
        assert_eq!(
            registry_dep.features,
            [
                DependencyFeature::Simple("simple".into()),
                DependencyFeature::Detailed(OneEntryMap {
                    key: "detailed".into(),
                    value: DependencyCondition {
                        package_features: Some(vec!["foo".into()]),
                    },
                }),
            ]
        );
        assert!(!registry_dep.pinned);
        assert_eq!(registry_dep.conditions.package_features, Some(vec![]));
        assert_eq!(registry_dep.alias, None);

        assert_eq!(git_dep.name, "pkg2");
        assert_eq!(
            git_dep.source.inner,
            SourceInner::Git {
                git_url: "https://localhost/pkg2.git".into(),
                commit: None,
                tag: Some("v1.0.0".into()),
                branch: None,
            }
        );
        assert_eq!(git_dep.kind, DependencyKind::Dev);
        assert!(git_dep.pinned);
        assert_eq!(git_dep.conditions.package_features, None);
        assert_eq!(git_dep.alias.as_deref(), Some("renamed"));
    }

    #[test]
    fn deserializes_features_and_profiles() {
        let manifest = sample_manifest();
        assert_eq!(manifest.features["foo"], ["bar"]);
        assert_eq!(manifest.features["bar"], Vec::<String>::new());

        let foo_profile = &manifest.profiles["foo"];
        assert_eq!(foo_profile.opt_level, Some(OptLevel::S));
        assert_eq!(foo_profile.inherits.as_deref(), Some("dev"));

        let dev_profile = &manifest.profiles["dev"];
        assert_eq!(dev_profile.opt_level, Some(OptLevel::Zero));
        assert_eq!(dev_profile.inherits, None);
    }

    #[test]
    fn serialization_round_trips() {
        let manifest = sample_manifest();
        let json = serde_json::to_string(&manifest).unwrap();
        let deserialized: Manifest = serde_json::from_str(&json).unwrap();
        assert_eq!(deserialized, manifest);
    }
}
