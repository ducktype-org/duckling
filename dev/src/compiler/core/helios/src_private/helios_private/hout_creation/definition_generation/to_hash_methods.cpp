// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "to_hash_methods.hpp"

#include <helios/hout/elements/expr.hpp>
#include <helios/hout/elements/stmt.hpp>
#include <helios/hout/hout.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/lang_primitives.hpp>
#include <helios/tsh/abstract_type.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/hout_creation/shorthands/shorthands.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/except/exceptions.hpp>

#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <ranges>
#include <string_view>

namespace compiler::helios::defgen {
	using namespace code::shorthands;

	namespace {
		/**
		 * @brief The FNV-1a hash of @p text, computed by the compiler. It seeds the hash of a class
		 * with its name, as the generated `toString` of a class starts with the class name.
		 */
		constexpr u64 fnv1a(const std::string_view text) {
			u64 hash = 0xcb'f2'9c'e4'84'22'23'25ULL;
			for (const char c: text) {
				hash ^= static_cast<u64>(static_cast<unsigned char>(c));
				hash *= 0x1'00'00'00'01'b3ULL;
			}
			return hash;
		}

		/**
		 * @brief The hash a tuple starts from. It matches `hashing.SEQUENCE_SEED` in
		 * `core.containers`, though nothing depends on that.
		 */
		constexpr u64 TUPLE_SEED = 0;

		/**
		 * @brief The hash of every value of a type the generated `toHash` cannot look into, such as
		 * the unit type.
		 */
		constexpr u64 CONSTANT_HASH = 0;
	}

	/**
	 * @brief Get the symbol of the `toHash` method for a given type.
	 */
	SymID toHashSymForType(query::Context& ctx, const tsh::AbstractType type) {
		const auto to_hash
			= type.getInterface(ctx)->getSpecialElement(tsh::MemberSpecialKind::ToHash);
		CORE_ASSERT(to_hash.has_value(), "Every symbol should have toHash.");
		return to_hash.value()->getSymbol();
	}

	SymID generatedToHashSymForType(query::Context& ctx, const tsh::AbstractType type) {
		return ctx.query<QueryGeneratedSymbol>({
			.name                  = base::StrID("toHash"),
			.generated_symbol_data = Method{ .owner_type = type, .kind = Method::Kind::ToHash },
		});
	}

	bool isHashingPresent(query::Context& ctx) {
		return isLanguagePrimitivePresent(ctx, LanguagePrimitive::HashCombine);
	}

#define HASH_TYPE tsh::getIntegralType(ctx, 64, tsh::IntegralAbstractType::Signedness::Unsigned)
#define LANG_PRIMITIVE(primitive) \
	ctx.query<QueryLanguagePrimitiveSymID>({ primitive })->valueOrThrow()

	struct IMPLEMENT_QUERY(QueryToHashMethod, query::QResult<HOUTFunction>) {
		static void hashBool(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto self_param  = to_hash_decl.parameters.at(0).helios_symbol;
			const auto builtin_sym = LANG_PRIMITIVE(LanguagePrimitive::HashBool);

			const Shorthand s{ ctx };
			body.emplace_back(s.ret(s.call(s.ident(builtin_sym), s.ident(self_param))));
		}

		static void hashIntegral(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto self_param      = to_hash_decl.parameters.at(0).helios_symbol;
			const auto source_int_type = to_hash_decl.parameters.at(0).type;
			const bool is_signed
				= source_int_type.getType().as<tsh::IntegralAbstractType>().getSignedness()
			   == tsh::IntegralAbstractType::Signedness::Signed;
			const auto target_int_type = tsh::ValueType<>::direct(tsh::getIntegralType(
				ctx,
				64,
				is_signed ? tsh::IntegralAbstractType::Signedness::Signed
						  : tsh::IntegralAbstractType::Signedness::Unsigned
			));
			const auto builtin_sym     = LANG_PRIMITIVE(
                is_signed ? LanguagePrimitive::HashI64 : LanguagePrimitive::HashU64
			);

			const Shorthand s{ ctx };
			body.emplace_back(
				s.ret(s.call(s.ident(builtin_sym), s.coerce(s.ident(self_param), target_int_type)))
			);
		}

		static void hashPointer(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body,
			const bool                     is_many_pointer
		) {
			const auto  self_param = to_hash_decl.parameters.at(0).helios_symbol;
			const auto& self_type  = to_hash_decl.parameters.at(0).type.getType();
			const auto  pointee    = is_many_pointer
			                           ? tsh::ManyPointerAbstractType(self_type).getPointee()
			                           : tsh::PointerAbstractType(self_type).getPointee();
			// Both primitives are templated on the pointee, so they have to be baked before
			// they can be called.
			const auto builtin_sym = bakeLanguagePrimitive(
				ctx,
				is_many_pointer ? LanguagePrimitive::HashManyPtr : LanguagePrimitive::HashPtr,
				{ pointee }
			);

			const Shorthand s{ ctx };
			body.emplace_back(s.ret(s.call(s.ident(builtin_sym), s.ident(self_param))));
		}

