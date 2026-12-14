// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/variable.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/wrapper_elements/identifier_wrapper.hpp>
#include <helios/ls_utils/ls_utils.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <lsp_interface/inlay_hints.hpp>
#include <lsp_interface/pst_utils.hpp>

#include <base/collections/optional.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/entry/with_context_do.hpp>

#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace duck_ls {

	namespace {

		using namespace compiler::helios;

		/**
		 * @brief A variable declared without a type, as found in the PST.
		 */
		struct UntypedVariable final {
			/// The declaration, to ask HELIOS for the symbol it declares.
			pst::Access<pst::Variable> declaration;
			/// Where the name of the variable is in the file. The hint goes right after it.
			dia::SourcePosition name_position;
		};

		/**
		 * @brief The variables under `root` declared without a type whose names overlap the
		 * range from `first` to `last`, in the order of the file.
		 */
		std::vector<UntypedVariable> untypedVariablesIn(
			pst::Access<pst::LangElement> root, usize first, usize last
		) {
			std::vector<UntypedVariable> found;
			forEachElementIn(root, first, last, [&](pst::Access<pst::LangElement> element) {
				auto variable = element.dynamicCast<pst::Variable>();
				if (variable.empty() || variable.value()->getType().has_value()) return;

				auto name = variable.value()->getName().illegalAccess();
				if (name.empty()) return;

				auto position = name.value()->getSourcePosition().illegalAccess();
				if (overlaps(position, first, last))
					found.push_back({ .declaration = variable.value(), .name_position = position });
			});
			return found;
		}

		/**
		 * @brief The type of the variable `declaration` declares, or empty when HELIOS does not
		 * know it.
		 */
		base::Optional<std::string> typeOfVariable(
			query::Context& ctx, pst::Access<pst::Variable> declaration
		) {
			auto symbol = ls::getSymbolOfStmt(ctx, declaration);
			if (!symbol.hasValue()) return {};

			auto type_result = ctx.query<QueryTypeOfSymbol>({ symbol.valueOrPanic() });
			if (!type_result->hasValue()) return {};

			return type_result->valueOrPanic().getValueType().sourceTypeName(ctx);
		}
	}

	std::vector<Hint> inlayHintsIn(
		base::Ref<compiler::frontend::SourceFile> file, usize first, usize last
	) {
		try {
			auto root = rootOf(file);
			if (root.empty()) return {};
			const auto variables = untypedVariablesIn(root.value(), first, last);

			std::vector<Hint> hints;
			query::utils::withContextDo([&](query::Context& ctx) {
				for (const auto& variable: variables) {
					if (auto type = typeOfVariable(ctx, variable.declaration)) {
						hints.push_back(
							{
								.kind   = Hint::Kind::Type,
								.anchor = variable.name_position,
								.label  = ": " + type.value(),
							}
						);
					}
				}
			});
			return hints;
		} catch (const std::exception& e) {
			std::cerr << "duck_ls: inlay hints failed: " << e.what() << "\n";
			return {};
		}
	}

}
