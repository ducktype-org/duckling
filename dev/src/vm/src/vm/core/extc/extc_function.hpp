// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file extc_function.hpp
 * @brief Registers plain C++ functions as external C functions (see `extc.hpp`).
 *
 * ```cpp
 * i64 add(i64 a, i64 b) { return a + b; }
 * i64 depth(vm::ExtCContext& ctx, Tree* tree);                 // optional leading context
 * std::tuple<i64, i64> divMod(i64 a, i64 b);                  // several results
 * std::expected<i64, vm::ExtCError> parse(Text* text);        // failure becomes a VM panic
 * void show(vm::extc::Value<"string"> text);                  // any VM type, as a VMValue
 * vm::extc::Owned<"shape"> make(vm::ExtCContext& ctx);       // any VM type, e.g. made by VM code
 *
 * .external_c_functions = { VM_EXT_C_FUNC(add), VM_EXT_C_FUNC_AS("div_mod", divMod) }
 * ```
 *
 * The VM types come from the C++ types through `VmType`: integers map to the VM integer of the same
 * size, `bool` to `i8`, `f32`/`float` to `f32`, `f64`/`double` to `f64`, any `T*` to `opaque_ptr`.
 * Specialise `VmType` to map more types. The loader checks that each mapped VM type exists and has
 * the size of its C++ type.
 *
 * A function uses the raw convention, unless a parameter is a `vm::extc::Value` or a result is a
 * `vm::extc::Owned`, which need the value convention. Parameters and results of C++ types are
 * copied as bytes in both conventions, so the loader checks their VM types against the backend's
 * raw rule, see `vm/core/extc/extc.hpp`.
 *
 * @note An overloaded function needs a name and a cast to a function reference:
 * `VM_EXT_C_FUNC_AS("name", static_cast<R (&)(ARGS...)>(f))`.
 *
 * Guide: `vm/core/extc/readme.md`.
 */
#pragma once

#include <base/comptime/template_string.hpp>
#include <base/types/floats.hpp>

