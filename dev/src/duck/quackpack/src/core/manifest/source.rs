// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Dependencies' sources and interning.
use std::fmt;
use std::path::Path;

use serde::{Deserialize, Serialize};
use url::Url;

use crate::core::full_identity::{FullKind, FullOrigin};
use crate::schemas::registry;
use crate::util::hash::short_hash_string;
use crate::util::interning::InternedUrl;
use crate::util::is_local_file::IsLocalFile;
use crate::util::to_url::ToUrl;
use crate::{QuackError, QuackResult, StrId, qp_bail};

#[derive(Debug, Clone, Copy, Eq, PartialEq, Hash, Serialize, Deserialize)]
pub enum SourceKind {
    Registry,
    Local,
    Git(GitReference),
}

impl SourceKind {
    /// Returns `true` if this [`SourceKind`] is [`SourceKind::Registry`].
    pub fn is_registry(self) -> bool {
        matches!(self, SourceKind::Registry)
    }

    /// Returns `true` if this [`SourceKind`] is [`SourceKind::Local`].
    pub fn is_local(self) -> bool {
        matches!(self, SourceKind::Local)
    }

    /// Returns `true` if this [`SourceKind`] is [`SourceKind::Git`].
    pub fn is_git(self) -> bool {
        matches!(self, SourceKind::Git(..))
    }

    /// Get [`GitReference`] held by this [`SourceKind`].
    pub fn maybe_reference(self) -> Option<GitReference> {
        if let SourceKind::Git(reference) = self {
            Some(reference)
        } else {
            None
        }
    }
}

#[derive(Debug, Clone, Copy, Eq, PartialEq, Hash, Serialize, Deserialize)]
pub struct Source {
    kind: SourceKind,
    url: InternedUrl,
}

impl Source {
    /// Create a new [`Source`].
    fn new(url: InternedUrl, kind: SourceKind) -> Self {
        // kind = local => url.is_local_file
        debug_assert!(
            url.is_local_file() || !kind.is_local(),
            "kind=`local` should have `file://`; has kind=`{kind:?}` and url=`{url}`"
        );
        Self { url, kind }
    }

    /// Create a new [`Source`] for a registry.
    pub fn for_registry(url: impl Into<InternedUrl>) -> Self {
        Self::new(url.into(), SourceKind::Registry)
    }

    /// Create a new [`Source`] for a git with a reference.
    pub fn for_git(url: impl Into<InternedUrl>, reference: GitReference) -> Self {
        Self::new(url.into(), SourceKind::Git(reference))
    }

    /// Create a new [`Source`] for a local package.
    pub fn for_local(root: &Path) -> QuackResult<Self> {
        let url = root.to_url()?;
        Ok(Self::new(url.into(), SourceKind::Local))
    }

    /// Create a new [`Source`] for a local package, but the path to the package is a url.
    pub fn for_local_with_url(root: impl Into<InternedUrl>) -> Self {
        Self::new(root.into(), SourceKind::Local)
    }

    /// Get an [`InternedUrl`] of this [`Source`].
    pub fn url(self) -> InternedUrl {
        self.url
    }

    /// Get a [`SourceKind`] of this [`Source`].
    pub fn kind(self) -> SourceKind {
        self.kind
    }

    /// Helper for `source.kind().is_registry()`.
    pub fn is_registry(self) -> bool {
        self.kind.is_registry()
    }

    /// Helper for `source.kind().is_git()`.
    pub fn is_git(self) -> bool {
        self.kind.is_git()
    }

    /// Helper for `source.kind().is_local()`.
    pub fn is_local(self) -> bool {
        self.kind.is_local()
    }

    /// Helper for `source.kind().maybe_reference()`.
    pub fn maybe_reference(self) -> Option<GitReference> {
        self.kind.maybe_reference()
    }