		static void hashFloat(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto self_param        = to_hash_decl.parameters.at(0).helios_symbol;
			const auto target_float_type = tsh::ValueType<>::direct(tsh::getFloatType(ctx, 64));
			const auto builtin_sym       = LANG_PRIMITIVE(LanguagePrimitive::HashF64);

			const Shorthand s{ ctx };
			body.emplace_back(s.ret(
				s.call(s.ident(builtin_sym), s.coerce(s.ident(self_param), target_float_type))
			));
		}

		static void hashChar(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto self_param  = to_hash_decl.parameters.at(0).helios_symbol;
			const auto builtin_sym = LANG_PRIMITIVE(LanguagePrimitive::HashChar);

			const Shorthand s{ ctx };
			body.emplace_back(s.ret(s.call(s.ident(builtin_sym), s.ident(self_param))));
		}

		/**
		 * @brief Hashes a slice element by element. Unlike `toString`, a `str` gets no primitive of
		 * its own: hashing its characters one by one is what a `str` hash is.
		 */
		static void hashSlice(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			auto&       self_param         = to_hash_decl.parameters.at(0);
			auto        slice_type         = self_param.type.getType().as<tsh::SliceAbstractType>();
			auto        slice_element_type = slice_type.getElementType();
			const SymID callee_sym
				= bakeLanguagePrimitive(ctx, LanguagePrimitive::HashSlice, { slice_element_type });

			const Shorthand s{ ctx };
			body.emplace_back(s.ret(s.call(s.ident(callee_sym), s.ident(self_param.helios_symbol))));
		}

		static void hashCPointer(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto  self_param = to_hash_decl.parameters.at(0).helios_symbol;
			const auto& self_type  = to_hash_decl.parameters.at(0).type.getType();
			const auto  pointee    = tsh::CPointerAbstractType(self_type).getPointee();
			const auto  builtin_sym
				= bakeLanguagePrimitive(ctx, LanguagePrimitive::HashCPtr, { pointee });

			const Shorthand s{ ctx };
			body.emplace_back(s.ret(s.call(s.ident(builtin_sym), s.ident(self_param))));
		}

		/**
		 * @brief Hashes a static array with the element-wise primitive, baked on the array type
		 * and its length.
		 */
		static void hashStaticArray(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto self_param = to_hash_decl.parameters.at(0).helios_symbol;
			const auto array_type
				= to_hash_decl.parameters.at(0).type.getType().as<tsh::StaticArrayAbstractType>();
			const auto size
				= numeric_value::NumericValue::createOfType(
					  tsh::getIntegralType(ctx, 64, tsh::IntegralAbstractType::Signedness::Signed),
					  array_type.getSize()
				)
			          .expect("The length of a static array always fits an i64");
			const auto builtin_sym = bakeLanguagePrimitive(
				ctx,
				LanguagePrimitive::HashStaticArray,
				{ tsh::ValueType<>::direct(array_type), size }
			);

			const Shorthand s{ ctx };
			body.emplace_back(s.ret(s.call(s.ident(builtin_sym), s.ident(self_param))));
		}

		/**
		 * @brief Hashes a variant as the hash of the value it currently holds, combined with the
		 * index of its alternative.
		 *
		 * Every alternative gets a case, so the match is exhaustive without a wildcard. Each case
		 * binds the payload by reference and defers to that type's own `toHash`. Unlike `toString`,
		 * which shows only the payload, the index is mixed in, so that equal payloads held by
		 * different alternatives (e.g. `1` as an `i32` and as an `i64`) hash differently.
		 */
		static void hashVariant(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const Shorthand s{ ctx };
			const SymID     self_param  = to_hash_decl.parameters.at(0).helios_symbol;
			const SymID     combine_sym = LANG_PRIMITIVE(LanguagePrimitive::HashCombine);
			const auto      variant_type
				= to_hash_decl.parameters.at(0).type.getType().as<tsh::VariantAbstractType>();
			const auto& alternatives = variant_type.getUnderlyingTypes();

			std::vector<code::MatchExpr::Case> cases;
			for (usize i = 0; i < alternatives.size(); i++) {
				// A binding is always a reference to the payload, which for a `box` alternative
				// is a reference to the pointee.
				const auto payload_type = alternatives[i].toRef(tsh::ViewAccess::ReadOnly);

				const SymID payload_sym = ctx.query<QueryGeneratedSymbol>({
					.name = base::StrID(base::strConcat("__alternative_", i)),
					.generated_symbol_data
					= GeneratedFunctionVariable{ .function_symbol = to_hash_decl.original_symbol,
				                                 .variable_index  = i,
				                                 .type = tsh::SymbolType::var(payload_type) },
				});

				const SymID payload_to_hash = toHashSymForType(ctx, alternatives[i].getType());

				cases.emplace_back(Shorthand::matchCase(
					i,
					payload_type,
					payload_sym,
					s.call(
						s.ident(combine_sym),
						s.litNum(static_cast<u64>(i), HASH_TYPE),
						s.call(s.ident(payload_to_hash), s.prepToPassSelf(s.ident(payload_sym)))
					)
				));
			}

			// `self` is already a reference to the variant, which is what the match wants.
			body.emplace_back(s.ret(s.matchExpr(s.ident(self_param), std::move(cases))));
		}