#include <vm/bytecode/bytecode.hpp>
#include <vm/core/extc/extc.hpp>
#include <vm/utils/interpret.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace vm::extc {
	/**
	 * @brief A parameter of any VM type `NAME`, passed as the VMValue itself.
	 * @note A copy of the caller's variable, which the VM frees after the call. A VM function it is
	 * passed to gets its own copy. Data behind a pointer in it is shared, not copied.
	 */
	template<base::TemplateStringLiteral NAME>
	struct Value final {
		const IVMValue& value;
	};

	/**
	 * @brief A VMValue of any VM type `NAME` owned by the external C function, e.g. a result of
	 * `vm::extc::call`. It is freed when destroyed, unless the function returns it, which hands it
	 * over to the VM.
	 * @note It must not outlive the call of the external C function, nor be used after a move.
	 */
	template<base::TemplateStringLiteral NAME>
	class Owned final {
	public:
		/// `value` must have the VM type `NAME` and be freeable by `ctx`.
		Owned(ExtCContext& ctx, Box<IVMValue> value): ctx(&ctx), value(std::move(value)) {}

		Owned(const Owned&)            = delete;
		Owned& operator=(const Owned&) = delete;

		Owned(Owned&& other) noexcept: ctx(other.ctx), value(other.value.take()) {}

		Owned& operator=(Owned&& other) noexcept {
			if (this != &other) {
				free();
				ctx   = other.ctx;
				value = other.value.take();
			}
			return *this;
		}

		~Owned() { free(); }

		/// The owned value; valid until the `Owned` is destroyed or released.
		[[nodiscard]] const IVMValue& get() const { return **value; }

		[[nodiscard]] IVMValue& get() { return **value; }

		/// Gives up the ownership: the caller frees the value.
		[[nodiscard]] Box<IVMValue> release() { return *value.take(); }

	private:
		void free() noexcept {
			if (!value.has_value()) return;
			try {
				ctx->freeVMValue(*value.take());
			} catch (...) {  // NOLINT(bugprone-empty-catch): a value that is not ours is dropped
			}
		}

		ExtCContext*                  ctx;
		base::Optional<Box<IVMValue>> value;
	};

	/**
	 * @brief The VM type of a C++ type: `NAME` and the C++ `SIZE` the loader checks it against.
	 * Only `Value` and `Owned` have `SIZE` 0, as they are not copied as bytes.
	 */
	template<class T>
	struct VmType final {
		static_assert(
			sizeof(T) == 0,
			"This C++ type has no VM type. Use a mapped type, `vm::extc::Value` or specialise "
			"`vm::extc::VmType`."
		);
	};

	namespace detail {
		template<usize SIZE>
		consteval const char* integerTypeName() {
			if constexpr (SIZE == 1)
				return "i8";
			else if constexpr (SIZE == 2)
				return "i16";
			else if constexpr (SIZE == 4)
				return "i32";
			else if constexpr (SIZE == 8)
				return "i64";
			else
				static_assert(SIZE == 0, "No VM integer type of this size.");
		}
	}

	template<class T>
	requires(std::is_integral_v<T> && !std::is_same_v<T, bool>) struct VmType<T> final {
		static constexpr const char* NAME = detail::integerTypeName<sizeof(T)>();
		static constexpr usize       SIZE = sizeof(T);
	};

	template<>
	struct VmType<i8> final {
		static constexpr const char* NAME = "i8";
		static constexpr usize       SIZE = 1;
	};

	template<>
	struct VmType<u8> final {
		static constexpr const char* NAME = "i8";
		static constexpr usize       SIZE = 1;
	};

	template<>
	struct VmType<bool> final {
		static constexpr const char* NAME = "i8";
		static constexpr usize       SIZE = 1;
	};

	template<>
	struct VmType<f32> final {
		static constexpr const char* NAME = "f32";
		static constexpr usize       SIZE = sizeof(f32);
	};

	template<>
	struct VmType<f64> final {
		static constexpr const char* NAME = "f64";
		static constexpr usize       SIZE = sizeof(f64);
	};

	/// `float` and `double`, where they are not `f32` and `f64`.
	template<class T>
	requires(
		(std::is_same_v<T, float> && !std::is_same_v<float, f32>)
	    || (std::is_same_v<T, double> && !std::is_same_v<double, f64>)
	)
	struct VmType<T> final {
		static constexpr const char* NAME = std::is_same_v<T, float> ? "f32" : "f64";
		static constexpr usize       SIZE = sizeof(T);
	};

	template<class T>
	struct VmType<T*> final {
		static constexpr const char* NAME = "opaque_ptr";
		static constexpr usize       SIZE = sizeof(T*);
	};

	template<base::TemplateStringLiteral NAME_LITERAL>
	struct VmType<Value<NAME_LITERAL>> final {
		static constexpr const char* NAME = NAME_LITERAL.value;
		static constexpr usize       SIZE = 0;
	};

	template<base::TemplateStringLiteral NAME_LITERAL>
	struct VmType<Owned<NAME_LITERAL>> final {
		static constexpr const char* NAME = NAME_LITERAL.value;
		static constexpr usize       SIZE = 0;
	};

	namespace detail {
		template<class T>
		struct IsValue final: std::false_type {};

		template<base::TemplateStringLiteral NAME>
		struct IsValue<Value<NAME>> final: std::true_type {};

		template<class T>
		struct IsOwned final: std::false_type {};

		template<base::TemplateStringLiteral NAME>
		struct IsOwned<Owned<NAME>> final: std::true_type {};

		/// A `Value` or an `Owned`: a VMValue of any VM type, not bytes of a C++ type.
		template<class T>
		constexpr bool IS_VM_VALUE = IsValue<T>::value || IsOwned<T>::value;

		template<class T>
		struct IsExpected final: std::false_type {};

		template<class T>
		struct IsExpected<std::expected<T, ExtCError>> final: std::true_type {};

		template<class T>
		struct IsTuple final: std::false_type {};

		template<class... TS>
		struct IsTuple<std::tuple<TS...>> final: std::true_type {};

		template<class F>
		struct FunctionTraits;

		template<class R, class... PS>
		struct FunctionTraits<R (*)(PS...)> {
			using Result = R;
			using Params = std::tuple<PS...>;
		};

		template<class R, class... PS>
		struct FunctionTraits<R (*)(PS...) noexcept>: FunctionTraits<R (*)(PS...)> {};

		/// Splits off a leading `ExtCContext&` parameter.
		template<class PARAMS>
		struct ContextParam {
			static constexpr bool TAKES_CONTEXT = false;
			using VmParams                      = PARAMS;
		};

		template<class... REST>
		struct ContextParam<std::tuple<ExtCContext&, REST...>> {
			static constexpr bool TAKES_CONTEXT = true;
			using VmParams                      = std::tuple<REST...>;
		};

		/// The VM results of a C++ result type, as a tuple of plain types.
		template<class R>
		struct VmResults {
			using Types = std::tuple<R>;
		};

		template<>
		struct VmResults<void> {
			using Types = std::tuple<>;
		};

		template<class... TS>
		struct VmResults<std::tuple<TS...>> {
			using Types = std::tuple<TS...>;
		};

		template<class T>
		struct VmResults<std::expected<T, ExtCError>>: VmResults<T> {};

		template<class TUPLE>
		struct TupleSignature;

		template<class... TS>
		struct TupleSignature<std::tuple<TS...>> {
			static std::vector<code::Identifier> names() {
				return { code::Identifier(base::StrID(VmType<std::remove_cvref_t<TS>>::NAME))... };
			}

			static std::vector<usize> sizes() {
				return { VmType<std::remove_cvref_t<TS>>::SIZE... };
			}

			/// Whether any element is a `Value`.
			static constexpr bool ANY_VALUE = (IsValue<std::remove_cvref_t<TS>>::value || ...);

			/// Whether any element is an `Owned`.
			static constexpr bool ANY_OWNED = (IsOwned<std::remove_cvref_t<TS>>::value || ...);

			/// Whether every element of a C++ type has the size its `VmType` declares, which the
			/// loader checks against the VM type.
			static constexpr bool SIZES_MATCH
			    = ((IS_VM_VALUE<std::remove_cvref_t<TS>>
			        || VmType<std::remove_cvref_t<TS>>::SIZE == sizeof(std::remove_cvref_t<TS>))
			       && ...);
		};

		template<class T>
		T decodeArg(const IVMValue& value) {
			if constexpr (IsValue<T>::value)
				return T{ value };
			else if constexpr (std::is_same_v<T, bool>)
				return value.readBytes<uint8_t>() != 0;
			else
				return value.readBytes<T>();
		}

		inline void freeResults(ExtCContext& ctx, ExtCValueResults& results) {
			for (auto& result: results) ctx.freeVMValue(std::move(result));
			results.clear();
		}

		template<class T>
		bool encodeResult(ExtCContext& ctx, T& value, ExtCValueResults& results, ExtCError& error) {
			static_assert(!IsValue<T>::value, "`vm::extc::Value` can only be a parameter.");
			if constexpr (IsOwned<T>::value) {
				results.push_back(value.release());
			} else {
				auto result = ctx.createResultVMValue(results.size());
				if (!result.has_value()) {
					error = std::move(result.error());
					return false;
				}
				if constexpr (std::is_same_v<T, bool>)
					(*result)->writeBytes<uint8_t>(value ? 1 : 0);
				else
					(*result)->writeBytes<T>(value);
				results.push_back(std::move(*result));
			}
			return true;
		}

		/// Turns the C++ result into VMValues, freeing the ones made so far on a failure.
		template<class R>
		ExtCValueReturn encodeResults(ExtCContext& ctx, R result) {
			using Plain = std::remove_cvref_t<R>;
			if constexpr (IsExpected<Plain>::value) {
				if (!result.has_value()) return std::unexpected(std::move(result.error()));
				if constexpr (std::is_void_v<typename Plain::value_type>)
					return ExtCValueResults{};
				else
					return encodeResults(ctx, std::move(*result));
			} else {
				ExtCValueResults results;
				ExtCError        error;
				bool             encoded = true;
				try {
					if constexpr (IsTuple<Plain>::value) {
						std::apply(
							[&](auto&... values) {
								encoded = (encodeResult(ctx, values, results, error) && ...);
							},
							result
						);
					} else {
						encoded = encodeResult(ctx, result, results, error);
					}
				} catch (...) {
					freeResults(ctx, results);
					throw;
				}
				if (!encoded) {
					freeResults(ctx, results);
					return std::unexpected(std::move(error));
				}
				return results;
			}
		}

		template<class T>
		T decodeRawArg(const byte* data) {
			if constexpr (std::is_same_v<T, bool>)
				return vm::safeReadPointerBytes<uint8_t>(data) != 0;
			else
				return vm::safeReadPointerBytes<T>(data);
		}

		template<class T>
		void encodeRawResult(byte* data, const T& value) {
			if constexpr (std::is_same_v<T, bool>)
				vm::safeWriteBytes<uint8_t>(data, value ? 1 : 0);
			else
				vm::safeWriteBytes<T>(data, value);
		}

		/// Writes the C++ result into the result slots.
		template<class R>
		ExtCRawReturn encodeRawResults(ExtCContext& ctx, const ExtCRawResults& results, R result) {
			using Plain = std::remove_cvref_t<R>;
			if constexpr (IsExpected<Plain>::value) {
				if (!result.has_value()) return ctx.fail(std::move(result.error()));
				if constexpr (std::is_void_v<typename Plain::value_type>)
					return {};
				else
					return encodeRawResults(ctx, results, std::move(*result));
			} else if constexpr (IsTuple<Plain>::value) {
				std::apply(
					[&](const auto&... values) {
						usize index = 0;
						// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
						(encodeRawResult(results[index++], values), ...);
					},
					result
				);
				return {};
			} else {
				// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
				encodeRawResult(results[0], result);
				return {};
			}
		}

		/// Calls `F` with its leading context, if it takes one, and `args`.
		template<auto F, class... ARGS>
		decltype(auto) callWithContext(ExtCContext& ctx, ARGS&&... args) {
			using Traits = FunctionTraits<decltype(F)>;
			if constexpr (ContextParam<typename Traits::Params>::TAKES_CONTEXT)
				return F(ctx, std::forward<ARGS>(args)...);
			else
				return F(std::forward<ARGS>(args)...);
		}

		template<auto F>
		ExtCRawReturn rawWrapper(ExtCContext& ctx, const ExtCRawCall& raw_call) {
			using Traits   = FunctionTraits<decltype(F)>;
			using VmParams = typename ContextParam<typename Traits::Params>::VmParams;

			auto call = [&]<usize... IS>(std::index_sequence<IS...>) -> decltype(auto) {
				return callWithContext<F>(
					ctx,
					decodeRawArg<std::remove_cvref_t<std::tuple_element_t<IS, VmParams>>>(
						// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
						raw_call.args[IS]
					)...
				);
			};
			auto indices = std::make_index_sequence<std::tuple_size_v<VmParams>>();

			if constexpr (std::is_void_v<typename Traits::Result>) {
				call(indices);
				return {};
			} else {
				return encodeRawResults(ctx, raw_call.results, call(indices));
			}
		}

		template<auto F>
		ExtCValueReturn valueWrapper(ExtCContext& ctx, ExtCValueArgs args) {
			using Traits   = FunctionTraits<decltype(F)>;
			using VmParams = typename ContextParam<typename Traits::Params>::VmParams;

			auto call = [&]<usize... IS>(std::index_sequence<IS...>) -> decltype(auto) {
				return callWithContext<F>(
					ctx,
					// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
					decodeArg<std::remove_cvref_t<std::tuple_element_t<IS, VmParams>>>(*args[IS])...
				);
			};
			auto indices = std::make_index_sequence<std::tuple_size_v<VmParams>>();

			if constexpr (std::is_void_v<typename Traits::Result>) {
				call(indices);
				return ExtCValueResults{};
			} else {
				return encodeResults(ctx, call(indices));
			}
		}
	}

	/**
	 * @brief Makes an external C function from the C++ function `F`, registered as `name`. It uses
	 * the raw convention, unless a parameter is a `Value` or a result is an `Owned`.
	 * @param user_data What `ExtCContext::userData` returns during the calls. It must stay valid
	 * while the function is loaded.
	 */
	template<auto F>
	code::ExternalCFunction function(base::StrID name, void* user_data = nullptr) {
		using Traits   = detail::FunctionTraits<decltype(F)>;
		using VmParams = typename detail::ContextParam<typename Traits::Params>::VmParams;
		using Results  = typename detail::VmResults<typename Traits::Result>::Types;
		static_assert(
			detail::TupleSignature<VmParams>::SIZES_MATCH
		        && detail::TupleSignature<Results>::SIZES_MATCH,
			"A `vm::extc::VmType` declares a size different from its C++ type."
		);
		static_assert(
			!detail::TupleSignature<Results>::ANY_VALUE, "`vm::extc::Value` can only be a parameter."
		);
		static_assert(
			!detail::TupleSignature<VmParams>::ANY_OWNED,
			"`vm::extc::Owned` can only be a result, take a `vm::extc::Value`."
		);

		const auto pointer = [] -> ExtCFunction {
			if constexpr (
				detail::TupleSignature<VmParams>::ANY_VALUE
			    || detail::TupleSignature<Results>::ANY_OWNED
			)
				return Ref<ExtCValueFunction>(&detail::valueWrapper<F>);
			else
				return Ref<ExtCRawFunction>(&detail::rawWrapper<F>);
		}();

		return code::ExternalCFunction{
			.name            = code::Identifier(name),
			.function        = pointer,
			.user_data       = user_data,
			.signature       = { .result_types = detail::TupleSignature<Results>::names(),
			                     .parameters   = detail::TupleSignature<VmParams>::names() },
			.parameter_sizes = detail::TupleSignature<VmParams>::sizes(),
			.result_sizes    = detail::TupleSignature<Results>::sizes(),
		};
	}

	namespace detail {
		template<class T>
		std::expected<Box<IVMValue>, ExtCError> encodeArg(ExtCContext& ctx, const T& value) {
			static_assert(VmType<T>::SIZE == sizeof(T), "Only mapped C++ types can be passed.");
			auto created = ctx.createVMValue(base::StrID(VmType<T>::NAME));
			if (!created.has_value()) return created;
			if ((*created)->getDataSize() != Bytes(sizeof(T))) {
				ctx.freeVMValue(std::move(*created));
				return std::unexpected(ExtCError(
					base::strConcat(
						"the VM type '", VmType<T>::NAME, "' does not have the size of its C++ type"
					)
				));
			}
			if constexpr (std::is_same_v<T, bool>)
				(*created)->writeBytes<uint8_t>(value ? 1 : 0);
			else
				(*created)->writeBytes<T>(value);
			return created;
		}

		template<class T>
		T decodeResult(const IVMValue& value) {
			if constexpr (std::is_same_v<T, bool>)
				return value.readBytes<uint8_t>() != 0;
			else
				return value.readBytes<T>();
		}

		/// An `Owned` keeps `value`, any other type decodes it and frees it.
		template<class T>
		T takeResult(ExtCContext& ctx, Box<IVMValue>& value) {
			static_assert(!IsValue<T>::value, "Take a VM function's result as a `vm::extc::Owned`.");
			if constexpr (IsOwned<T>::value) {
				return T(ctx, std::move(value));
			} else {
				T decoded = decodeResult<T>(*value);
				ctx.freeVMValue(std::move(value));
				return decoded;
			}
		}

		inline void freeValues(ExtCContext& ctx, ExtCValueResults& values) {
			for (auto& value: values) ctx.freeVMValue(std::move(value));
			values.clear();
		}

		/// `void`, the only type, or a tuple of the types.
		template<class... RS>
		struct CallResult {
			using Type = std::tuple<RS...>;
		};

		template<>
		struct CallResult<> {
			using Type = void;
		};

		template<class R>
		struct CallResult<R> {
			using Type = R;
		};
	}

	/**
	 * @brief Calls the VM function `function` with the C++ `args`. `RS` are the C++ types of its
	 * results. A `Value` or an `Owned` argument is passed as is; an `Owned` result keeps the VMValue.
	 * @return Its results (`void`, the result, or a `std::tuple` of them), or why it failed.
	 */
	template<class... RS, class... ARGS>
	std::expected<typename detail::CallResult<RS...>::Type, ExtCError> call(
		ExtCContext& ctx, ExtCFunctionHandle function, const ARGS&... args
	) {
		ExtCValueResults            created;
		std::vector<CRef<IVMValue>> arg_refs;
		created.reserve(sizeof...(ARGS));
		arg_refs.reserve(sizeof...(ARGS));
		base::Optional<ExtCError> error;
		(
			[&] {
				if (error.has_value()) return;
				if constexpr (detail::IsValue<ARGS>::value) {
					arg_refs.emplace_back(&args.value);
				} else if constexpr (detail::IsOwned<ARGS>::value) {
					arg_refs.emplace_back(&args.get());
				} else {
					auto value = detail::encodeArg(ctx, args);
					if (!value.has_value()) {
						error = std::move(value.error());
						return;
					}
					created.push_back(std::move(*value));
					arg_refs.emplace_back(created.back().get());
				}
			}(),
			...);
		if (error.has_value()) {
			detail::freeValues(ctx, created);
			return std::unexpected(std::move(*error));
		}

		auto results = ctx.call(function, arg_refs);
		detail::freeValues(ctx, created);
		if (!results.has_value()) return std::unexpected(std::move(results.error()));

		const std::array<base::StrID, sizeof...(RS)> expected_types{
			base::StrID(VmType<RS>::NAME)...
		};
		if (const usize returned = results->size(); returned != expected_types.size()) {
			detail::freeValues(ctx, *results);
			return std::unexpected(
				ExtCError{ base::strConcat(
					"the VM function returned ",
					returned,
					" results, expected ",
					expected_types.size()
				) }
			);
		}
		// `Value` and `Owned` results are not decoded as bytes.
		const std::array<usize, sizeof...(RS)> expected_sizes{
			(detail::IS_VM_VALUE<RS> ? usize{ 0 } : sizeof(RS))...
		};
		for (usize i = 0; i < expected_types.size(); i++) {
			// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
			const auto actual_type = (*results)[i]->getType()->getName();
			if (actual_type != expected_types[i]) {
				detail::freeValues(ctx, *results);
				return std::unexpected(
					ExtCError{ base::strConcat(
						"result ",
						i,
						" of the VM function has type '",
						actual_type,
						"', expected '",
						expected_types[i],
						"'"
					) }
				);
			}
			// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
			if (expected_sizes[i] != 0 && (*results)[i]->getDataSize() != Bytes(expected_sizes[i])) {
				detail::freeValues(ctx, *results);
				return std::unexpected(ExtCError(
					base::strConcat(
						"the VM type '",
						expected_types[i],
						"' does not have the size of its C++ type"
					)
				));
			}
		}

		auto decoded = [&]<usize... IS>(std::index_sequence<IS...>) {
			// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
			return std::tuple<RS...>{ detail::takeResult<RS>(ctx, (*results)[IS])... };
		}(std::index_sequence_for<RS...>());

		if constexpr (sizeof...(RS) == 0)
			return {};
		else if constexpr (sizeof...(RS) == 1)
			return std::get<0>(std::move(decoded));
		else
			return decoded;
	}

	/**
	 * @brief Like the other `call`, for the VM function named `name`.
	 * @note Looks the function up on every call; for repeated calls keep a handle from
	 * `ExtCContext::findFunction`.
	 */
	template<class... RS, class... ARGS>
	std::expected<typename detail::CallResult<RS...>::Type, ExtCError> call(
		ExtCContext& ctx, std::string_view name, const ARGS&... args
	) {
		auto function = ctx.findFunction(base::StrID(name));
		if (!function.has_value())
			return std::unexpected(
				ExtCError{ base::strConcat("no VM function named '", name, "'") }
			);
		return call<RS...>(ctx, function.value(), args...);
	}

	/** @brief The last component of a qualified C++ name, e.g. `f` for `ns::f`. */
	inline base::StrID unqualifiedName(std::string_view name) {
		const auto separator = name.rfind("::");
		if (separator != std::string_view::npos) name.remove_prefix(separator + 2);
		return base::StrID(name);
	}
}

/// Registers the C++ function `FUNC` under its unqualified name.
#define VM_EXT_C_FUNC(FUNC) ::vm::extc::function<&FUNC>(::vm::extc::unqualifiedName(#FUNC))

/// Registers the C++ function `FUNC` under the name `VM_NAME`.
#define VM_EXT_C_FUNC_AS(VM_NAME, FUNC) ::vm::extc::function<&FUNC>(::base::StrID(VM_NAME))

/**
 * @brief Declares `VAR` as the value of the `std::expected` `EXPR`, or returns its error from the
 * enclosing external C function, which must return a `std::expected<..., vm::ExtCError>`.
 */
#define EXTC_TRY(VAR, EXPR)                                                                     \
	auto VAR##_or_error = (EXPR);                                                               \
	if (!VAR##_or_error.has_value()) return std::unexpected(std::move(VAR##_or_error.error())); \
	auto VAR = std::move(*VAR##_or_error)

/** @brief Like `EXTC_TRY`, for an `EXPR` without a value. */
#define EXTC_TRY_VOID(EXPR)                                             \
	do {                                                                \
		auto extc_try_result = (EXPR);                                  \
		if (!extc_try_result.has_value())                               \
			return std::unexpected(std::move(extc_try_result.error())); \
	} while (false)
