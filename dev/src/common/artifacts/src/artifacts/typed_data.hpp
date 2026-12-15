// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/collections/optional.hpp>
#include <base/misc/raw_view.hpp>

#include <artifacts/artifacts.hpp>
#include <ser/base/all.hpp>
#include <ser/ser.hpp>
#include <ser/std/all.hpp>

#include <span>
#include <type_traits>
#include <utility>
#include <vector>

/**
 * @file
 * @brief Blob data as typed objects, through `ser`.
 * @details Kept out of artifacts.hpp on purpose: that header reaches many TUs that only move
 * bytes around, and `ser` is a heavy include. The query framework writes and reads its blobs
 * itself; this is for everything else that wants an object in a blob.
 */

namespace artifacts {
	// toBytes / fromBytes: the byte plumbing around `ser` - the buffer on the way out, the
	// RawView on the way in - and nothing else. What a blob may hold is whatever `ser` can put
	// in the stream: an aggregate needs no code at all, and anything else declares one of the
	// `ser` hooks. A raw pointer is refused rather than copied, which is what the
	// trivially-copyable requirement this replaced could not say.

	/**
	 * @brief Serializes @p data into the bytes of a blob.
	 * @details A blob is written from an object we are already holding, so a failure is a bug
	 * rather than a state to recover from: it panics - `ser::writeOrPanic` says why.
	 */
	template<class T>
	std::vector<byte> toBytes(const T& data) {
		std::vector<byte> bytes;
		::ser::writeOrPanic(bytes, data);
		return bytes;
	}

	/**
	 * @brief Constructs type `T` from the bytes of a blob, or nothing if they are not a `T`.
	 * @details A blob is read back from a `.artc` file on disk, which is allowed to be
	 * truncated, stale or damaged - so a failure is an answer here, not a crash.
	 * @note Read as the unqualified `T`: a caller asking for `getData<decltype(SOME_CONST)>()`
	 * names a `const` type, and an object is built before it can be const - so the Optional
	 * carries the unqualified type too.
	 * @note The Optional costs one move of `T` and requires `T` to be movable, which the
	 * by-value read did not. That is the price of a damaged blob being an answer instead of a
	 * crash; a type that cannot be moved has to read through `ser` directly.
	 * @param view The blob's bytes.
	 * @return The object, or an empty Optional when the bytes do not decode.
	 */
	template<class T>
	base::Optional<std::remove_cv_t<T>> fromBytes(base::RawView view) {
		auto value = ::ser::read<std::remove_cv_t<T>>(std::span<const std::byte>{ view.getBegin(),
		                                                                          view.size() });
		if (!value) return {};
		return std::move(*value).take();
	}

	/**
	 * @brief Sets @p blob's data to the serialized @p data.
	 * @note Invalidates the blob's current data pointers.
	 */
	template<class T>
	void setData(BlobArtifact& blob, const T& data) {
		const std::vector<byte> bytes = toBytes(data);
		blob.setData(bytes.data(), bytes.size());
	}

	/**
	 * @brief Reads @p blob's data back as a `T`.
	 * @return The object, or an empty Optional when the blob does not decode as a `T` - a
	 * damaged or stale `.artc` on disk, which is a cache drop rather than a crash.
	 */
	template<class T>
	base::Optional<std::remove_cv_t<T>> getData(const BlobArtifact& blob) {
		return fromBytes<T>(blob.getDataView());
	}

}  // namespace artifacts
