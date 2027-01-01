// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "templates.hpp"

#include <frontend/pst_parser/context/lang_parser_context.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/template_stmt.hpp>
#include <frontend/pst_parser/pst/template_expansion_pst.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/pst_layer/pst_parent.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <hashing/add_to_hash.hpp>
#include <hashing/hashing_algorithms.hpp>
#include <query_framework/standard_query/query_impl.hpp>

namespace compiler::helios::templates {

	static_assert(
		std::remove_reference_t<decltype(*std::declval<TemplateBakePSTLinkedData>()
		                                      .postponed_data.get())>::is_always_lock_free,
		"postponed_data atomic should be always lock free"
	);

	base::Bit256 TemplateBakeKey::queryUnstablePerfectHash() const {
		hashing::SHA256 hasher;
		hashing::addToHash(hasher, template_sym_id.queryUnstablePerfectHash());
		hashing::addToHash(hasher, template_arguments.size());

		for (const auto& arg: template_arguments)
			hashing::addToHash(hasher, arg.queryUnstablePerfectHash());

		return hasher.finalize();
	}

	query::QResult<TemplateDeclarationSignature> getTemplateDeclarationSignature(
		query::Context& ctx, SymID template_sym_id
	) {
		CORE_ASSERT(kind(template_sym_id) == SymbolKind::Template, "SymID is not a Template");

		auto pst_statement      = stmt(ctx, template_sym_id).value();
		auto template_statement = pst_statement.dynamicCast<pst::TemplateStmt>().value();

		auto template_params
		    = template_statement->getTemplateDecl().unlockIfLocked(ctx)->getParams().unlockIfLocked(
				ctx
			);

		TemplateDeclarationSignature output;

		for (const auto& param: *template_params) {
			auto param_unlocked = param.unlockIfLocked(ctx);

			auto name = param_unlocked->getName().unlockIfLocked(ctx)->unwrap();

			auto type_expression = param_unlocked->getType();
			auto type_ctv = getTypeCTVFromPST(ctx, type_expression.unlockIfLocked(ctx)->getExpr());
			if (type_ctv.hasFailed()) return query::Failed();

			auto type = type_ctv.valueOrPanic().get<tsh::ValueType<>>().value();

			if (param_unlocked->getValue().has_value()) {
				ctx.log<dia::NotYetImplementedCodeError>(
					"Default values for template parameters are not yet supported",
					param_unlocked->getStablePosition()
				);
				return query::Failed();
			}

			output.parameters.emplace_back(
				TemplateDeclarationSignature::Parameter{
					.name = name,
					.type = type,
				}
			);
		}

		return output;
	}

	bool isFunctionTemplate(SymID id) {
		CORE_ASSERT(kind(id) == SymbolKind::Template, "SymID is not a Template");
		return isFunctionLike(getSymRef(id)->maybe_template_declaration_data->inner_kind);
	}

	/**
	 * @brief Unlocks all the descendants of an element, so the calling query depends on the content
	 * of the whole sub-tree. Needed when the sub-tree is read without unlocking its elements, e.g.
	 * when it is cloned.
	 */
	static void unlockWholeSubTree(query::Context& ctx, pst::Access<pst::LangElement> element) {
		for (const auto& child: element->viewChildren()) {
			auto child_element = child.illegalAccess().value();
			// Elements of one unlock group are the same input, so unlocking the roots is enough.
			if (child_element->getUnlockMode() == pst::UnlockMode::GroupRoot) child.unlock(ctx);
			unlockWholeSubTree(ctx, child_element);
		}
	}

	struct TemplateBakeStorage final {
		SymID baked_template_sym_id;

		// @TODO: #3892 see if anything will have to be changed here
		Box<pst::PST<pst::TemplateStmt>> baked_template_pst;
	};

	void TemplateBakePSTLinkedData::PostponedDataDeleter::del(std::atomic<MRef<PostponedData>>* ptr) {
		// Here we delete both raw pointer allocated with new and the atomic wrapper around it.
		auto data_ptr = ptr->load(std::memory_order_acquire);
		if (data_ptr)
			delete data_ptr.toOpt()->get();  // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
		delete ptr;                          // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
	}

	struct IMPLEMENT_QUERY(QueryBakeTemplateSymID, query::QResult<TemplateBakeStorage>) {
		static std::vector<SymID> bakeTemplateArgumentsSymbols(
			Context&                            ctx,
			const TemplateDeclarationSignature& signature,
			ScopeID                             scope,
			const QKey&                         q_key
		) {
			std::vector<SymID> symbols;

			u64 i = 0;
			for (const auto& param: signature.parameters) {
				auto ctv = q_key.template_arguments.at(i);
				i++;

				CORE_ASSERT(
					ctv.getTypeOfStoredValue(ctx) == param.type,
					"Template argument type does not match template parameter type: ",
					ctv.getTypeOfStoredValue(ctx).toString(),
					" vs ",
					param.type.toString()
				);

				auto const_symbol
				    = ctx.query<defgen::QueryGeneratedSymbol>(defgen::KeyFor_QueryGeneratedSymbol{
						.name                  = param.name,
						.generated_symbol_data = defgen::GeneratedConstant{ std::move(ctv), scope },
					});

				symbols.push_back(const_symbol);
			}

			return symbols;
		}