		/**
		 * @brief Every value of the type hashes to the same constant. Used for the unit type, whose
		 * only value is `()`, and for the types the generated `toHash` cannot look into yet.
		 */
		static void hashConstant(
			Context& ctx,
			const HOUTFunctionDeclaration& /* to_hash_decl */,
			std::vector<Box<code::Stmt>>& body
		) {
			const Shorthand s{ ctx };
			body.emplace_back(s.ret(s.litNum(CONSTANT_HASH, HASH_TYPE)));
		}

		/**
		 * @brief Hashes the fields one by one, combining each hash into the running one, which
		 * starts from @p seed. Where `toString` appends the fields to a `String` variable, this
		 * builds the single expression `combine(...combine(combine(seed, f0), f1)..., fN)`.
		 */
		static void hashAggregate(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body,
			const u64                      seed,
			const CRef<tsh::TypeInterface> type_interface
		) {
			const Shorthand s{ ctx };
			const SymID     combine_sym = LANG_PRIMITIVE(LanguagePrimitive::HashCombine);
			const SymID     self_symbol = to_hash_decl.parameters.at(0).helios_symbol;
			auto            deref_self  = [&] { return s.deref(s.ident(self_symbol)); };

			Box<code::Expr> result = s.litNum(seed, HASH_TYPE);

			for (const tsh::InterfaceElement& field: type_interface->getFieldsView()) {
				// Get the hash of the field
				const auto  field_type        = field.getType(ctx);
				const SymID field_to_hash_sym = toHashSymForType(ctx, field_type.getType());

				Box<code::Expr> accessed_field
					= s.prepToPassSelf(s.access(deref_self(), field.getSymbol()));

				auto hashed_field = s.call(s.ident(field_to_hash_sym), std::move(accessed_field));

				// Combine it into the running hash.
				result = s.call(s.ident(combine_sym), std::move(result), std::move(hashed_field));
			}

			body.emplace_back(s.ret(std::move(result)));
		}

		static void hashTuple(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto tuple_type
				= to_hash_decl.parameters.at(0).type.getType().as<tsh::TupleAbstractType>();
			const auto tuple_interface = tuple_type.getInterface(ctx);

			hashAggregate(ctx, to_hash_decl, body, TUPLE_SEED, tuple_interface);
		}

		static void hashClass(
			Context&                       ctx,
			const HOUTFunctionDeclaration& to_hash_decl,
			std::vector<Box<code::Stmt>>&  body
		) {
			const auto class_type
				= to_hash_decl.parameters.at(0).type.getType().as<tsh::ClassAbstractType>();
			const auto class_name      = name(class_type.getSymbol());
			const auto class_interface = class_type.getInterface(ctx);

			hashAggregate(ctx, to_hash_decl, body, fnv1a(class_name.strView()), class_interface);
		}

		static PResult provide(Context& ctx, const QKey owner_type) {
			const auto  to_hash_sym  = toHashSymForType(ctx, owner_type);
			const auto& to_hash_decl = ctx.query<QueryDeclOfFun>(to_hash_sym)->valueOrThrow();

			std::vector<Box<code::Stmt>> body{};

			switch (owner_type.getKind()) {
			case tsh::Kind::Integral: {
				hashIntegral(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Float: {
				hashFloat(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Pointer: {
				hashPointer(ctx, to_hash_decl, body, false);
				break;
			}
			case tsh::Kind::ManyPointer: {
				hashPointer(ctx, to_hash_decl, body, true);
				break;
			}
			case tsh::Kind::Char: {
				hashChar(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Bool: {
				hashBool(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Slice: {
				hashSlice(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Unit: {
				hashConstant(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Tuple: {
				hashTuple(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::CPointer: {
				hashCPointer(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::StaticArray: {
				hashStaticArray(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Variant: {
				hashVariant(ctx, to_hash_decl, body);
				break;
			}
			case tsh::Kind::Class: {
				hashClass(ctx, to_hash_decl, body);
				break;
			}
			default: {
				// `toString` returns a "not yet implemented" message here. A constant is a valid,
				// if useless, hash: equal values still hash equally.
				hashConstant(ctx, to_hash_decl, body);
				break;
			}
			}

			return HOUTFunction(
				code::generatedOrigin(),
				&to_hash_decl,
				std::make_shared<const code::CodeBlock>(code::CodeBlock{
					.statements = std::move(body),
				})
			);
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryToHashMethod);
}
