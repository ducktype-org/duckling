// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "queries.hpp"

#include <frontend/pst_parser/elements/hierarchy/class_elements/field.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/class.hpp>
#include <frontend/pst_parser/elements/includes/basic.hpp>
#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <tsl/errors/class_contains_itself.hpp>

#include <base/collections/optional.hpp>
#include <base/str/str_utils.hpp>

#include <query_framework/standard_query/query_impl.hpp>

#include <algorithm>
#include <ranges>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace compiler::tsl {
	namespace {
		/**
		 * @brief Finds whether a class contains itself without a `box`, a `ref` or a pointer in
		 * between. Such a class has no layout, because its layout would have to include its own.
		 *
		 * The walk goes through the fields of the class in declaration order, and goes into each
		 * type it meets before moving on to the next one. When it reaches the class again, it
		 * stops, and each step on the way back records how it got there, so that the error can
		 * tell the user where the class holds itself, e.g. `A.x._1.a`. The steps are written as
		 * in Duckling where possible: `.x` is a field and `._1` is a tuple component. Arrays and
		 * variants have no such syntax, so `[_]` stands for an array element, and `(as B)` for
		 * the alternative `B` of a variant.
		 */
		class DirectSelfContainment final {
			query::Context&                   ctx;
			helios::SymID                     class_sym;
			std::unordered_set<helios::SymID> visited;
			/// @brief The steps of the path, from the class back to its first field.
			std::vector<std::string> steps;

			auto fieldsOf(helios::SymID sym) {
				return ctx.query<helios::QueryClassDeclarationData>(sym)
				    ->valueOrThrow()
				    .members.getFieldsView();
			}

		public:
			/// @brief Where a class holds itself.
			struct Path final {
				/// @brief The path from the class to itself, e.g. `A.x._1.a`.
				std::string text;
				/// @brief The field of the class where the path starts, e.g. `x`.
				helios::SymID first_field;
			};

			DirectSelfContainment(query::Context& ctx, helios::SymID class_sym):
				  ctx(ctx),
				  class_sym(class_sym) {}

			base::Optional<Path> find() {
				for (const auto& field: fieldsOf(class_sym)) {
					if (not ofField(field)) continue;
					std::string text(helios::name(class_sym).strView());
					for (const auto& step: steps | std::views::reverse) text += step;
					return Path{ .text = std::move(text), .first_field = field.getSymbol() };
				}
				return {};
			}

		private:
			/**
			 * @brief Whether @p type leads to the class. If it does, the step to @p type is
			 * recorded, as described by @p describe_step.
			 */
			bool through(const tsh::ValueType<>& type, const auto& describe_step) {
				if (not ofValueType(type)) return false;
				steps.push_back(describe_step());
				return true;
			}

			bool ofField(const tsh::InterfaceElement& field) {
				return through(field.getType(ctx), [&] {
					return base::strConcat(".", helios::name(field.getSymbol()).strView());
				});
			}

			bool ofValueType(const tsh::ValueType<>& type) {
				return type.getRefKind() == tsh::ReferenceKind::Direct and ofType(type.getType());
			}

			bool ofType(const tsh::AbstractType type) {
				switch (type.getKind()) {
				case tsh::Kind::Class: {
					const auto sym = type.as<tsh::ClassAbstractType>().getSymbol();
					if (sym == class_sym) return true;
					if (visited.contains(sym)) return false;
					visited.insert(sym);
					return std::ranges::any_of(fieldsOf(sym), [&](const auto& field) {
						return ofField(field);
					});
				}
				case tsh::Kind::Tuple:
					return std::ranges::any_of(
						std::views::enumerate(type.as<tsh::TupleAbstractType>().getComponents()),
						[&](const auto& indexed_component) {
							const auto& [index, component] = indexed_component;
							return through(component, [&] {
								return base::strConcat("._", std::to_string(index + 1));
							});
						}
					);
				case tsh::Kind::StaticArray:
					return through(type.as<tsh::StaticArrayAbstractType>().getElementType(), [] {
						return std::string("[_]");
					});
				case tsh::Kind::Variant:
					return std::ranges::any_of(
						type.as<tsh::VariantAbstractType>().getUnderlyingTypes(),
						[&](const tsh::ValueType<>& alternative) {
							return through(alternative, [&] {
								return base::strConcat(
									"(as ", alternative.getType().sourceTypeName(ctx), ")"
								);
							});
						}
					);
				default:
					return false;
				}
			}
		};

		/// @brief The position of the name in the declaration of a class or a field @p sym.
		template<class Declaration>
		dia::StablePosition namePosition(helios::SymID sym, query::Context& ctx) {
			return helios::maybeSymbolPst(sym)
			    .value()
			    .unlock(ctx)
			    .dynamicCast<Declaration>()
			    .value()
			    ->getName()
			    .unlockIfLocked(ctx)
			    ->getStablePosition();
		}

		/// @brief Logs an error and fails the query if the class contains itself.
		void checkClassDoesNotContainItself(const tsh::ClassAbstractType type, query::Context& ctx) {
			const auto sym  = type.getSymbol();
			auto       path = DirectSelfContainment(ctx, sym).find();
			if (not path.has_value()) return;
			ctx.log<ClassContainsItselfError>(
				namePosition<pst::Class>(sym, ctx),
				namePosition<pst::Field>(path.value().first_field, ctx),
				std::string(helios::name(sym).strView()),
				std::move(path.value().text)
			);
			query::throwFailed();
		}
	}

	struct IMPLEMENT_QUERY(QueryAbstractTypeLayout, query::QResult<TypeLayout>) {
		static auto provide(Context& ctx, const QKey& key) -> PResult {
			using enum tsh::Kind;
			switch (key.getKind()) {
			case Unit:
				return EmptyTypeLayout(key, ctx);
			case Meta:
				return MetaTypeLayout(tsh::MetaAbstractType(key), ctx);
			case Byte:
				return IntegralTypeLayout(tsh::ByteAbstractType(key), ctx);
			case Bool:
				return IntegralTypeLayout(tsh::BoolAbstractType(key), ctx);
			case Char:
				return IntegralTypeLayout(tsh::CharAbstractType(key), ctx);
			case Integral:
				return IntegralTypeLayout(tsh::IntegralAbstractType(key), ctx);
			case Float:
				return FloatTypeLayout(key, ctx);
			case RawPointer:
				return PointerTypeLayout(tsh::RawPointerAbstractType(key), ctx);
			case Pointer:
				return PointerTypeLayout(tsh::PointerAbstractType(key), ctx);
			case ManyPointer:
				return PointerTypeLayout(tsh::ManyPointerAbstractType(key), ctx);
			case CPointer:
				return PointerTypeLayout(tsh::CPointerAbstractType(key), ctx);
			case Slice:
				return ClassTypeLayout(tsh::SliceAbstractType(key), ctx);
			case Function:
				return FunctionalTypeLayout(key, ctx);
			case StaticArray:
				return StaticArrayTypeLayout(tsh::StaticArrayAbstractType(key), ctx);
			case Variant:
				return VariantTypeLayout(key, ctx);
			case Tuple:
				return ClassTypeLayout(tsh::TupleAbstractType(key), ctx);
			case Class:
				checkClassDoesNotContainItself(tsh::ClassAbstractType(key), ctx);
				return ClassTypeLayout(tsh::ClassAbstractType(key), ctx);
			default:
				CORE_PANIC("Unsupported source type in QueryAbstractTypeLayout.");
			}
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryAbstractTypeLayout)

	struct IMPLEMENT_QUERY(QueryValueTypeLayout, query::QResult<TypeLayout>) {
		static auto provide(Context& ctx, const QKey& key) -> PResult {
			if (key.getRefKind() == tsh::ReferenceKind::Direct) {
				auto copy = ctx.query<QueryAbstractTypeLayout>(key.getType())->valueOrThrow();
				return std::move(copy);
			}
			return PointerTypeLayout(key, ctx);
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryValueTypeLayout)
}
