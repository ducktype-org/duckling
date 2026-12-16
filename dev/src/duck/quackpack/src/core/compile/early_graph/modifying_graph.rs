// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Helpers for modifying an existing [`EarlyGraph`] (and its members).

use std::collections::VecDeque;

use tracing::{debug, instrument, trace};

use super::{DependencyGraph, EarlyGraph, HashMap, HashSet, PackagesSet, QuackResult};
use crate::core::FeatureName;
use crate::core::compile::{BuildIntent, missing_depenendcy_in_manifest};
use crate::util::extend::QpExtend;

impl DependencyGraph {
    /// Same as [`EarlyGraph::remove_disabled_dependencies`].
    fn remove_disabled_dependencies(&mut self, packages: &PackagesSet, intent: BuildIntent) {
        let mut enabled_deps = HashSet::from([self.root]);
        for (k, v) in self.graph.iter_mut() {
            let mut to_remove = HashSet::new();
            let this = packages.package(k);
            for (ename, dep) in &v.dependencies {
                let dep_in_manifest = this
                    .package()
                    .manifest()
                    .dependencies()
                    .get_by_effective_name(*ename)
                    .unwrap_or_else(|| {
                        missing_depenendcy_in_manifest(&this.package().name(), ename, this)
                    });

                let is_enabled = intent.enables_kind_for_compilation(dep_in_manifest.kind())
                    && dep_in_manifest.is_enabled_for(this.enabled_features());
                trace!(
                    %k,
                    features = ?this.enabled_features(),
                    %dep,
                    dep_enabled = %is_enabled,
                );
                if !is_enabled {
                    debug!("dependency `{dep}` of `{k}` is disabled");
                    to_remove.insert(*dep);
                } else {
                    enabled_deps.insert(*dep);
                }
            }
            v.dependencies.retain(|(_, dep)| !to_remove.contains(dep));
        }
        self.graph.retain(|dep, _| enabled_deps.contains(dep));
    }

    /// Remove unreachable dependencies.
    ///
    /// When removing disabled dependencies, we might leave some unreachable ones. Get rid of them too.
    fn remove_unreachable_dependencies(&mut self) {
        let mut reachable_deps = HashSet::new();
        let mut bfs_stack = VecDeque::from([self.root]);
        while let Some(current) = bfs_stack.pop_front() {
            let inserted_new_node = reachable_deps.insert(current);
            if !inserted_new_node {
                continue;
            }
            let deps = self.dependencies_for_package(&current).dependencies();
            bfs_stack.extend(deps.iter().map(|(_, id)| id));
        }
        self.graph.retain(|dep, _| {
            if reachable_deps.contains(dep) {
                return true;
            }
            debug!("removing `{dep}` from the graph, as it is unreachable");
            false
        });
    }
}

impl EarlyGraph {
    /// Recursively populate enabled features, starting from the root of the graph.
    #[instrument(skip_all)]
    pub(super) fn populate_features(
        &mut self,
        root_features: &[FeatureName],
        intent: BuildIntent,
    ) -> QuackResult<()> {
        let root_package = self.package_mut(&self.graph.root());
        let root_features =
            root_package.features_that_would_be_added(root_features.iter().copied())?;
        debug!(?root_features, "starting to expand features");
        let mut added_features = HashMap::from([(self.graph.root, root_features)]);
        let mut enabled_deps = HashSet::from([self.graph.root]);
        let mut stack = VecDeque::from([self.graph().root]);

        // This is an iterative DFS.
        // For a given current package `current`, we iterate over its dependencies.
        // For each one we check whether the current features of `current` force some new features.
        // If so, we add that dependency to the stack.
        while let Some(current) = stack.pop_back() {
            let this = self.packages.package(&current);
            let node = self
                .graph
                .graph
                .get(&current)
                .expect("we've verified that there are dependencies");
            for (ename, dep) in &node.dependencies {
                let this_features = added_features.entry(current).or_default();
                let (enabled_features, is_enabled) = {
                    let entry_in_dep_manifest = this
                        .package()
                        .manifest()
                        .dependencies()
                        .get_by_effective_name(*ename)
                        .unwrap_or_else(|| {
                            missing_depenendcy_in_manifest(&this.package().name(), ename, this)
                        });
                    (
                        entry_in_dep_manifest.enabled_features(this_features),
                        intent.enables_kind_for_compilation(entry_in_dep_manifest.kind())
                            && entry_in_dep_manifest.is_enabled_for(this_features),
                    )
                };
                let became_available = if is_enabled {
                    enabled_deps.insert(*dep)
                } else {
                    false
                };
                trace!(node = %dep, features = ?enabled_features, was_enabled = %is_enabled, %became_available, "adding features to node");
                // We shouldn't modify feature flags of disabled dependencies.
                if !is_enabled {
                    continue;
                }

                let entry = self.packages.package(dep);
                let expanded_features = entry.features_that_would_be_added(enabled_features)?;
                let dep_features = added_features.entry(*dep).or_default();
                let new_features_count = dep_features.extend_and_get_diff_size(expanded_features);
                // We should visit dependency if it is enabled and either of two things have happened:
                // * it just became enabled or,
                // * its feature flags have changed.
                let should_visit = became_available || new_features_count > 0;
                if should_visit {
                    stack.push_back(*dep);
                }
            }
        }

        for (id, pkg) in self.packages.inner.iter_mut() {
            let features = added_features.entry(*id).or_default();
            pkg.add_new_features(features.iter().copied())?;
        }
        Ok(())
    }

    /// Removes disabled dependency from the graph.
    ///
    /// This method should be called __after__ [`populate_features`](Self::populate_features).
    #[instrument(skip_all)]
    pub(super) fn remove_disabled_dependencies(&mut self, intent: BuildIntent) {
        self.graph
            .remove_disabled_dependencies(&self.packages, intent);
        self.graph.remove_unreachable_dependencies();
        // Also clear identity cache.
        self.packages.inner.retain(|dep, _| {
            if self.graph.graph.contains_key(dep) {
                return true;
            }
            trace!(
                ?dep,
                "removing from the `PackagesSet`, as it is unreachable or disabled"
            );
            false
        });
    }
}
