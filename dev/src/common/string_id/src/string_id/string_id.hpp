// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file string_id.hpp
 *
 * @brief String ID is a library that implements `StrID` type.
 * It is a light-weight representation of string.
 *
 * @attention String id uses global data, and therefore should not be used
 * "before" `main`. It may lead to static Initialization Order Fiasco.
 *
 * Functionalities
 * ===============
 *
 * StrID creation
 * --------------
 *
 * `StrID` can be created from various other string representations using `StrID` constructors.
 *
 * Bad state of StrID
 * ------------------
 *
 * `StrID` default constructor leaves it in a "bad" state, which does not
 * represent any string. Whether `StrID` is in a bad or good state can be
 * checked using `.isGood()` and `.isBad()` methods.
 *
 * Retrieving original string
 * --------------------------
 *
 * String represented by `StrID` can be accessed directly using `.view()`,
 * `.strView()` and `.str()` methods.
 *
 * @note `.str()` constructs a new string, while other methods provide only a view to existing data.
 *
 * Testing for equality
 * --------------------
 *
 * Using `==` operator on `StrID` is equivalent to testing equality of represented
 * strings (Same for `!=`).
 *
 * @note `StrID == StrID` is extremely quick.
 *
 * Comparison
 * ----------
 *
 * Using `<` operator on `StrID` will provide a well-behaving linear order.
 * It can be used with, for example, `std::map`.
 *
 * @attention Order used by `<` is arbitrary and has nothing to do with lexicographical comparison.
 *
 * Additional functionalities
 * --------------------------
 *
 * * `StrID` can be converted to `usize` representation with `strIDToNum`. It is mostly for debug or
 * strange quick hacks.
 * * `StrID` can be hashed using standard `std::hash`.
 * * `StrID` works with `base::strConcat`.
 */

#pragma once

#include <base/extend_cpp/strongly_typed_id.hpp>
#include <base/misc/raw_view.hpp>

#include <hashing/add_to_hash.hpp>
#include <ser/concepts.hpp>
#include <ser/errc.hpp>

#include <charconv>
#include <string>
#include <type_traits>

namespace base {

	namespace internal {
		STRONG_TYPEDEF_ID(StrInnerID);
	}

	/**
	 * @brief String-ID utility used widely as keys (artifacts, module names, symbols, etc.).
	 * @note It is thread-safe.
	 */
	class StrID final {
	public:
		using InnerID = internal::StrInnerID;

	private:
		InnerID id;

	public:
		StrID(): id(InnerID::bad()) {}

		StrID(const StrID& oth) = default;
		StrID(StrID&& oth)      = default;

		explicit StrID(char character);

		// Makes copy
		explicit StrID(const RawView& data);
		explicit StrID(const char* data);
		explicit StrID(std::string_view data);

		StrID& operator=(const StrID& oth) = default;

		[[nodiscard]]
		base::RawView view() const;

		[[nodiscard]]
		std::string_view strView() const {
			return view().stringView();
		}

		[[nodiscard]]
		std::string str() const {
			return view().stdString();
		}

		// Ranges-friendly API (contiguous range over characters)
		[[nodiscard]]
		usize size() const noexcept {
			return view().stringView().size();
		}

		[[nodiscard]]
		const char* data() const noexcept {
			return strView().data();
		}

		[[nodiscard]]
		const char* begin() const noexcept {
			return data();
		}

		[[nodiscard]]
		const char* end() const noexcept {
			return data() + size();
		}

		[[nodiscard]]
		bool isBad() const {
			return id.isBad();
		}

		[[nodiscard]]
		bool isGood() const {
			return !id.isBad();
		}

		auto operator<=>(const StrID& oth) const = default;

		/**
		 * Due to the operator==(RawView) definition, implicit operator==(StrID) is deleted.
		 * Here, it is defined explicitly.
		 */
		bool operator==(const StrID& oth) const {
			return operator<=>(oth) == std::strong_ordering::equal;
		}

		bool operator==(const RawView& oth) const {
			return view().stringView() == oth.stringView();
		}

		explicit operator usize() const { return usize(id); }

		friend void swap(StrID& first, StrID& second) noexcept {
			using std::swap;
			swap(first.id, second.id);
		}

		/**
		 * For debug purposes
		 * Prints content of StrID inner data
		 */
		static void dumpData(std::ostream& out);

		/**
		 * For debug purposes
		 * Get internal ID
		 */
		[[nodiscard]]
		InnerID getInnerID() const {
			return this->id;
		}

		/**
		 * @brief Hashes the string this id stands for, not the interned id itself.
		 *
		 * The id depends on interning order, so hashing it would make the hash differ between
		 * runs over the same input.
		 *
		 * @note The string length is hashed automatically in `hashing`, so it is not repeated here.
		 */
		void addToHash(hashing::hash_algorithm auto& hash_alg) const {
			hashing::addToHash(hash_alg, strView());
		}

		// ser
		// A StrID is a std::string in the stream, so `ser_serialize_as` gives it that type's
		// schema and its MinSerializedSize for free - no ser::Schema or ser::MinSerializedSize
		// specialization needed.

		/** @brief The serialized type: a StrID travels as the string it interns. */
		using ser_serialize_as = std::string;

		/**
		 * @brief Writes the interned string.
		 * @note A default-constructed StrID holds a bad id and has no string to write;
		 * refusing it here is the only place that can, because the read side cannot
		 * represent it - interning "" yields a GOOD id, so isBad() never round-trips.
		 */
		static ser::Errc serWrite(ser::Writer auto& ar, const StrID& s) {
			if (s.isBad()) return ser::Errc::InvalidValue;
			return ar(s.str());
		}

		/** @brief Reads a string and interns it. */
		static ser::Errc serRead(ser::Reader auto& ar, StrID& s) {
			std::string str;
			if (const auto c = ar(str); c != ser::Errc::Ok) return c;
			s = StrID{ str };
			return ser::Errc::Ok;
		}

		friend struct std::hash<StrID>;
	};

	/**
	 * @brief Converts a string to the value of the number it contains.
	 *
	 * Raises exception on error.
	 */
	template<class T = i64>
	requires std::is_arithmetic_v<T> T strIDToNum(base::StrID str) {
		auto view = str.strView();

		T                      out{};
		std::from_chars_result res = std::from_chars(view.data(), view.data() + view.size(), out);
		if (res.ec == std::errc::invalid_argument)
			throw std::invalid_argument{ "invalid_argument" };
		else if (res.ec == std::errc::result_out_of_range)
			throw std::out_of_range{ "out_of_range" };

		return out;
	}

	namespace internal {
		inline void strConcat(std::string& out, StrID str_id) { out.append(str_id.strView()); }
	}
}

namespace std {
	template<>
	struct hash<base::StrID> final {
		usize operator()(const base::StrID& x) const noexcept { return x.id.asInt(); }
	};
}
