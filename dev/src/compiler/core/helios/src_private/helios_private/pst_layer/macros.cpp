// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "macros.hpp"

#include <frontend/pst_parser/elements/hierarchy/expressions/all_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/expand_root.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/expand.hpp>
#include <frontend/pst_parser/pst/parsed_pst.hpp>
#include <helios/tsh/queries.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>

#include <base/extend_cpp/variant_match.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/standard_query/query_impl.hpp>

namespace compiler::helios {

	using ExpansionPST = pst::ParsedPST<pst::ExpandRoot>;

	struct IMPLEMENT_QUERY(QueryMacroExpansion, query::QResult<Box<ExpansionPST>>) {
		static auto provide(Context& ctx, const QKey& key) -> PResult {
			auto expand = key.element.unlock(ctx);

			// `expand` accepts either a `str` (char slice) or a `String`, so the expression is
			// coerced to the first of these types that matches.
			auto expand_expr = expand->getValue().unlock(ctx)->getExpr();

			std::vector<tsh::ValueType<>> accepted_types{
				tsh::ValueType<>::direct(tsh::getCharSliceType(ctx))
			};
			if (tsh::isStringTypePresent(ctx))
				accepted_types.push_back(tsh::ValueType<>::direct(tsh::getStringType(ctx)));

			auto expand_hout_qresult
			    = getHoutOfExprWithExpectedTypes(ctx, { expand_expr }, accepted_types);
			if (expand_hout_qresult.hasFailed()) return query::Failed();
			auto expand_hout = std::move(expand_hout_qresult).valueOrThrow();

			auto expand_ctv
			    = ctx.query<QueryEvaluateHOUTExpression>({ expand_hout.ref() }).valueOrThrow();

			auto get_ctv_string_content
			    = [](ctv::CompileTimeValue& ctv) -> base::Optional<base::StrID> {
				v_if_matches(
					ctv.getStorage(), ctv::CompileTimeValue::CharSliceValue, val
				) return val->value;
				v_if_matches(
					ctv.getStorage(), ctv::CompileTimeValue::StringClassValue, val
				) return val->value;
				return {};
			};
			if (auto expand_str_opt = get_ctv_string_content(expand_ctv)) {
				auto expand_str = expand_str_opt.value();
				auto pst        = ExpansionPST::fromExpand(
					expand->getStablePosition(),
					expand_str.strView(),
					makeBox<pst::LangParserContext>(expand->getContext()),

					// This is a little weird, we create a path context hash by hashing the string
					// representation of the expand argument bit256 hash.
					// Note that this is generally correct since hash(hash) keeps all the necessary
					// properties we need, and the expand argument hash includes the bits related to
					// the expand path.
					hashing::ComponentHash({}, expand->getHash().toStringHex())
				);
				bool parse_errors = pst->hasErrors();

				ctx.moveDiagnosticsFrom(*pst->getLoggerMut());
				if (parse_errors) return query::Failed();

				// An expansion without statements (e.g. `expand ""`) parses without errors, but
				// has nothing to compile.
				auto root = pst->getRootElement().unlockOpt(ctx);
				if (!root.has_value() || std::ranges::empty(root.value()->getStatements())) {
					ctx.log<dia::PlaceholderError>(
						"The code in the expand statement contains no statement to expand. An "
						"expand statement must expand to at least one non-empty statement.",
						expand_expr.unlock(ctx)->getStablePosition()
					);
					return query::Failed();
				}

				pst->setAdditionalRootData(
					pst::AdditionalRootData{
						pst::AdditionalRootData::MacroExpansionParent{ .expand_element = expand } }
				);

				return pst;
			} else {
				ctx.log<dia::PlaceholderError>(
					"The expression in expand statements did not evaluate to a string value.",
					expand->getValue().unlock(ctx)->getExpr().unlock(ctx)->getStablePosition()
				);
				return query::Failed();
			}
		}

		static auto extractResult(CRef<query::QResult<Box<ExpansionPST>>> p_result) -> QResult {
			if (p_result->hasFailed())
				return query::Failed{};
			else {
				Ref pst_ref = &p_result->valueOrPanic();
				CORE_ASSERT(
					(*pst_ref)->getLogger()->good(),
					"PST from macro expansion should have been checked for errors in provide()"
				);
				return { (*pst_ref)->getRootElement() };
			}
		}


		QUERY_AUTO_CACHE_CONSTRUCT_BY_LAMBDA(extractResult)
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryMacroExpansion);
}
