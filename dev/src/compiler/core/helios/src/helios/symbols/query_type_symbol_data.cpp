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
#include <helios/tsh/read_only_view.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/errors/duplicated_definition.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/definition_generation/comparison_methods.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <lang_definitions/key_spec_op.hpp>
#include <query_framework/standard_query/query_impl.hpp>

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
		bool                                  is_static                = false;
		bool                                  has_duplicated_specifier = false;

		auto is_visiblity_keyword = [](lang_def::Keyword keyword) {
			return keyword == lang_def::Keyword::Private || keyword == lang_def::Keyword::Public
			    || keyword == lang_def::Keyword::Protected;
		};
		auto is_global_keyword
		    = [](lang_def::Keyword keyword) { return keyword == lang_def::Keyword::Global; };

		for (auto specifier_locked: *specifiers) {
			auto specifier = specifier_locked.unlock(ctx);
			auto keyword   = specifier->getSpecifier().unlock(ctx)->unwrap();

			if (is_visiblity_keyword(keyword) and visibility_opt.has_value()) {
				ctx.log<dia::PlaceholderError>(
					"Class visibility specifier is duplicated with another one.",
					specifier->getStablePosition()
				);
				has_duplicated_specifier = true;
			}
			if (is_global_keyword(keyword) and is_static) {
				ctx.log<dia::PlaceholderError>(
					"Class global specifier is duplicated with another one.",
					specifier->getStablePosition()
				);
				has_duplicated_specifier = true;
			}
			if (keyword == lang_def::Keyword::Public)
				visibility_opt = tsh::MemberVisibility::Public;
			if (keyword == lang_def::Keyword::Protected)
				visibility_opt = tsh::MemberVisibility::Protected;
			if (keyword == lang_def::Keyword::Private)
				visibility_opt = tsh::MemberVisibility::Private;
			if (keyword == lang_def::Keyword::Global) is_static = true;
		}
		if (has_duplicated_specifier) query::throwFailed();
		return { .sym = sym, .visibility_opt = visibility_opt, .is_static = is_static };
	}

	struct IMPLEMENT_QUERY(QueryClassSymbolData, QueryClassSymbolData_Result) {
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
				if_opt_some(maybeSymbolPst(spec.sym), member_pst) error->addAttachedMessage(
					makeBox<dia::PlaceholderNote>(
						"Member declared without a visibility specifier.",
						member_pst.unlock(ctx)->getStablePosition()
					)
				);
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
						tsh::ValueType<>::direct(
							tsh::getIntegralType(
								ctx, 64, tsh::IntegralAbstractType::Signedness::Unsigned
							)
						)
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
		 * @brief The members of a class that change how it is constructed, copied and destroyed.
		 * @note These are collected from the members of the class rather than from the `defgen`
		 * helpers, because those ask for the `ClassSymbolData` that is being built here.
		 */
		struct UserDefinedMembers {
			bool has_copy_constructor = false;
			bool has_destructor       = false;
		};

		static void collectUserDefinedMember(
			tsh::MemberSpecialKind special_kind, UserDefinedMembers& user_members
		) {
			if (special_kind == tsh::MemberSpecialKind::CopyConstructor)
				user_members.has_copy_constructor = true;
			if (special_kind == tsh::MemberSpecialKind::UserDestructor)
				user_members.has_destructor = true;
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
			error->addAttachedMessage(
				makeBox<dia::PlaceholderNote>(
					"Previous declaration here.",
					previous_pst.value().unlock(ctx)->getStablePosition()
				)
			);
			ctx.log(std::move(error));
			return true;
		}

		/**
		 * @brief Whether the field is declared with an initializing value, as in `x: i32 = 2;`.
		 */
		static bool hasInitializer(query::Context& ctx, const tsh::InterfaceElement& field) {
			auto field_pst = maybeSymbolPst(field.getSymbol())
			                     .value()
			                     .unlock(ctx)
			                     .dynamicCast<pst::Field>()
			                     .value();
			return field_pst->getInit().has_value();
		}

		/**
		 * @brief A class is default constructible when each of its fields either has an
		 * initializing value, or is of a default constructible type.
		 */
		static bool isDefaultConstructible(
			query::Context& ctx, const tsh::TypeInterface& class_interface
		) {
			return std::ranges::all_of(
				class_interface.getFieldsView(), [&](const tsh::InterfaceElement& field) {
					return hasInitializer(ctx, field)
				        or field.getType(ctx).isDefaultConstructible(ctx);
				}
			);
		}

		/**
		 * @brief A class is trivially zero initializable when none of its fields has an
		 * initializing value, and all of them are trivially zero initializable.
		 */
		static bool isTriviallyZeroInitializable(
			query::Context& ctx, const tsh::TypeInterface& class_interface
		) {
			return std::ranges::all_of(class_interface.getFieldsView(), [&](const auto& field) {
				return not hasInitializer(ctx, field)
				   and field.getType(ctx).isTriviallyZeroInitializable(ctx);
			});
		}

		/**
		 * @brief A user-defined copy constructor makes the class copyable regardless of its
		 * fields, otherwise all of its fields have to be copyable.
		 */
		static bool isCopyable(
			query::Context&           ctx,
			const tsh::TypeInterface& class_interface,
			UserDefinedMembers        user_members
		) {
			if (user_members.has_copy_constructor) return true;

			return std::ranges::all_of(class_interface.getFieldsView(), [&](const auto& field) {
				return field.getType(ctx).isCopyable(ctx);
			});
		}

		/**
		 * @brief A user-defined copy constructor means copies must run user code, so the class is
		 * never trivially copyable. Otherwise all of its fields have to be trivially copyable.
		 */
		static bool isTriviallyCopyable(
			query::Context&           ctx,
			const tsh::TypeInterface& class_interface,
			UserDefinedMembers        user_members
		) {
			if (user_members.has_copy_constructor) return false;

			return std::ranges::all_of(class_interface.getFieldsView(), [&](const auto& field) {
				return field.getType(ctx).isTriviallyCopyable(ctx);
			});
		}

		/**
		 * @brief Whether a copy of this class may carry a `ref mut` out of it.
		 */
		static bool copyCarriesRefSliceMut(
			query::Context&           ctx,
			const tsh::TypeInterface& class_interface,
			UserDefinedMembers        user_members
		) {
			// A class with a user-defined copy constructor gets the copied value as an immutable
			// `ref`, so the references it reads out of it are read-only too and they cannot carry a
			// `ref mut` out of the copied value, thus if a class has a copy constructor then the
			// copy will never carry a `ref mut` out of the class.
			if (user_members.has_copy_constructor) return false;

			// Otherwise the class is copied field by field, we may copy the `ref mut` out of it if
			// a copy of any of its fields does so.
			return std::ranges::any_of(class_interface.getFieldsView(), [&](const auto& field) {
				return field.getType(ctx).copyCarriesRefSliceMut(ctx);
			});
		}

		/**
		 * @brief A user-defined destructor means destruction runs user code, so the class is never
		 * trivially destructible. Otherwise the destructor is a no-op only when all of the fields
		 * are trivially destructible.
		 */
		static bool isTriviallyDestructible(
			query::Context&           ctx,
			const tsh::TypeInterface& class_interface,
			UserDefinedMembers        user_members
		) {
			if (user_members.has_destructor) return false;

			return std::ranges::all_of(class_interface.getFieldsView(), [&](const auto& field) {
				return field.getType(ctx).isTriviallyDestructible(ctx);
			});
		}

		/**
		 * @brief A class carries information when at least one of its fields does. A reference or
		 * a box field always does, as it is stored as a pointer. So a class without fields, or
		 * with only `()` or empty-class fields, carries no information, like `()`.
		 */
		static bool carriesInformation(
			query::Context& ctx, const tsh::TypeInterface& class_interface
		) {
			return std::ranges::any_of(class_interface.getFieldsView(), [&](const auto& field) {
				const auto field_type = field.getType(ctx);
				return field_type.getRefKind() != tsh::ReferenceKind::Direct
				    || field_type.getType().carriesInformation(ctx);
			});
		}

		/**
		 * @brief Push the compiler-generated constructors of the class into its interface.
		 */
		static void pushConstructors(
			query::Context&            ctx,
			tsh::TypeInterfaceBuilder& interface_builder,
			tsh::ClassAbstractType     class_type,
			bool                       is_default_constructible
		) {
			using ElementKind = tsh::InterfaceElement::InterfaceElementKind;

			auto generated_constructor = [&](defgen::Constructor::Kind kind) {
				return ctx.query<defgen::QueryGeneratedSymbol>({
					.name = name(class_type.getSymbol()),
					.generated_symbol_data = defgen::Constructor{ .type = class_type, .kind = kind },
				});
			};

			interface_builder.push(
				generated_constructor(defgen::Constructor::Kind::Implicit),
				ElementKind::StaticMethod,
				tsh::MemberVisibility::Public,
				tsh::MemberSpecialKind::Constructor
			);

			if (not is_default_constructible) return;

			interface_builder.push(
				generated_constructor(defgen::Constructor::Kind::Default),
				ElementKind::StaticMethod,
				tsh::MemberVisibility::Public,
				tsh::MemberSpecialKind::ParameterlessConstructor
			);
		}

		static auto provide(Context& ctx, QKey sym) -> PResult {
			CORE_ASSERT(kind(sym) == SymbolKind::Class, "Symbol is not a class");
			tsh::ClassAbstractType    class_type = ctx.query<tsh::QueryClassType>(sym);
			tsh::TypeInterfaceBuilder interface_builder(class_type);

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

			ClassSymbolData                              class_info;
			UserDefinedMembers                           user_members;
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

				collectUserDefinedMember(member_special_kind, user_members);
				if (reportIfSpecialKindTaken(
						ctx, seen_special_members, member_sym, member_special_kind
					)) {
					has_duplicated_special_member = true;
					continue;
				}

				interface_builder.push(
					member_sym, interface_elem_kind, member_visibility, member_special_kind
				);
			}

			// The interface holds at most one member of each special kind.
			if (has_duplicated_special_member) query::throwFailed();

			auto tmp_interface = interface_builder.build();

			class_info.is_default_constructible = isDefaultConstructible(ctx, tmp_interface);
			class_info.is_trivially_zero_initializable
			    = isTriviallyZeroInitializable(ctx, tmp_interface);
			class_info.is_copyable = isCopyable(ctx, tmp_interface, user_members);
			class_info.is_trivially_copyable
			    = isTriviallyCopyable(ctx, tmp_interface, user_members);
			class_info.copy_carries_ref_mut
			    = copyCarriesRefSliceMut(ctx, tmp_interface, user_members);
			class_info.is_trivially_destructible
			    = isTriviallyDestructible(ctx, tmp_interface, user_members);
			class_info.carries_information = carriesInformation(ctx, tmp_interface);

			pushConstructors(
				ctx, interface_builder, class_type, class_info.is_default_constructible
			);

			class_info.declared_interface = interface_builder.build();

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

	SymID fieldInType(query::Context& ctx, const SymID field, const tsh::AbstractType& type) {
		const auto& generated = getSymRef(field)->maybe_generated_data;
		if (not generated.has_value() or not v_matches(generated.value(), defgen::Field))
			return field;

		const auto& [parent_type, index] = v_get(generated.value(), defgen::Field);
		if (parent_type == type) return field;

		// Only a type which differs in the view access is allowed here.
		CORE_ASSERT(
			tsh::withReadOnlyViews(ctx, tsh::ValueType<>::direct(parent_type))
		        == tsh::withReadOnlyViews(ctx, tsh::ValueType<>::direct(type)),
			"A field of `",
			parent_type.toString(),
			"` is accessed on a place of an unrelated type `",
			type.toString(),
			"`"
		);

		switch (type.getKind()) {
		case tsh::Kind::Tuple:
			return ctx.query<QueryTupleTypeData>(type.as<tsh::TupleAbstractType>())
			    ->valueOrThrow()
			    .members.at(index);
		case tsh::Kind::Slice: {
			const auto slice = ctx.query<QuerySliceTypeData>(type.as<tsh::SliceAbstractType>());
			return index == 0 ? slice->ptr : slice->len;
		}
		default:
			CORE_PANIC("Only the fields of tuples and slices are generated for every type.");
		}
	}

}
