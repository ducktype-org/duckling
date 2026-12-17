// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Managing all dependencies of the root package.
use std::collections::HashMap;

use duck_core::qp_err;

use super::{DependencyKind, Selector};
use crate::core::Dependency;
use crate::core::identity::Identity;
use crate::schemas::registry;
use crate::{QuackError, QuackResult, StrId, qp_bail};

#[derive(Clone, Debug)]
/// Map of all of the dependencies.
/// Note that it has invariant, that `self.get(name).source().manifest_name() == name`
pub struct Dependencies(Vec<Dependency>);

impl Dependencies {
    /// Create a new [`Dependencies`].
    pub fn new(dependencies: Vec<Dependency>) -> QuackResult<Self> {
        Self::bail_if_has_duplicated_names(&dependencies)?;
        Self::bail_if_has_duplicated_identities(&dependencies)?;
        Ok(Self(dependencies))
    }

    /// Bail, if some dependencies have the same effective name.
    /// Effective name is how source code accesses the package, so having duplicates would make code ambiguous.
    fn bail_if_has_duplicated_names(deps: &[Dependency]) -> QuackResult<()> {
        let mut seen_enames = HashMap::new();
        for dep in deps {
            let key = dep.normalised_effective_name();
            let maybe_overriden_dep = seen_enames.insert(key, dep);
            if let Some(overriden_dep) = maybe_overriden_dep {
                return Err(error_for_same_normalised_enames(dep, overriden_dep));
            }
        }
        Ok(())
    }

    /// Bail, if some dependencies specify packages with same [`identities`](crate::core::identity::Identity).
    /// Observe that this prohibits having two versions of the same package as dependencies.
    /// Note:
    /// -----
    /// [`Identity`] contains the name, so the user _can_ add dependencies for the same git or local package
    /// and not trigger the error here, but at least one of those entries will have not matching name,
    /// triggering error during [`gathering`](crate::core::solver::gathering).
    fn bail_if_has_duplicated_identities(deps: &[Dependency]) -> QuackResult<()> {
        let mut dependencies_ids: HashMap<Identity, &Dependency> = HashMap::new();
        for dep in deps {
            let identity = dep.identity();
            if let Some(other_dep) = dependencies_ids.get(&identity) {
                qp_bail!(
                    "{}dependency `{}` has the same source as {}dependency `{}`",
                    dep.kind(),
                    dep.diagnostic_name(),
                    other_dep.kind(),
                    other_dep.diagnostic_name()
                );
            } else {
                dependencies_ids.insert(identity, dep);
            }
        }
        Ok(())
    }

    /// Check if a dependency exists by a name.
    pub fn has_by_name(&self, name: StrId) -> bool {
        self.get_by_name(name).is_some()
    }

    /// Get a dependency by a name.
    pub fn get_by_name(&self, name: StrId) -> Option<&Dependency> {
        self.select(&Selector::Name(name)).next()
    }

    /// Check if a dependency exists by an alias.
    pub fn has_by_alias(&self, name: StrId) -> bool {
        self.get_by_alias(name).is_some()
    }

    /// Get a dependency by an alias.
    pub fn get_by_alias(&self, name: StrId) -> Option<&Dependency> {
        self.select(&Selector::Alias(name)).next()
    }

    /// Check if a dependency exists by an effective name.
    pub fn has_by_effective_name(&self, ename: StrId) -> bool {
        self.get_by_effective_name(ename).is_some()
    }

    /// Get a dependency by a compilation name.
    pub fn get_by_effective_name(&self, ename: StrId) -> Option<&Dependency> {
        self.select(&Selector::EffectiveName(ename)).next()
    }

    /// Get a dependency by a given [`Selector`].
    pub fn select(&self, selector: &Selector) -> impl Iterator<Item = &Dependency> {
        self.0.iter().filter(|dep| selector.selects(dep))
    }

    /// Get a dependency by a given [`Selector`].
    pub fn has_by_selector(&self, selector: &Selector) -> bool {
        self.select(selector).next().is_some()
    }

    /// Filter by [`DependencyKind`].
    pub fn filter_by_kind(&self, kind: DependencyKind) -> impl Iterator<Item = &Dependency> {
        let selector = Selector::Kind(kind);
        self.0.iter().filter(move |dep| selector.selects(dep))
    }

    /// Get an iterator over all dependencies.
    pub fn all_dependencies(&self) -> &[Dependency] {
        &self.0
    }

    /// Get a mutable iterator over all dependencies.
    pub fn all_dependencies_mut(&mut self) -> &mut Vec<Dependency> {
        &mut self.0
    }
}

impl TryFrom<registry::Dependencies> for Dependencies {
    type Error = QuackError;

    fn try_from(value: registry::Dependencies) -> Result<Self, Self::Error> {
        let deps = value
            .0
            .into_iter()
            .map(Dependency::try_from)
            .collect::<Result<_, _>>()?;
        Self::new(deps)
    }
}

impl TryFrom<Dependencies> for registry::Dependencies {
    type Error = QuackError;

    fn try_from(value: Dependencies) -> Result<Self, Self::Error> {
        value
            .0
            .into_iter()
            .map(TryInto::try_into)
            .collect::<Result<_, _>>()
            .map(registry::Dependencies)
    }
}

/// Create a [`QuackError`] when `a` and `b` have the same
/// [`Dependency::normalised_effective_name`].
fn error_for_same_normalised_enames(a: &Dependency, b: &Dependency) -> QuackError {
    // “Common” case, i.e. same dep but in two tables, or conflicting aliases.
    if a.effective_name() == b.effective_name() {
        return qp_err!(
            "{kind}dependency `{name}` has the same name as a different {other_kind}dependency",
            kind = a.kind(),
            name = a.diagnostic_name(),
            other_kind = b.kind(),
        );
    }
    let mut err = qp_err!(
        "{kind}dependency `{name}` has the same import name as a {overriden_kind}dependency `{other_name}`",
        kind = a.kind(),
        name = a.diagnostic_name(),
        overriden_kind = b.kind(),
        other_name = b.diagnostic_name(),
    );
    err.add_note(format!(
        "import name of both dependencies is `{}`",
        a.normalised_effective_name()
    ));
    err
}
