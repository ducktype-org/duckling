// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "type_properties.hpp"

#include <frontend/pst_parser/elements/hierarchy/class_elements/field.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/class.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_expr.hpp>
#include <frontend/pst_parser/elements/includes/basic.hpp>
#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/tsh/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/definition_generation/comparison_methods.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/maps.hpp>
#include <base/collections/optional.hpp>

#include <query_framework/standard_query/query_impl.hpp>

#include <algorithm>
#include <unordered_set>
#include <utility>
#include <vector>

namespace compiler::tsh {
	namespace {
		/**
		 * @brief Whether the field is declared with an initializing value, as in `x: i32 = 2;`.
		 */
		bool hasInitializer(query::Context& ctx, const InterfaceElement& field) {
			auto field_pst = helios::maybeSymbolPst(field.getSymbol())
			                     .value()
			                     .unlock(ctx)
			                     .dynamicCast<pst::Field>()
			                     .value();
			return field_pst->getInit().has_value();
		}

		/**
		 * @brief The properties of a type which holds no other types.
		 */
		TypeProperties ofLeafType(const Kind kind) {
			switch (kind) {
			case Kind::Unit:
				return {
					.is_trivially_destructible       = true,
					.is_default_constructible        = true,
					.is_trivially_zero_initializable = false,
					.is_copyable                     = true,
					.is_trivially_copyable           = true,
					.carries_information             = false,
					.supported_comparisons           = ComparisonSupport::all(),
				};
			case Kind::Void:
				return {
					.is_trivially_destructible       = true,
					.is_default_constructible        = false,
					.is_trivially_zero_initializable = false,
					.is_copyable                     = true,
					.is_trivially_copyable           = true,
					.carries_information             = false,
					.supported_comparisons           = ComparisonSupport::all(),
				};
			case Kind::Byte:
			case Kind::Bool:
			case Kind::Char:
			case Kind::Integral:
			case Kind::Float:
			case Kind::RawPointer:
			case Kind::Pointer:
			case Kind::ManyPointer:
			case Kind::CPointer:
				return {
					.is_trivially_destructible       = true,
					.is_default_constructible        = true,
					.is_trivially_zero_initializable = true,
					.is_copyable                     = true,
					.is_trivially_copyable           = true,
					.carries_information             = true,
					.supported_comparisons           = ComparisonSupport::all(),
				};
			// @TODO: #4033 Generate the comparison operators for slices and functions.
			case Kind::Slice:
			// Function values are only pointers to the code of a function, so destroying them is a
			// no-op and copying them is a pointer copy. There is no default function.
			case Kind::Function:
				return {
					.is_trivially_destructible       = true,
					.is_default_constructible        = false,
					.is_trivially_zero_initializable = false,
					.is_copyable                     = true,
					.is_trivially_copyable           = true,
					.carries_information             = true,
					.supported_comparisons           = ComparisonSupport::none(),
				};
			// The meta type is default constructible with the `void` type. Types can be compared
			// for equality, but are not ordered.
			case Kind::Meta:
				return {
					.is_trivially_destructible       = true,
					.is_default_constructible        = true,
					.is_trivially_zero_initializable = false,
					.is_copyable                     = true,
					.is_trivially_copyable           = true,
					.carries_information             = true,
					.supported_comparisons           = ComparisonSupport::equalityOnly(),
				};
			case Kind::Namespace:
			case Kind::Import:
			case Kind::TypeTemplate:
				return {
					.is_trivially_destructible       = true,
					.is_default_constructible        = false,
					.is_trivially_zero_initializable = false,
					.is_copyable                     = false,
					.is_trivially_copyable           = false,
					.carries_information             = true,
					.supported_comparisons           = ComparisonSupport::none(),
				};
			case Kind::Module:
				return {
					.is_trivially_destructible       = false,
					.is_default_constructible        = false,
					.is_trivially_zero_initializable = false,
					.is_copyable                     = false,
					.is_trivially_copyable           = false,
					.carries_information             = true,
					.supported_comparisons           = ComparisonSupport::none(),
				};
			case Kind::StaticArray:
			case Kind::Tuple:
			case Kind::Variant:
			case Kind::Class:
				CORE_PANIC("A type which holds other types is not a leaf type.");
			case Kind::COUNT:
				CORE_UNREACHABLE();
			}
			CORE_UNREACHABLE();
		}

