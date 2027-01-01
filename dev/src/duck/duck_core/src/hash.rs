// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Our implementation(s) of various hash functions.

use sha2::{Digest, Sha256};

/// Default length for a short hash.
pub const DEFAULT_SHORT_HASH_BYTE_LENGTH: usize = 8;

/// Calculate SHA-256 hash and return it as an array of bytes.
pub fn sha256_bytes<H: AsRef<[u8]>>(data: H) -> [u8; 32] {
    let mut hasher = Sha256Hasher::new(None);
    hasher.update(data);
    hasher.into_bytes()
}

/// Helper for [`sha256_bytes`], but returns a hex encoded string.
pub fn sha256_string<H: AsRef<[u8]>>(data: H) -> String {
    let mut hasher = Sha256Hasher::new(None);
    hasher.update(data);
    hasher.into_string()
}

/// Create a short hash of data.
pub fn short_hash<H: AsRef<[u8]>>(data: H) -> [u8; DEFAULT_SHORT_HASH_BYTE_LENGTH] {
    const {
        assert!(DEFAULT_SHORT_HASH_BYTE_LENGTH <= 32);
    }
    let hash = sha256_bytes(data);
    hash[..DEFAULT_SHORT_HASH_BYTE_LENGTH].try_into().unwrap()
}

/// Create a short hash of data, encoded as a hex string.
pub fn short_hash_string<H: AsRef<[u8]>>(data: H) -> String {
    let hash = short_hash(data);
    crate::strings::hex::encode(hash)
}

/// Struct for hashing long series of words.
pub struct Sha256Hasher {
    /// Hash of the currently seen words.
    current_sha256: Sha256,
    /// Additional string hashed after every update.
    separator: Option<&'static str>,
}

impl Sha256Hasher {
    /// Create a new [`Sha256Hasher`].
    pub fn new(separator: Option<&'static str>) -> Self {
        Self {
            current_sha256: Sha256::new(),
            separator,
        }
    }

    /// Update the current hash by one word.
    pub fn update<H: AsRef<[u8]>>(&mut self, data: H) {
        self.current_sha256.update(data);
        if let Some(separator) = self.separator {
            self.current_sha256.update(separator);
        }
    }

    /// Finalize hashing and return result as an array of bytes.
    pub fn into_bytes(self) -> [u8; 32] {
        let hash = self.current_sha256.finalize();
        let mut result = [0; 32];
        result.copy_from_slice(&hash);
        result
    }

    /// Finalize hashing and return result as a [`String`].
    pub fn into_string(self) -> String {
        let hash = self.into_bytes();
        crate::strings::hex::encode(hash)
    }
}