    /// Creates a [`Source`] which could correspond to the given [`FullOrigin`].
    /// Used for generating mapping Source -> FullOrigin for packages from the previous freeze.
    /// Note that this mapping is many-to-one.
    pub fn canonical_source_for_origin(origin: FullOrigin) -> Self {
        match origin.kind() {
            FullKind::Registry => Self::for_registry(origin.url()),
            FullKind::Git { commit } => Self::for_git(origin.url(), GitReference::Rev(commit)),
            FullKind::Local => Self::for_local_with_url(origin.url()),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
/// A type-safe approach for specifying a git reference.
pub enum GitReference {
    /// The default branch.
    Default,
    /// A specific tag.
    Tag(StrId),
    /// A specific branch.
    Branch(StrId),
    /// Other.
    Rev(StrId),
}

impl GitReference {
    /// Helper around `matches!(self, GitReference::Default)`.
    pub fn is_default(self) -> bool {
        matches!(self, GitReference::Default)
    }

    /// Helper around `matches!(self, GitReference::Tag(..))`.
    pub fn is_tag(self) -> bool {
        matches!(self, GitReference::Tag(..))
    }

    /// Helper around `matches!(self, GitReference::Branch(..))`.
    pub fn is_branch(self) -> bool {
        matches!(self, GitReference::Branch(..))
    }

    /// Helper around `matches!(self, GitReference::Rev(..))`.
    pub fn is_rev(self) -> bool {
        matches!(self, GitReference::Rev(..))
    }
}

impl fmt::Display for GitReference {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Default => f.write_str("default branch"),
            Self::Tag(tag) => write!(f, "tag `{tag}`"),
            Self::Branch(branch) => write!(f, "branch `{branch}`"),
            Self::Rev(rev) => write!(f, "revision `{rev}`"),
        }
    }
}

impl TryFrom<registry::DependencySource> for Source {
    type Error = QuackError;

    fn try_from(value: registry::DependencySource) -> Result<Self, Self::Error> {
        let tmp = match value.inner {
            registry::SourceInner::Registry { registry_url } => {
                let url = registry_url.as_str().to_url()?;
                Self::for_registry(url)
            }
            registry::SourceInner::Git {
                git_url,
                commit,
                tag,
                branch,
            } => {
                let url = git_url.as_str().to_url()?;
                let reference = match (tag, branch, commit) {
                    (None, None, None) => GitReference::Default,
                    (None, Some(branch), None) => GitReference::Branch(branch.into()),
                    (Some(tag), None, None) => GitReference::Tag(tag.into()),
                    (None, None, Some(commit)) => GitReference::Rev(commit.into()),
                    _ => {
                        qp_bail!("only one of `branch`, `tag`, or `commit` can be specified")
                    }
                };
                Self::for_git(url, reference)
            }
        };
        Ok(tmp)
    }
}

impl TryFrom<Source> for registry::DependencySource {
    type Error = QuackError;
    fn try_from(value: Source) -> Result<Self, Self::Error> {
        let kind = value.kind;
        let url = value.url;
        let inner = match kind {
            SourceKind::Registry => registry::SourceInner::Registry {
                registry_url: url.to_string(),
            },
            SourceKind::Local => qp_bail!("publishing of local dependencies is not yet supported"),
            SourceKind::Git(reference) => {
                let (tag, branch, commit) = match reference {
                    GitReference::Default => (None, None, None),
                    GitReference::Tag(tag) => (Some(tag.into()), None, None),
                    GitReference::Branch(branch) => (None, Some(branch.into()), None),
                    GitReference::Rev(commit) => (None, None, Some(commit.into())),
                };
                registry::SourceInner::Git {
                    git_url: url.to_string(),
                    commit,
                    tag,
                    branch,
                }
            }
        };
        Ok(Self { inner })
    }
}

impl fmt::Display for Source {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let url = self.url;
        match self.kind {
            SourceKind::Registry => write!(f, "registry+{url}"),
            SourceKind::Local => write!(f, "local+{url}"),
            SourceKind::Git(git_reference) => match git_reference {
                GitReference::Default => write!(f, "git+{url}"),
                GitReference::Tag(tag) => write!(f, "git+tag:{tag}+{url}"),
                GitReference::Branch(branch) => write!(f, "git+branch:{branch}+{url}"),
                GitReference::Rev(rev) => write!(f, "git+sha:{rev}+{url}"),
            },
        }
    }
}

/// Get a short unique name for host using `url`.
pub fn short_name_for_host(url: &Url) -> String {
    let host = url.host_str().unwrap_or("unknown-host");
    let hash = short_hash_string(url.as_str());
    format!("{host}-{hash}")
}