		/**
		 * @brief Computes the properties of a type, all at once, from the properties of the types
		 * it holds.
		 *
		 * Outside a class, the properties of a held type come from `QueryTypeProperties`, so that
		 * each type is computed once. Once inside a class, the walk computes them itself and never
		 * asks the query. A class can hold itself through a `box`, directly or through other
		 * classes, and asking the query would then make the query of the class depend on itself.
		 *
		 * Since the walk goes into classes by itself, it can come back to a class it is still
		 * inside of, like `List` in `class List { value: i64; next: box List; }`. It cannot wait
		 * for the properties of that class, because it is the one computing them. So it assumes
		 * that the class holds nothing (`TypeProperties::neutralProperties()`), which changes
		 * nothing when added to the other parts, and goes on.
		 *
		 * When the walk comes back to `List` along the cycle, assuming that `List` holds nothing
		 * is safe for `List` itself. The properties of `List` are decided by the types it holds,
		 * like the `i64` of `value`. The walk is already inside `List`, so it visits each of
		 * those types anyway, and adds what it finds to the properties of `List`.
		 *
		 * The same assumption is not safe for the classes the walk goes through on its way back
		 * to the class. Take `class A { b: box B; s: S; }` and `class B { a: box A; }`, where `S`
		 * cannot be copied. The walk of `A` goes into `B`, comes back to `A`, and assumes that `A`
		 * holds nothing. So `B` looks copyable, but it is not: copying a `B` copies its `A`, which
		 * copies an `S`. `A` itself still comes out right, because the walk adds `s` to it. The
		 * properties found for `B` are good enough to compute `A`, and only for that.
		 *
		 * That is why, when the walk finishes a class, it checks which classes it assumed to hold
		 * nothing while it was inside that class:
		 * - If there are none, or each of them is the class itself or a class encountered later,
		 *   from inside it, then the walk has finished all of them and added everything they hold.
		 *   So the properties found for the class are the real ones. They are remembered, and used
		 *   whenever the walk reaches the class again.
		 * - If one of them is a class encountered earlier, the walk is still inside that class.
		 *   This is the case of `B` above, which assumed something about `A`. The properties found
		 *   for `B` pretend that `A` has neutral properties, so they are only good for computing
		 *   `A`. They are not remembered, and `B` is walked again the next time it is reached.
		 *
		 * The cost: a class which is not on a cycle is walked once, and so is the class through
		 * which the walk enters a cycle. The other classes of a cycle are walked again for each
		 * way the walk can reach them while it is inside the cycle. A cycle is usually one class
		 * holding itself, like `List`, or a few classes holding each other, so this is cheap.
		 * Many classes which all hold each other would make it slow, as the number of ways
		 * through them grows very quickly with their number. Each query starts a new walk, so
		 * the cost is paid again by every query which walks the same classes.
		 */
		class TypePropertiesWalk final {
		public:
			explicit TypePropertiesWalk(query::Context& ctx): ctx(ctx) {}

			TypeProperties ofType(const AbstractType type) {
				switch (type.getKind()) {
				case Kind::Class:
					return ofClass(type.as<ClassAbstractType>().getSymbol());
				case Kind::Tuple:
					return ofAll(type.as<TupleAbstractType>().getComponents());
				case Kind::StaticArray: {
					const auto array = type.as<StaticArrayAbstractType>();
					if (array.getSize() == 0) return TypeProperties::neutralProperties();
					auto properties = ofValueType(array.getElementType());
					// @TODO: #4033 Generate the comparison operators for arrays.
					properties.supported_comparisons = ComparisonSupport::none();
					return properties;
				}
				case Kind::Variant: {
					auto properties = ofAll(type.as<VariantAbstractType>().getUnderlyingTypes());
					// A variant has to be initialized with one of its alternatives.
					properties.is_default_constructible        = false;
					properties.is_trivially_zero_initializable = false;
					// It stores which of the alternatives it holds.
					properties.carries_information = true;
					// @TODO: #4033 Generate the comparison operators for variants.
					properties.supported_comparisons = ComparisonSupport::none();
					return properties;
				}
				default:
					return ofLeafType(type.getKind());
				}
			}