		static auto provide(Context& ctx, const QKey& key) -> PResult {
			// Most template heavy lifting happens here, and in usage of pst root data.


			CORE_ASSERT(
				kind(key.template_sym_id) == SymbolKind::Template, "SymID is not a Template"
			);

			auto signature_qr = getTemplateDeclarationSignature(ctx, key.template_sym_id);
			if (signature_qr.hasFailed()) return query::Failed();
			const auto& signature = signature_qr.valueOrPanic();


			auto pst_statement      = stmt(ctx, key.template_sym_id).value();
			auto template_statement = pst_statement.dynamicCast<pst::TemplateStmt>().value();

			// This is not an error (but could be for UX sake), as this should be catch at the same
			// level as function overloads:!!
			CORE_ASSERT(
				signature.parameters.size() == key.template_arguments.size(),
				"argument count does not match template parameter count"
			);


			hashing::ComponentHash hash_ctx
			    = hashing::ComponentHash(base::StrID(key.queryUnstablePerfectHash().toStringHex()));


			// Cloning reads the whole template sub-tree, so the baked template depends on all of
			// it (the clone is a generated PST, so it is not an input itself).
			unlockWholeSubTree(ctx, template_statement);

			auto cloned
			    = template_statement->clone().dynamicCast<pst::TemplateStmt>().toOptBox().value();

			auto baked_pst = pst::TemplateExpansionPST<pst::TemplateStmt>::fromElement(
				std::move(cloned), std::move(hash_ctx)
			);


			auto baked_root      = baked_pst->getRootElement().unlock(ctx);
			auto baked_statement = baked_root->getInnerStatement();

			baked_pst->setAdditionalRootData(pst::AdditionalRootData{
				.pst_parent = pst::AdditionalRootData::BakedTemplateParent{
					.template_bake_data = TemplateBakePSTLinkedData{
						.pst_parent_element
						= getPSTElementParent(ctx, template_statement).getAsLangElement(),
						.postponed_data = makeSharedBox<
							std::atomic<MRef<TemplateBakePSTLinkedData::PostponedData>>,
							TemplateBakePSTLinkedData::PostponedDataDeleter>(nullptr), }, }, });

			auto args = bakeTemplateArgumentsSymbols(
				ctx, signature, ctx.query<QueryPrimaryCodeScopeFor>({ baked_root }), key
			);

			// @TODO: #3072 try to improve this.
			// We atomically set postponed_data here,
			// the reason we can't do it in the initial setAdditionalRootData call is because
			// we can't call QueryPrimaryCodeScopeFor(baked_root) without pst_parent_element set (it
			// is needed for relevant scopes be created). At the same time this scope is needed to
			// generate the template argument symbols, so we have to do it in two steps.
			CRef<TemplateBakePSTLinkedData> baked_root_data_pointer
			    = std::any_cast<TemplateBakePSTLinkedData>(
					&baked_root->getAdditionalRootData()
						 .getAs<pst::AdditionalRootData::BakedTemplateParent>()
						 .template_bake_data
				);
			auto prev = baked_root_data_pointer->postponed_data->exchange(
				new TemplateBakePSTLinkedData::PostponedData{
					.unbaked_template_symbol    = key.template_sym_id,
					.template_arguments_symbols = std::move(args),
				},
				std::memory_order_release
			);
			CORE_ASSERT(
				prev == nullptr, "postponed_data should be null before it is set for the first time"
			);

			auto baked_sym_id = ctx.query<QuerySymbolFromPST>(baked_statement).valueOrThrow();

			return TemplateBakeStorage{
				.baked_template_sym_id = baked_sym_id,
				.baked_template_pst    = std::move(baked_pst),
			};


			// Clang tidy fails to model SharedBox here, its almost certainly a false positive,
			// ignoring lines in SharedBox does not work, but ignoring this line works.
			// NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
		}

		// NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)

		QUERY_AUTO_CACHE_CONSTRUCT_BY_LAMBDA([](CRef<PResult> result) -> QResult {
			if (result->hasFailed()) return query::Failed();
			return result->valueOrPanic().baked_template_sym_id;
		})
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryBakeTemplateSymID);

	base::Optional<TemplateBakePSTLinkedData::PostponedData> getTemplateInstanceData(
		query::Context& ctx, pst::Access<pst::LangElement> element
	) {
		const auto parent = element->getParent();
		if (not parent.has_value()) return {};

		const auto parent_element = parent.value().unlock(ctx);
		if (parent_element->getElementKind() != pst::ElementKind::TemplateStmt
		    or not parent_element->hasAdditionalRootData())
			return {};

		const auto* baked_parent = std::get_if<pst::AdditionalRootData::BakedTemplateParent>(
			&parent_element->getAdditionalRootData().pst_parent
		);
		if (baked_parent == nullptr) return {};

		const auto& bake_data
		    = std::any_cast<const TemplateBakePSTLinkedData&>(baked_parent->template_bake_data);
		const auto postponed = bake_data.postponed_data->load(std::memory_order_acquire);
		CORE_ASSERT(
			postponed != nullptr,
			"postponed_data must be set before the symbol of the template instance is created"
		);
		return *postponed;
	}
}
