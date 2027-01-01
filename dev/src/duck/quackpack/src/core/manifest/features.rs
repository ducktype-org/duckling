// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Root package features handling.
use std::collections::{HashMap, HashSet, VecDeque};

use duck_core::error::MessageError;

use crate::core::valid_names::{NameError, validate_name};
use crate::{QuackError, QuackResult, StrId, qp_bail};

/// Name of a feature.
pub type FeatureName = StrId;
/// List of feature names that have been pulled in.
pub type PulledFeatures = HashSet<FeatureName>;

#[derive(Clone, Debug, Default)]
/// Features exposed by a root package we are working on.
pub struct Features(HashMap<FeatureName, Vec<FeatureName>>);

#[derive(Clone, Debug)]
#[cfg_attr(test, derive(PartialEq, Eq))]
pub enum InvalidFeaturesMap {
    InvalidKey {
        key: FeatureName,
        error: NameError,
    },
    UnknownPulledFeature {
        key: FeatureName,
        pulled: FeatureName,
    },
    InvalidPulledFeature {
        key: FeatureName,
        pulled: FeatureName,
        error: NameError,
    },
}

impl InvalidFeaturesMap {
    /// Get the key of the map, for which the error happened.
    pub fn key(&self) -> FeatureName {
        match self {
            Self::InvalidKey { key, error: _ } => *key,
            Self::UnknownPulledFeature { key, pulled: _ } => *key,
            Self::InvalidPulledFeature {
                key,
                pulled: _,
                error: _,
            } => *key,
        }
    }

    /// Generate an appropriate [`QuackError`] from this [`InvalidFeaturesMap`].
    pub fn to_quackerror(self) -> QuackError {
        match self {
            Self::InvalidKey { key, error } => {
                let mut e: QuackError = error.into();
                e.context(MessageError::new(format!("invalid feature name `{key}`")));
                e
            }
            Self::UnknownPulledFeature { key, pulled } => {
                let mut e = QuackError::message(format!(
                    "the feature `{key}` requires a feature `{pulled}` which is not declared"
                ));
                e.add_hint(format!(
                    "every feature needs to pull in some features, try adding \
                    `{pulled}: []` to your manifest"
                ));
                e
            }
            Self::InvalidPulledFeature { key, pulled, error } => {
                let mut e: QuackError = error.into();
                e.context(MessageError::new(format!(
                    "invalid feature name `{pulled}` required by `{key}`"
                )));
                e
            }
        }
    }
}

impl Features {
    /// Create a [`Features`], validating that it is a proper features map.
    pub fn new(
        features: HashMap<FeatureName, Vec<FeatureName>>,
    ) -> Result<Self, InvalidFeaturesMap> {
        Self::valid_feature_names(&features)?;
        Self::pulled_features_exist(&features)?;
        Ok(Self(features))
    }

    fn valid_feature_names(
        features: &HashMap<FeatureName, Vec<FeatureName>>,
    ) -> Result<(), InvalidFeaturesMap> {
        for (key, pulled_features) in features {
            if let Err(e) = validate_name(key) {
                return Err(InvalidFeaturesMap::InvalidKey {
                    key: *key,
                    error: e,
                });
            }
            for feature in pulled_features {
                if let Err(e) = validate_name(feature) {
                    return Err(InvalidFeaturesMap::InvalidPulledFeature {
                        key: *key,
                        pulled: *feature,
                        error: e,
                    });
                }
            }
        }
        Ok(())
    }

    /// Checks, whether `features` is a valid features map (i.e. all values in `Vec`s exist as
    /// keys).
    fn pulled_features_exist(
        features: &HashMap<FeatureName, Vec<FeatureName>>,
    ) -> Result<(), InvalidFeaturesMap> {
        for (feature, pulled_features) in features {
            for pulled_feature in pulled_features {
                if !features.contains_key(pulled_feature) {
                    return Err(InvalidFeaturesMap::UnknownPulledFeature {
                        key: *feature,
                        pulled: *pulled_feature,
                    });
                }
            }
        }
        Ok(())
    }

    /// Check, if a feature exists.
    pub fn has_feature(&self, feature: FeatureName) -> bool {
        self.0.contains_key(&feature)
    }

    /// Expand features by recursively pulling in all dependent features.
    pub fn expand_features(
        &self,
        root_features: impl IntoIterator<Item = FeatureName>,
    ) -> QuackResult<PulledFeatures> {
        let mut visited = HashSet::new();
        let mut current_stack = root_features.into_iter().collect::<VecDeque<_>>();
        while let Some(feature) = current_stack.pop_front() {
            if visited.contains(&feature) {
                continue;
            }
            let Some(pulled_features) = self.0.get(&feature) else {
                qp_bail!("there is no such feature as `{feature}`")
            };
            let to_insert = pulled_features.iter().filter_map(|feature| {
                if visited.contains(feature) {
                    None
                } else {
                    Some(*feature)
                }
            });
            current_stack.extend(to_insert);
            visited.insert(feature);
        }
        Ok(visited)
    }