			TypeProperties ofValueType(const ValueType<>& type) {
				switch (type.getRefKind()) {
				case ReferenceKind::Direct:
					return ofHeldType(type.getType());
				case ReferenceKind::Ref:
					// A reference owns nothing and is stored as a pointer, but it has to be
					// initialized. Comparing references compares the values they point to.
					return {
						.is_trivially_destructible       = true,
						.is_default_constructible        = false,
						.is_trivially_zero_initializable = false,
						.is_copyable                     = true,
						.is_trivially_copyable           = true,
						.carries_information             = true,
						.supported_comparisons = ofHeldType(type.getType()).supported_comparisons,
					};
				case ReferenceKind::Box: {
					// A box is stored as a pointer to the memory it owns, which it has to free.
					// Copying it copies its contents, and comparing it compares them.
					const auto held = ofHeldType(type.getType());
					return {
						.is_trivially_destructible       = false,
						.is_default_constructible        = false,
						.is_trivially_zero_initializable = false,
						.is_copyable                     = held.is_copyable,
						.is_trivially_copyable           = false,
						.carries_information             = true,
						.supported_comparisons           = held.supported_comparisons,
					};
				}
				}
				CORE_UNREACHABLE();
			}

		private:
			query::Context& ctx;
			bool            inside_class = false;

			/**
			 * @brief A stack of the classes the walk is inside of, from the first one it entered
			 * to the one it is in now.
			 */
			std::vector<helios::SymID> classes_being_walked;

			/**
			 * @brief The position, in `classes_being_walked`, of the earliest class the walk has
			 * assumed to have neutral properties since it went into the class it is in now.
			 * Empty if it hasn't assumed anything since then.
			 */
			base::Optional<usize> earliest_assumption;

			/**
			 * @brief The real properties of the classes walked so far, i.e. those which do not
			 * depend on any assumption.
			 */
			base::HashMap<helios::SymID, TypeProperties> walked_classes;

			TypeProperties ofHeldType(const AbstractType type) {
				if (inside_class) return ofType(type);
				return ctx.query<QueryTypeProperties>(type)->valueOrThrow();
			}

			TypeProperties ofAll(const std::vector<ValueType<>>& types) {
				auto properties = TypeProperties::neutralProperties();
				for (const auto& type: types) properties.addPart(ofValueType(type));
				return properties;
			}

			TypeProperties ofClass(const helios::SymID class_sym) {
				if (auto walked = walked_classes.find(class_sym); walked != walked_classes.end())
					return walked->value;

				const auto being_walked = std::ranges::find(classes_being_walked, class_sym);
				if (being_walked != classes_being_walked.end()) {
					assume(static_cast<usize>(being_walked - classes_being_walked.begin()));
					return TypeProperties::neutralProperties();
				}

				inside_class         = true;
				const usize position = classes_being_walked.size();
				classes_being_walked.push_back(class_sym);
				// Set aside the assumptions made before going into this class. They matter to the
				// classes the walk was already in, and are added back below.
				const auto earlier_assumption = resetAssumption();
				const auto properties         = ofClassMembers(class_sym);
				classes_being_walked.pop_back();

				const bool assumed_about_earlier_class
				    = earliest_assumption.has_value() and earliest_assumption.value() < position;
				if (not assumed_about_earlier_class) {
					// Every assumption was about this class or a class the walk went into from it.
					// Those walks are all finished, so these are the real properties of the class.
					walked_classes.put(class_sym, properties);
					earliest_assumption = {};
				}
				if (earlier_assumption.has_value()) assume(earlier_assumption.value());
				return properties;
			}

			/**
			 * @brief Notes that the walk assumed that the class at @p position in
			 * `classes_being_walked` holds nothing.
			 */
			void assume(const usize position) {
				if (earliest_assumption.has_value() and earliest_assumption.value() <= position)
					return;
				earliest_assumption = position;
			}

			/**
			 * @brief Gets the current earliest assumption and replaces it with an empty assumtion.
			 */
			base::Optional<usize> resetAssumption() {
				const auto result   = earliest_assumption;
				earliest_assumption = {};
				return result;
			}

