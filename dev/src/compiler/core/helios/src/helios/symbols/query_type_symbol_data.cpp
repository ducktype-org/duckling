// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "query_type_symbol_data.hpp"

#include <frontend/pst_parser/elements/hierarchy/class_elements/copy_constructor.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/field.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/class.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_expr.hpp>
#include <frontend/pst_parser/elements/includes/basic.hpp>
#include <frontend/pst_parser/visitors/pst_visitor.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/errors/duplicated_definition.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/definition_generation/comparison_methods.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <lang_definitions/key_spec_op.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <unordered_set>

namespace compiler::helios {
	class ClassMixedMemberVisibilityError final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "error",
				     .family        = "type_check",
				     .name          = "class_mixed_member_visibility" };
		}

	public:
		ClassMixedMemberVisibilityError(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}
	};

	ClassMemberSpecifiersResult getClassMemberSpecifiers(query::Context& ctx, SymID sym) {
		auto                                  specifiers = ctx.query<QuerySpecifiersOfSymbol>(sym);
		base::Optional<tsh::MemberVisibility> visibility_opt{};
		bool                                  is_static = false;

		auto is_visiblity_keyword = [](lang_def::Keyword keyword) {
			return keyword == lang_def::Keyword::Private || keyword == lang_def::Keyword::Public
			    || keyword == lang_def::Keyword::Protected;
		};
		auto is_global_keyword
			= [](lang_def::Keyword keyword) { return keyword == lang_def::Keyword::Global; };

		for (auto specifier_locked: *specifiers) {
			auto specifier = specifier_locked.unlock(ctx);
			auto keyword   = specifier->getSpecifier().unlock(ctx)->unwrap();

			if (is_visiblity_keyword(keyword) and visibility_opt.has_value())
				ctx.log<dia::PlaceholderError>(
					"Class visibility specifier is duplicated with another one.",
					specifier->getStablePosition()
				);
			if (is_global_keyword(keyword) and is_static)
				ctx.log<dia::PlaceholderError>(
					"Class global specifier is duplicated with another one.",
					specifier->getStablePosition()
				);
			if (keyword == lang_def::Keyword::Public)
				visibility_opt = tsh::MemberVisibility::Public;
			if (keyword == lang_def::Keyword::Protected)
				visibility_opt = tsh::MemberVisibility::Protected;
			if (keyword == lang_def::Keyword::Private)
				visibility_opt = tsh::MemberVisibility::Private;
			if (keyword == lang_def::Keyword::Global) is_static = true;
		}
		return { .sym = sym, .visibility_opt = visibility_opt, .is_static = is_static };
	}

	struct IMPLEMENT_QUERY(QueryClassDeclarationData, QueryClassDeclarationData_Result) {
		struct ClassDataParser final: pst::PstVisitorPanicky {
			query::Context& ctx;

			ClassDataParser(query::Context& ctx): ctx(ctx) {}

			base::Optional<base::StrID>                         name;
			base::Optional<pst::AccessLocked<pst::ExprElement>> base_class;
			base::Optional<pst::Access<pst::ImplementsList>>    implements;

			void visitClass(pst::Access<pst::Class> stmt) final {
				name = stmt->getName().unlock(ctx)->unwrap();
				if (auto base = stmt->getBase().unlockOpt(ctx))
					base_class = base.value()->getExpr();
				if (auto implements = stmt->getImplements().unlockOpt(ctx))
					this->implements = implements.value();
			}
		};

		static bool hasVisibility(const ClassMemberSpecifiersResult& spec) {
			return spec.visibility_opt.has_value();
		}

		/**
		 * @return the visibility used by the members that declare no visibility specifier, or an
		 * empty optional if every member declares one.
		 */
		static base::Optional<tsh::MemberVisibility> getDefaultMemberVisibility(
			query::Context&                                 ctx,
			pst::Access<pst::Stmt>                          class_stmt,
			const std::vector<ClassMemberSpecifiersResult>& members_specifiers
		) {
			using namespace std::ranges;
			if (all_of(members_specifiers, hasVisibility)) return {};
			if (none_of(members_specifiers, hasVisibility)) return tsh::MemberVisibility::Public;

			auto class_name = class_stmt.dynamicCast<pst::Class>().value()->getName().unlock(ctx);
			auto error = makeBox<ClassMixedMemberVisibilityError>(class_name->getStablePosition());
			for (const auto& spec: members_specifiers) {
				if (hasVisibility(spec)) continue;
				if_opt_some(maybeSymbolPst(spec.sym), member_pst)
					error->addAttachedMessage(makeBox<dia::PlaceholderNote>(
						"Member declared without a visibility specifier.",
						member_pst.unlock(ctx)->getStablePosition()
					));
			}
			ctx.log(std::move(error));
			query::throwFailed();
		}

		static tsh::InterfaceElement::InterfaceElementKind getElementKind(
			SymbolKind kind, ClassMemberSpecifiersResult specifiers
		) {
			using ElementKind = tsh::InterfaceElement::InterfaceElementKind;
			switch (kind) {
			case SymbolKind::Method:
				if (specifiers.is_static) return ElementKind::StaticMethod;
				return ElementKind::Method;
			case SymbolKind::Destructor:
				return ElementKind::Method;
			case SymbolKind::Field:
				if (specifiers.is_static) return ElementKind::StaticField;
				return ElementKind::Field;
			case SymbolKind::Constructor:
				// The only constructor now is a copy constructor which is a static method
				return ElementKind::StaticMethod;
			default:
				return ElementKind::Other;
			}
		}

		/**
		 * @brief The special kind of a user-defined comparison operator, like
		 * `fun ==(rhs: ref T) -> bool`, which replaces the generated one. The right-hand side has
		 * to be taken by `ref` and be of the class type, like `self`, because the generated
		 * comparisons of aggregates pass both fields by `ref`.
		 */
		static tsh::MemberSpecialKind comparisonSpecialKind(query::Context& ctx, SymID sym) {
			const auto* const comparison = std::ranges::find(
				defgen::COMPARISON_METHODS,
				name(sym).strView(),
				&defgen::ComparisonMethodInfo::spelling
			);
			CORE_ASSERT(
				comparison != defgen::COMPARISON_METHODS.end(), "Expected a comparison symbol"
			);

			const auto method_type
				= ctx.query<QueryTypeOfSymbol>(sym)->valueOrThrow().getValueType().getType();
			if (method_type.getKind() != tsh::Kind::Function) return tsh::MemberSpecialKind::None;

			const auto  fn_type = method_type.as<tsh::FunctionAbstractType>();
			const auto& params  = fn_type.getParameterTypes();
			// The parameters are `self` and the right-hand side, both taken by `ref`.
			const auto is_ref = [](const tsh::ValueType<>& param) {
				return param.getRefKind() == tsh::ReferenceKind::Ref;
			};
			if (params.size() == 2 && is_ref(params.at(0)) && is_ref(params.at(1))
			    && params.at(1).getType() == params.at(0).getType()
			    && fn_type.getResultType().getType() == tsh::getBoolType())
				return comparison->special_kind;
			return tsh::MemberSpecialKind::None;
		}

		/**
		 * @brief Whether @p sym is a method that takes nothing but `self` and returns
		 * @p result_type. That is the shape of a user-defined method replacing a generated one
		 * that takes no arguments, like `toString` or `toHash`.
		 */
		static bool isNoArgMethodReturning(
			query::Context& ctx, SymID sym, const tsh::ValueType<>& result_type
		) {
			const auto method_type
				= ctx.query<QueryTypeOfSymbol>(sym)->valueOrThrow().getValueType().getType();
			if (method_type.getKind() != tsh::Kind::Function) return false;

			const auto fn_type = method_type.as<tsh::FunctionAbstractType>();
			// A single parameter means the method has no parameters except `self`.
			return fn_type.getParameterTypes().size() == 1
			    && fn_type.getResultType() == result_type;
		}

		static tsh::MemberSpecialKind specialKind(query::Context& ctx, SymID sym) {
			switch (kind(sym)) {
			case SymbolKind::Destructor:
				return tsh::MemberSpecialKind::UserDestructor;
			case SymbolKind::Constructor: {
				CORE_ASSERT(
					name(sym) == "copy",
					"The only supported constructor in the class is copy constructor"
				);
				return tsh::MemberSpecialKind::CopyConstructor;
			}
			case SymbolKind::Method: {
				// The name is checked first, so that the result type is only resolved when needed:
				// `String` does not exist in no-std builds.
				if (name(sym) == "toString"
				    && isNoArgMethodReturning(
						ctx, sym, tsh::ValueType<>::direct(tsh::getStringType(ctx))
					))
					return tsh::MemberSpecialKind::ToString;
				if (name(sym) == "toHash"
				    && isNoArgMethodReturning(
						ctx,
						sym,
						tsh::ValueType<>::direct(tsh::getIntegralType(
							ctx, 64, tsh::IntegralAbstractType::Signedness::Unsigned
						))
					))
					return tsh::MemberSpecialKind::ToHash;
				const auto* const comparison = std::ranges::find(
					defgen::COMPARISON_METHODS,
					name(sym).strView(),
					&defgen::ComparisonMethodInfo::spelling
				);
				if (comparison != defgen::COMPARISON_METHODS.end())
					return comparisonSpecialKind(ctx, sym);
				return tsh::MemberSpecialKind::None;
			}
			default:
				return tsh::MemberSpecialKind::None;
			}
		}

		/**
		 * @brief Reports a member whose special kind was already taken by an earlier member of the
		 * class, e.g. a second `T.destroy()`, and registers the kind otherwise.
		 * @param seen_special_members The special kinds seen so far, mapped to their first member.
		 * @return `true` if an earlier member already has the special kind of @p member_sym.
		 */
		static bool reportIfSpecialKindTaken(
			query::Context&                               ctx,
			base::HashMap<tsh::MemberSpecialKind, SymID>& seen_special_members,
			SymID                                         member_sym,
			tsh::MemberSpecialKind                        special_kind
		) {
			if (special_kind == tsh::MemberSpecialKind::None) return false;

			auto entry = seen_special_members.find(special_kind);
			if (entry == seen_special_members.end()) {
				seen_special_members.put(special_kind, member_sym);
				return false;
			}

			auto member_pst   = maybeSymbolPst(member_sym);
			auto previous_pst = maybeSymbolPst(entry->value);
			CORE_ASSERT(
				member_pst.has_value() and previous_pst.has_value(),
				"Special members of a class are declared in the source code"
			);

			auto error = makeBox<dia::DuplicatedDefinitionError>(
				name(member_sym).str(), member_pst.value().unlock(ctx)->getStablePosition()
			);
			error->addAttachedMessage(makeBox<dia::PlaceholderNote>(
				"Previous declaration here.", previous_pst.value().unlock(ctx)->getStablePosition()
			));
			ctx.log(std::move(error));
			return true;
		}

		static auto provide(Context& ctx, QKey sym) -> PResult {
			CORE_ASSERT(kind(sym) == SymbolKind::Class, "Symbol is not a class");
			tsh::ClassAbstractType    class_type = ctx.query<tsh::QueryClassType>(sym);
			tsh::TypeInterfaceBuilder members_builder(class_type);

			auto class_stmt       = getSymRef(sym)->stmtCast(ctx).value();
			auto class_body_scope = queryBodyCodeScopeFor(ctx, class_stmt);
			Ref  class_symbols = &ctx.query<QuerySymbolsInScope>(class_body_scope)->valueOrThrow();

			std::vector<ClassMemberSpecifiersResult> members_specifiers
				= (*class_symbols) | std::views::transform([&](SymID member_sym) {
					  return getClassMemberSpecifiers(ctx, member_sym);
				  })
			    | std::ranges::to<std::vector>();

			auto default_visiblity
				= getDefaultMemberVisibility(ctx, class_stmt, members_specifiers);

			base::HashMap<tsh::MemberSpecialKind, SymID> seen_special_members;
			bool                                         has_duplicated_special_member = false;
			for (usize i{ 0 }; i < (*class_symbols).size(); i++) {
				auto member_sym          = (*class_symbols)[i];
				auto specifiers          = members_specifiers[i];
				auto interface_elem_kind = getElementKind(kind(member_sym), specifiers);
				auto member_visibility   = specifiers.visibility_opt.empty()
				                             ? default_visiblity.value()
				                             : specifiers.visibility_opt.value();

				auto member_special_kind = specialKind(ctx, member_sym);

				if (reportIfSpecialKindTaken(
						ctx, seen_special_members, member_sym, member_special_kind
					)) {
					has_duplicated_special_member = true;
					continue;
				}

				members_builder.push(
					member_sym, interface_elem_kind, member_visibility, member_special_kind
				);
			}

			// The members hold at most one member of each special kind.
			if (has_duplicated_special_member) query::throwFailed();

			ClassDeclarationData class_info;
			class_info.members = members_builder.build();

			// Find the name
			auto class_data_parser = ClassDataParser(ctx);
			class_stmt->acceptVisitor(class_data_parser);
			class_info.name = class_data_parser.name.value();

			if_opt_some(class_data_parser.base_class, base) {
				UNPACK_QRESULT(auto ctv =, getTypeCTVFromPST(ctx, base));
				// @TODO: #1630 Raise errors, here, or preferably earlier, if the symbol
				// type of the base class has any specifiers.
				class_info.base = ctv.get<tsh::ValueType<>>()->getType();
				class_info.implements.push_back(ctv.get<tsh::ValueType<>>()->getType());
			}

			if_opt_some(class_data_parser.implements, implements) {
				for (auto&& interface: *implements) {
					UNPACK_QRESULT(
						auto ctv =, getTypeCTVFromPST(ctx, interface.unlock(ctx)->getExpr())
					);
					// @TODO: #1630 Raise errors, here, or preferably earlier, if the symbol
					// type of the base class has any specifiers.
					class_info.implements.push_back(ctv.get<tsh::ValueType<>>()->getType());
				}
			}

			return class_info;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryClassDeclarationData);

	namespace {
		/**
		 * @brief The type properties stored in `ClassSymbolData`.
		 */
		enum class TypeProperty : uint8_t {
			DefaultConstructible,
			TriviallyZeroInitializable,
			Copyable,
			TriviallyCopyable,
			TriviallyDestructible,
			CarriesInformation,
		};

		/**
		 * @brief Whether the field is declared with an initializing value, as in `x: i32 = 2;`.
		 */
		bool hasInitializer(query::Context& ctx, const tsh::InterfaceElement& field) {
			auto field_pst = maybeSymbolPst(field.getSymbol())
			                     .value()
			                     .unlock(ctx)
			                     .dynamicCast<pst::Field>()
			                     .value();
			return field_pst->getInit().has_value();
		}

		/**
		 * @brief Decides a type property of a class by walking the types reachable from it.
		 *
		 * Carrying information holds when it holds for any of the reachable types, and every other
		 * property holds when it holds for all of them. So a class which is reached again, e.g.
		 * through a `box` to itself, gives the neutral value: `false` for the former and `true` for
		 * the latter. Its own part in the answer is decided where it was reached first.
		 *
		 * @note Classes are read only through `QueryClassDeclarationData`, never through
		 * `QueryClassSymbolData`, so that the property of a class never asks for itself. The
		 * kinds of types which contain other types follow the rules of their `AbstractTypeImpl`,
		 * and the types of any other kind are asked directly.
		 */
		class TypePropertyTraversal {
		public:
			TypePropertyTraversal(query::Context& ctx, TypeProperty property):
				  ctx(ctx),
				  property(property) {}

			bool ofClass(SymID class_sym) {
				if (not visited.insert(class_sym).second) return neutral();

				const auto& members
					= ctx.query<QueryClassDeclarationData>(class_sym)->valueOrThrow().members;
				auto       fields   = members.getFieldsView();
				const auto declares = [&](tsh::MemberSpecialKind special_kind) {
					return members.getSpecialElement(special_kind).has_value();
				};
				const auto of_field = [&](const tsh::InterfaceElement& field) {
					return ofValueType(field.getType(ctx));
				};

				using enum TypeProperty;
				using std::ranges::all_of;
				switch (property) {
				case DefaultConstructible:
					// Each field either has an initializing value, or is default constructible.
					return all_of(fields, [&](const auto& field) {
						return hasInitializer(ctx, field) or of_field(field);
					});
				case TriviallyZeroInitializable:
					return all_of(fields, [&](const auto& field) {
						return not hasInitializer(ctx, field) and of_field(field);
					});
				case Copyable:
					// A user-defined copy constructor makes the class copyable regardless of its
					// fields.
					return declares(tsh::MemberSpecialKind::CopyConstructor)
					    or all_of(fields, of_field);
				case TriviallyCopyable:
					// A user-defined copy constructor runs user code on every copy.
					return not declares(tsh::MemberSpecialKind::CopyConstructor)
					   and all_of(fields, of_field);
				case TriviallyDestructible:
					// A user-defined destructor runs user code on every destruction.
					return not declares(tsh::MemberSpecialKind::UserDestructor)
					   and all_of(fields, of_field);
				case CarriesInformation:
					return std::ranges::any_of(fields, of_field);
				}
				CORE_UNREACHABLE();
			}

		private:
			query::Context&           ctx;
			TypeProperty              property;
			std::unordered_set<SymID> visited;

			bool neutral() const { return property != TypeProperty::CarriesInformation; }

			bool ofEach(const std::vector<tsh::ValueType<>>& types) {
				const auto of_type
					= [&](const tsh::ValueType<>& type) { return ofValueType(type); };
				if (property == TypeProperty::CarriesInformation)
					return std::ranges::any_of(types, of_type);
				return std::ranges::all_of(types, of_type);
			}

			bool ofValueType(const tsh::ValueType<>& type) {
				using enum TypeProperty;
				switch (type.getRefKind()) {
				case tsh::ReferenceKind::Direct:
					return ofType(type.getType());
				case tsh::ReferenceKind::Ref:
					// A reference owns nothing and is stored as a pointer, but it has to be
					// initialized.
					return property != DefaultConstructible
					   and property != TriviallyZeroInitializable;
				case tsh::ReferenceKind::Box:
					// A box is stored as a pointer to the memory it owns, and copying it copies
					// its contents.
					if (property == Copyable) return ofType(type.getType());
					return property == CarriesInformation;
				}
				CORE_UNREACHABLE();
			}

			bool ofType(const tsh::AbstractType type) {
				using enum TypeProperty;
				switch (type.getKind()) {
				case tsh::Kind::Class:
					return ofClass(type.as<tsh::ClassAbstractType>().getSymbol());
				case tsh::Kind::Tuple:
					return ofEach(type.as<tsh::TupleAbstractType>().getComponents());
				case tsh::Kind::StaticArray: {
					const auto array = type.as<tsh::StaticArrayAbstractType>();
					if (array.getSize() == 0) return neutral();
					if (property == TriviallyDestructible or property == CarriesInformation)
						return ofType(array.getElementType().getType());
					return ofValueType(array.getElementType());
				}
				case tsh::Kind::Variant:
					// A variant has to be initialized with one of its alternatives.
					if (property == DefaultConstructible or property == TriviallyZeroInitializable)
						return false;
					if (property == CarriesInformation) return true;
					return ofEach(type.as<tsh::VariantAbstractType>().getUnderlyingTypes());
				default:
					return ofLeafType(type);
				}
			}

			/**
			 * @brief The property of a type which cannot contain a class.
			 */
			bool ofLeafType(const tsh::AbstractType type) const {
				using enum TypeProperty;
				switch (property) {
				case DefaultConstructible:
					return type.isDefaultConstructible(ctx);
				case TriviallyZeroInitializable:
					return type.isTriviallyZeroInitializable(ctx);
				case Copyable:
					return type.isCopyable(ctx);
				case TriviallyCopyable:
					return type.isTriviallyCopyable(ctx);
				case TriviallyDestructible:
					return type.isTriviallyDestructible(ctx);
				case CarriesInformation:
					return type.carriesInformation(ctx);
				}
				CORE_UNREACHABLE();
			}
		};

		/**
		 * @brief Finds whether a class contains itself without a `box` or a `ref` in between, which
		 * would give it an infinite size.
		 */
		class DirectSelfContainment {
		public:
			DirectSelfContainment(query::Context& ctx, SymID class_sym):
				  ctx(ctx),
				  class_sym(class_sym) {}

			bool found() { return ofFields(class_sym); }

		private:
			query::Context&           ctx;
			SymID                     class_sym;
			std::unordered_set<SymID> visited;

			bool ofFields(SymID sym) {
				return std::ranges::any_of(
					ctx.query<QueryClassDeclarationData>(sym)->valueOrThrow().members.getFieldsView(
					),
					[&](const tsh::InterfaceElement& field) {
						return ofValueType(field.getType(ctx));
					}
				);
			}

			bool ofEach(const std::vector<tsh::ValueType<>>& types) {
				return std::ranges::any_of(types, [&](const auto& type) {
					return ofValueType(type);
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
					return visited.insert(sym).second and ofFields(sym);
				}
				case tsh::Kind::Tuple:
					return ofEach(type.as<tsh::TupleAbstractType>().getComponents());
				case tsh::Kind::StaticArray: {
					const auto array = type.as<tsh::StaticArrayAbstractType>();
					return array.getSize() > 0 and ofValueType(array.getElementType());
				}
				case tsh::Kind::Variant:
					return ofEach(type.as<tsh::VariantAbstractType>().getUnderlyingTypes());
				default:
					return false;
				}
			}
		};
	}

	struct IMPLEMENT_QUERY(QueryClassSymbolData, QueryClassSymbolData_Result) {
		static auto provide(Context& ctx, QKey sym) -> PResult {
			CORE_ASSERT(kind(sym) == SymbolKind::Class, "Symbol is not a class");
			if (DirectSelfContainment(ctx, sym).found()) {
				auto class_pst = maybeSymbolPst(sym).value().unlock(ctx).dynamicCast<pst::Class>();
				ctx.log<dia::PlaceholderError>(
					"A class cannot contain itself directly, as it would have an infinite size. "
					"Use a `box` to store it behind a pointer.",
					class_pst.value()->getName().unlock(ctx)->getStablePosition()
				);
				query::throwFailed();
			}

			const auto holds = [&](TypeProperty property) {
				return TypePropertyTraversal(ctx, property).ofClass(sym);
			};

			using enum TypeProperty;
			return ClassSymbolData{
				.is_trivially_destructible       = holds(TriviallyDestructible),
				.is_default_constructible        = holds(DefaultConstructible),
				.is_trivially_zero_initializable = holds(TriviallyZeroInitializable),
				.is_copyable                     = holds(Copyable),
				.is_trivially_copyable           = holds(TriviallyCopyable),
				.carries_information             = holds(CarriesInformation),
			};
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryClassSymbolData);

	struct IMPLEMENT_QUERY(QueryTupleTypeData, QueryTupleTypeData_Result) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			TupleTypeData tuple_info;

			const auto& components = key.getComponents();
			tuple_info.members.reserve(components.size());
			for (usize order = 0; order < components.size(); order++) {
				tuple_info.members.push_back(ctx.query<defgen::QueryGeneratedSymbol>(
					{ // Tuple field names are _1, _2, ...
				      // Starting from 1, not 0!
				      .name                  = base::StrID{ base::strConcat("_", order + 1) },
				      .generated_symbol_data = defgen::Field{ .parent_type = key, .index = order } }
				));
			}

			return tuple_info;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTupleTypeData);

	struct IMPLEMENT_QUERY(QuerySliceTypeData, SliceTypeData) {
		static auto provide(Context& ctx, const QKey key) -> PResult {
			// The fields of a slice type are always `ptr` and `len`, in that order.
			SymID ptr = ctx.query<defgen::QueryGeneratedSymbol>(
				{ .name                  = base::StrID{ "ptr" },
			      .generated_symbol_data = defgen::Field{ .parent_type = key, .index = 0 } }
			);
			SymID len = ctx.query<defgen::QueryGeneratedSymbol>(
				{ .name                  = base::StrID{ "len" },
			      .generated_symbol_data = defgen::Field{ .parent_type = key, .index = 1 } }
			);

			return SliceTypeData{ .ptr = ptr, .len = len };
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QuerySliceTypeData);

}
