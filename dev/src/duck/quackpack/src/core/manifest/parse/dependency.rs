// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Parsing of the {dev-,}dependencies fields in a manifest.
use tracing::trace;

use super::{ParseMode, ScopeGuard, source};
use crate::core::lints::warnings::Warnings;
use crate::core::valid_names::{validate_dependency_name, validate_feature_name};
use crate::core::{Conditions, Dependency, DependencyFeature, DependencyKind};
use crate::schemas::OneEntryMap;
use crate::schemas::manifest::{
    Dependencies as DependenciesSchema, Dependency as DependencySchema,
    DependencyCondition as ConditionSchema, DependencyFeature as FeatureSchema, DependencySource,
};
use crate::{DuckContext, QuackResult, QuackResultContext, StrId};

/// Parse [`Dependency`]ies from the [`DependenciesSchema`], and append them into a vector.
///
/// It is a role of a caller to make sure that [`DependenciesSchema`] matches [`DependencyKind`].
pub(crate) fn parse(
    schema: Option<&DependenciesSchema>,
    mode: ParseMode<'_>,
    kind: DependencyKind,
    dependencies: &mut Vec<Dependency>,
    warnings: &mut Warnings,
    ctx: &DuckContext,
    mut scope: ScopeGuard<'_>,
) -> QuackResult<()> {
    let Some(schema) = schema else {
        return Ok(());
    };
    for (ename, dep_schema) in schema {
        let guard = scope.push(ename.into());
        dependencies.push(parse_single_dependency(
            ename.into(),
            dep_schema,
            mode,
            kind,
            warnings,
            ctx,
            guard,
        )?);
    }
    Ok(())
}

/// Parse single [`Dependency`] from its [`DependencySchema`].
fn parse_single_dependency(
    effective_name: StrId,
    schema: &DependencySchema,
    mode: ParseMode<'_>,
    kind: DependencyKind,
    warnings: &mut Warnings,
    ctx: &DuckContext,
    mut scope: ScopeGuard<'_>,
) -> QuackResult<Dependency> {
    trace!(?schema, "parsing the dependency `{effective_name}`");
    let name = parse_name(schema).unwrap_or(effective_name);
    let alias = if name == effective_name {
        None
    } else {
        Some(effective_name)
    };
    validate_dependency_name(&name)
        .with_context(|| {
            if alias.is_none() {
                format!("{kind}dependency `{effective_name}` has an invalid name")
            } else {
                format!("{kind}dependency `{effective_name}` points to a package `{name}` with an invalid name")
            }
        })
        .with_context(|| scope.make_context_string())?;
    if let Some(alias) = alias {
        validate_dependency_name(&alias)
            .with_context(|| format!("{kind}dependency `{alias}` has an invalid alias"))
            .with_context(|| scope.make_context_string())?;
    }
    let guard = scope.push("source".into());
    let source = source::parse(schema, mode, warnings, ctx, guard)?;

    let versions = schema
        .version
        .as_ref()
        .map(|ored| ored.0.clone())
        .unwrap_or_default();

    let guard = scope.push("features".into());
    let features = parse_features(schema.features.as_ref(), guard)?;
    let pinned = schema.pinned.unwrap_or(false);
    let name = parse_name(schema).unwrap_or(effective_name);

    let conditions = schema.conditions.as_ref().map(parse_conditions);
    Dependency::new(
        name, versions, source, features, pinned, conditions, alias, kind,
    )
    .with_context(|| scope.make_context_string())
}

/// Parse dependency's features
fn parse_features(
    schema: Option<&Vec<FeatureSchema>>,
    mut scope: ScopeGuard<'_>,
) -> QuackResult<Vec<DependencyFeature>> {
    let Some(schema) = schema else {
        return Ok(vec![]);
    };
    let validate_feature_name = |name: &str, scope: &mut ScopeGuard<'_>, i: usize| {
        let guard = scope.push(i.to_string());
        validate_feature_name(name)
            .with_context(|| format!("invalid feature name `{name}`"))
            .with_context(|| guard.make_context_string())
    };
    let mut result = vec![];
    for (i, feature) in schema.iter().enumerate() {
        trace!(?feature, "parsing a feature");
        match feature {
            FeatureSchema::Simple(name) => {
                validate_feature_name(name.as_str(), &mut scope, i)?;
                result.push(DependencyFeature::new(name.into(), None));
            }
            FeatureSchema::Detailed(detailed_feature) => {
                let OneEntryMap {
                    key: ref name,
                    value: ref conditions,
                } = detailed_feature.0;
                validate_feature_name(name.as_str(), &mut scope, i)?;
                result.push(DependencyFeature::new(
                    name.into(),
                    Some(parse_conditions(conditions)),
                ));
            }
        }
    }
    Ok(result)
}

/// Parse [`Conditions`] from [`ConditionSchema`]
fn parse_conditions(schema: &ConditionSchema) -> Conditions {
    Conditions::new(
        schema
            .package_features
            .as_ref()
            .map(|vec| vec_string_to_vec_str_id(vec)),
    )
}

/// Helper for transforming slice of `&T: Into<StrId>` into `Vec<StrId>`
fn vec_string_to_vec_str_id<T>(input: &[T]) -> Vec<StrId>
where
    for<'a> &'a T: Into<StrId>,
{
    input.iter().map(<&T>::into).collect()
}

/// Parse the real name specified by the dependency.
fn parse_name(schema: &DependencySchema) -> Option<StrId> {
    match schema.source.as_ref() {
        Some(DependencySource::Detailed(detailed)) => detailed.name.as_ref().map(<&String>::into),
        _ => None,
    }
}