    /// Get the underlying feature map.
    pub fn all_features(&self) -> &HashMap<FeatureName, Vec<FeatureName>> {
        &self.0
    }
}

impl TryFrom<HashMap<String, Vec<String>>> for Features {
    type Error = InvalidFeaturesMap;

    fn try_from(value: HashMap<String, Vec<String>>) -> Result<Self, Self::Error> {
        Self::new(
            value
                .into_iter()
                .map(|(k, v)| (k.into(), v.into_iter().map(Into::into).collect()))
                .collect(),
        )
    }
}

impl From<Features> for HashMap<String, Vec<String>> {
    fn from(value: Features) -> Self {
        let map = value.0;
        map.into_iter()
            .map(|(k, v)| (k.into(), v.into_iter().map(Into::into).collect()))
            .collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn make_features_map() -> HashMap<FeatureName, Vec<FeatureName>> {
        //         a        d     f
        //        / \        \  /   \
        //       c   b        e      g
        //            \
        //             c
        [
            (
                FeatureName::new("a"),
                vec![FeatureName::new("b"), FeatureName::new("c")],
            ),
            (FeatureName::new("b"), vec![FeatureName::new("c")]),
            (FeatureName::new("c"), vec![]),
            (FeatureName::new("d"), vec![FeatureName::new("e")]),
            (FeatureName::new("e"), vec![]),
            (
                FeatureName::new("f"),
                vec![FeatureName::new("e"), FeatureName::new("g")],
            ),
            (FeatureName::new("g"), vec![]),
        ]
        .into()
    }

    fn unknown_rhs() -> HashMap<FeatureName, Vec<FeatureName>> {
        [(FeatureName::new("a"), vec![FeatureName::new("b")])].into()
    }

    fn invalid_name() -> HashMap<FeatureName, Vec<FeatureName>> {
        [(FeatureName::new("1"), vec![])].into()
    }

    fn invalid_name_in_rhs() -> HashMap<FeatureName, Vec<FeatureName>> {
        [(FeatureName::new("a"), vec![FeatureName::new("1")])].into()
    }

    #[test]
    fn test_valid() {
        let features = Features::new(make_features_map());
        assert!(features.is_ok());
        let features = features.unwrap();
        let mut from_a = features
            .expand_features([FeatureName::new("a")])
            .unwrap()
            .into_iter()
            .collect::<Vec<_>>();
        from_a.sort();
        let mut expected = [
            FeatureName::new("a"),
            FeatureName::new("b"),
            FeatureName::new("c"),
        ];
        expected.sort();
        assert_eq!(from_a, expected);

        let mut from_a_and_b = features
            .expand_features([FeatureName::new("b"), FeatureName::new("a")])
            .unwrap()
            .into_iter()
            .collect::<Vec<_>>();
        from_a_and_b.sort();
        assert_eq!(from_a_and_b, from_a);

        let mut from_d = features
            .expand_features([FeatureName::new("d")])
            .unwrap()
            .into_iter()
            .collect::<Vec<_>>();
        from_d.sort();
        let mut expected = [FeatureName::new("d"), FeatureName::new("e")];
        expected.sort();
        assert_eq!(from_d, expected);

        let mut from_d_and_f = features
            .expand_features([FeatureName::new("d"), FeatureName::new("f")])
            .unwrap()
            .into_iter()
            .collect::<Vec<_>>();
        from_d_and_f.sort();
        let mut expected = [
            FeatureName::new("d"),
            FeatureName::new("e"),
            FeatureName::new("f"),
            FeatureName::new("g"),
        ];
        expected.sort();
        assert_eq!(from_d_and_f, expected);

        assert_eq!(
            features
                .expand_features([FeatureName::new("c")])
                .unwrap()
                .into_iter()
                .collect::<Vec<_>>(),
            [FeatureName::new("c")]
        );
    }

    #[test]
    fn no_features() {
        let features = Features::new(HashMap::new()).unwrap();
        assert_eq!(
            features
                .expand_features([FeatureName::new("foo")])
                .unwrap_err()
                .display()
                .to_string(),
            "there is no such feature as `foo`"
        );
    }

    #[test]
    fn error_on_invalid_name() {
        assert_eq!(
            Features::new(invalid_name()).unwrap_err(),
            InvalidFeaturesMap::InvalidKey {
                key: "1".into(),
                error: NameError::StartsWithIllegalCharacter {
                    name: "1".into(),
                    char: '1'
                }
            }
        )
    }

    #[test]
    fn error_on_invalid_rhs() {
        assert_eq!(
            Features::new(invalid_name_in_rhs()).unwrap_err(),
            InvalidFeaturesMap::InvalidPulledFeature {
                key: "a".into(),
                pulled: "1".into(),
                error: NameError::StartsWithIllegalCharacter {
                    name: "1".into(),
                    char: '1'
                }
            }
        )
    }

    #[test]
    fn error_on_unknown_rhs() {
        assert_eq!(
            Features::new(unknown_rhs()).unwrap_err(),
            InvalidFeaturesMap::UnknownPulledFeature {
                key: "a".into(),
                pulled: "b".into()
            }
        );
    }
}