			/**
			 * @brief The properties of a class, computed from its fields and its special members.
			 */
			TypeProperties ofClassMembers(const helios::SymID class_sym) {
				const auto& members
				    = ctx.query<helios::QueryClassDeclarationData>(class_sym)->valueOrThrow().members;

				auto properties = TypeProperties::neutralProperties();
				for (const auto& field: members.getFieldsView()) {
					auto field_properties = ofValueType(field.getType(ctx));
					// The initializing value is used instead of the default one.
					if (hasInitializer(ctx, field)) {
						field_properties.is_default_constructible        = true;
						field_properties.is_trivially_zero_initializable = false;
					}
					properties.addPart(field_properties);
				}

				const auto declares = [&](MemberSpecialKind special_kind) {
					return members.getSpecialElement(special_kind).has_value();
				};
				// A user-defined copy constructor makes the class copyable regardless of its
				// fields, but it runs user code on every copy.
				if (declares(MemberSpecialKind::CopyConstructor)) {
					properties.is_copyable           = true;
					properties.is_trivially_copyable = false;
				}
				// A user-defined destructor runs user code on every destruction.
				if (declares(MemberSpecialKind::UserDestructor))
					properties.is_trivially_destructible = false;
				// A user-defined comparison operator is used instead of the generated one.
				for (const auto& comparison: helios::defgen::COMPARISON_METHODS)
					if (declares(comparison.special_kind))
						properties.supported_comparisons.*comparison.supported = true;
				return properties;
			}
		};

		/**
		 * @brief Finds whether a class contains itself without a `box` or a `ref` in between, which
		 * would give it an infinite size.
		 */
		class DirectSelfContainment final {
		public:
			DirectSelfContainment(query::Context& ctx, helios::SymID class_sym):
				  ctx(ctx),
				  class_sym(class_sym) {}

			bool found() { return ofFields(class_sym); }

		private:
			query::Context&                   ctx;
			helios::SymID                     class_sym;
			std::unordered_set<helios::SymID> visited;

			bool ofFields(helios::SymID sym) {
				return std::ranges::any_of(
					ctx.query<helios::QueryClassDeclarationData>(sym)
						->valueOrThrow()
						.members.getFieldsView(),
					[&](const InterfaceElement& field) { return ofValueType(field.getType(ctx)); }
				);
			}

			bool ofEach(const std::vector<ValueType<>>& types) {
				return std::ranges::any_of(types, [&](const auto& type) {
					return ofValueType(type);
				});
			}

			bool ofValueType(const ValueType<>& type) {
				return type.getRefKind() == ReferenceKind::Direct and ofType(type.getType());
			}

			bool ofType(const AbstractType type) {
				switch (type.getKind()) {
				case Kind::Class: {
					const auto sym = type.as<ClassAbstractType>().getSymbol();
					if (sym == class_sym) return true;
					if (visited.contains(sym)) return false;
					visited.insert(sym);
					return ofFields(sym);
				}
				case Kind::Tuple:
					return ofEach(type.as<TupleAbstractType>().getComponents());
				case Kind::StaticArray:
					return ofValueType(type.as<StaticArrayAbstractType>().getElementType());
				case Kind::Variant:
					return ofEach(type.as<VariantAbstractType>().getUnderlyingTypes());
				default:
					return false;
				}
			}
		};
	}

	TypeProperties getValueTypeProperties(query::Context& ctx, const ValueType<>& type) {
		return TypePropertiesWalk(ctx).ofValueType(type);
	}

	struct IMPLEMENT_QUERY(QueryTypeProperties, QueryTypeProperties_Result) {
		static auto provide(Context& ctx, const QKey type) -> PResult {
			if (type.getKind() == Kind::Class) {
				const auto sym = type.as<ClassAbstractType>().getSymbol();
				if (DirectSelfContainment(ctx, sym).found()) {
					auto class_pst
					    = helios::maybeSymbolPst(sym).value().unlock(ctx).dynamicCast<pst::Class>();
					ctx.log<helios::ClassContainsItselfError>(
						class_pst.value()->getName().unlock(ctx)->getStablePosition(),
						std::string(helios::name(sym).strView())
					);
					query::throwFailed();
				}
			}
			return TypePropertiesWalk(ctx).ofType(type);
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTypeProperties);
}
