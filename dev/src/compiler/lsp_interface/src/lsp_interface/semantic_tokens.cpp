// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file semantic_tokens.cpp
 * @brief Classifies the names of a source file by their declarations and the HOUT of the
 * expressions they appear in.
 *
 * Only names are reported. Keywords, literals, operators and comments are left to the client's
 * syntax grammar, and so is every name the analysis could not classify: a wrong semantic type
 * overrides the grammar, so no type is better than a guessed one.
 *
 * Classification only runs queries the compilation runs itself. Every query adds its
 * diagnostics to the context `Compiler::publishDiagnostics` collects them from, so a query of
 * our own would report its errors to the user, twice when the compilation reports them too.
 */
#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/common/element_kind.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/all_class_elements.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/assignment.hpp>
#include <frontend/pst_parser/elements/hierarchy/lists/selector_list.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/all_statements.hpp>
#include <frontend/pst_parser/pst/pst.hpp>
#include <frontend/pst_parser/visitors/pst_visitor.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/hout/origin.hpp>
#include <helios/hout/visitors.hpp>
#include <helios/ls_utils/ls_utils.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <lsp_interface/semantic_tokens.hpp>

#include <base/extend_cpp/variant_match.hpp>

#include <diagnostic/source_position.hpp>
#include <lexer/token.hpp>
#include <query_framework/context/context.hpp>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace duck_ls {
	namespace {
		using TokenType     = lsp::SemanticTokenTypes;
		using TokenModifier = lsp::SemanticTokenModifiers;

		/**
		 * @brief The bit of `modifier` in a token's modifier set: its index in the legend.
		 */
		constexpr lsp::Uint bit(TokenModifier modifier) {
			return lsp::Uint{ 1 } << static_cast<lsp::Uint>(modifier);
		}

		constexpr lsp::Uint DECLARATION = bit(TokenModifier::Declaration);
		constexpr lsp::Uint READONLY    = bit(TokenModifier::Readonly);

		base::Optional<dia::SourcePosition> getOriginPosition(
			const compiler::helios::code::ElementOrigin& origin
		) {
			return origin.getStablePosition().map([](const dia::StablePosition& stable_pos) {
				return stable_pos.getActiveSourcePositionIllegalAccess();
			});
		}

		/**
		 * @brief The type of a constant: a constant holding a type is highlighted as one.
		 */
		TokenType constType(query::Context& ctx, compiler::helios::SymID symbol) {
			auto qresult = ctx.query<compiler::helios::QueryTypeOfSymbol>({ symbol });
			if (qresult->hasFailed()) return TokenType::Variable;
			if (qresult->valueOrPanic().getValueType().getType().getKind()
			    == compiler::tsh::Kind::Meta)
				return TokenType::Type;
			return TokenType::Variable;
		}

		/**
		 * @brief The modifiers of a constant: one holding a value is read-only, one holding a type
		 * is just a name for that type.
		 */
		lsp::Uint constModifiers(TokenType const_type) {
			return const_type == TokenType::Type ? 0 : READONLY;
		}

		struct ClassifiedToken {
			dia::SourcePosition position;
			TokenType           type;
			lsp::Uint           modifiers = 0;
		};

		/**
		 * @brief Represents a token we have identified the semantic meaning of
		 * before we put it in the final result.
		 */
		struct PrecalculatedSemanticToken {
			dia::SourcePosition position;
			TokenType           correct_type;
			lsp::Uint           modifiers = 0;

			/**
			 * @brief Checks if the precalculated token corresponds to the given token based on its
			 * position.
			 */
			[[nodiscard]] bool isPrecalculatedFor(const CRef<lexer::Token>& token) const {
				return token->getPosition().getEnd() == position.getEnd();
			}
		};

		/**
		 * @brief The name after a qualifier: `f` after `stuff.` in `stuff.f`.
		 */
		struct NextName {
			usize start;
			usize end;
		};

		/**
		 * @brief This is the context needed for the PST subtree evaluation.
		 */
		struct TokenContext {
			/// List of tokens we have precalculated so far in the good order.
			std::vector<PrecalculatedSemanticToken> precalculated{};

			/// End offsets of the names the analysis resolved as identifiers. In a qualified name
			/// like `stuff.f` only the last part is one, and its origin starts at the dot: `.f`.
			/// The ends are what it shares with the token, as for the precalculated tokens.
			std::unordered_set<usize> resolved_names{};

			/// Whether we should invoke the semantic analysis for children of the node.
			/// For example, we only analyze the top-level expression and do not call the semantic
			/// analysis for the sub-expressions.
			bool precalculate_for_children = true;

			/**
			 * @brief Get the closest precalculated token (first in the left-to-right order).
			 */
			PrecalculatedSemanticToken& getFirstPrecalculated() { return precalculated.back(); }

			/**
			 * @brief Remove the first precalculated token from the list, after we have used it.
			 */
			void advancePrecalculated() { precalculated.pop_back(); }

			/**
			 * @brief Whether the name starting at `start` qualifies a resolved name, through any
			 * number of qualifiers in between: `ns` in `ns.inner.f` when `f` was resolved.
			 *
			 * A name followed by `.` whose next part was not resolved as an identifier is left
			 * alone: in `foo.x` outside of what the analysis covers, `foo` is a value, not a
			 * namespace.
			 */
			[[nodiscard]] bool isQualifier(
				usize start, const std::unordered_map<usize, NextName>& qualified_by
			) const {
				for (auto it = qualified_by.find(start); it != qualified_by.end();
				     it      = qualified_by.find(it->second.start))
					if (resolved_names.contains(it->second.end)) return true;
				return false;
			}
		};

		struct TokenTopLevelVisitor final: public pst::PstVisitorEmpty {
			static bool supports(pst::Access<pst::LangElement> element) {
				switch (element->getElementKind()) {
				case pst::ElementKind::Import:
				case pst::ElementKind::Using:
				case pst::ElementKind::Namespace:
				case pst::ElementKind::Fun:
				case pst::ElementKind::FunDecl:
				case pst::ElementKind::Variable:
				case pst::ElementKind::Class:
				case pst::ElementKind::ClassMethod:
				case pst::ElementKind::ClassField:
				case pst::ElementKind::Param:
				case pst::ElementKind::Const:
					return true;
				default:
					return false;
				}
			}

			static void precalculateTokens(
				query::Context& ctx, pst::Access<pst::LangElement> element, TokenContext& result
			) {
				TokenTopLevelVisitor visitor(ctx, result.precalculated);
				element->acceptVisitor(visitor);
			}

			TokenTopLevelVisitor(
				query::Context& ctx, std::vector<PrecalculatedSemanticToken>& identified_tokens
			):
				  ctx(ctx),
				  identified_tokens(identified_tokens) {}

			query::Context&                          ctx;
			std::vector<PrecalculatedSemanticToken>& identified_tokens;

			~TokenTopLevelVisitor() override = default;

			void out(dia::SourcePosition position, TokenType correct_type, lsp::Uint modifiers) {
				identified_tokens.push_back(
					{ .position = position, .correct_type = correct_type, .modifiers = modifiers }
				);
			}

			template<typename Name>
			void outName(const Name& name, TokenType correct_type, lsp::Uint modifiers) {
				out(name.illegalAccess().value()->getSourcePosition().illegalAccess(),
				    correct_type,
				    modifiers);
			}

			/**
			 * @brief Marks the dotted prefixes of @p list, nested lists included, as namespaces.
			 */
			template<typename ListType>
			void outSelectorNames(pst::AccessLocked<ListType> list_locked) {
				if_opt_none(list_locked.illegalAccess()) return;
				for (const auto& selector_locked: *list_locked.illegalAccess().value()) {
					if_opt_none(selector_locked.illegalAccess()) continue;
					auto selector = selector_locked.illegalAccess().value();
					for (usize idx = 0; idx < selector->numberOfNames(); idx++)
						// An import refers to a module declared elsewhere.
						outName(selector->getNameByIndex(idx), TokenType::Namespace, 0);
					if (auto nested = selector->getNested()) outSelectorNames(nested.value());
				}
			}

			void visitImport(pst::Access<pst::Import> elem) override {
				outSelectorNames(elem->getSelectors());
			}

			void visitUsing(pst::Access<pst::Using>) override {}

			void visitNamespace(pst::Access<pst::Namespace> elem) override {
				outName(elem->getName(), TokenType::Namespace, DECLARATION);
			}

			void visitClass(pst::Access<pst::Class> elem) override {
				outName(elem->getName(), TokenType::Class, DECLARATION);
			}

			void visitFun(pst::Access<pst::Fun> elem) override {
				outName(elem->getName(), TokenType::Function, DECLARATION);
			}

			void visitFunDecl(pst::Access<pst::FunDecl> elem) override {
				outName(elem->getName(), TokenType::Function, DECLARATION);
			}

			void visitVariable(pst::Access<pst::Variable> elem) override {
				outName(elem->getName(), TokenType::Variable, DECLARATION);
			}

			void visitMethod(pst::Access<pst::Method> elem) override {
				outName(elem->getName(), TokenType::Method, DECLARATION);
			}

			void visitField(pst::Access<pst::Field> elem) override {
				outName(elem->getName(), TokenType::Property, DECLARATION);
			}

			void visitParam(pst::Access<pst::Param> elem) override {
				outName(elem->getName(), TokenType::Parameter, DECLARATION);
			}

			void visitConst(pst::Access<pst::Const> elem) override {
				TokenType token_type = TokenType::Variable;
				auto      symbol     = compiler::helios::ls::getSymbolOfStmt(ctx, elem);
				if (symbol.hasValue()) token_type = constType(ctx, symbol.valueOrPanic());
				outName(elem->getName(), token_type, DECLARATION | constModifiers(token_type));
			}
		};

		using namespace compiler::helios;

		class TokenHoutExprVisitor final: public code::HoutExprVisitorEmpty {
		public:
			static bool supports(pst::Access<pst::LangElement> element) {
				return element.dynamicCast<pst::ExprElement>().has_value()
				    && element.dynamicCast<pst::expr::Assignment>().empty();
			}

			static void precalculateTokens(
				query::Context& ctx, pst::Access<pst::LangElement> element, TokenContext& result
			) {
				auto expr_element = element.dynamicCast<pst::ExprElement>().value();

				// Sub-expressions are never analysed on their own, not even when the expression
				// fails: out of context they resolve differently, and their errors would reach the
				// diagnostics the server publishes.
				result.precalculate_for_children = false;

				auto hout_expr_result = compiler::helios::ls::getHoutExpr(ctx, expr_element);
				if (hout_expr_result->hasFailed()) return;

				auto&                hout_expr = hout_expr_result->valueOrPanic();
				TokenHoutExprVisitor visitor(ctx, result.precalculated, result.resolved_names);
				hout_expr->acceptVisitor(visitor);

				if_opt_some(getOriginPosition(hout_expr->origin), whole_expr_pos) {
					// Filter the results.pre-calculated to only keep the tokens that are inside the
					// expression position. This is needed because things like "default parameter
					// value" are in the HOUT in the call, but their source position is in the
					// function declaration.
					std::erase_if(
						result.precalculated, [&](const PrecalculatedSemanticToken& token) {
							return token.position.getStart() < whole_expr_pos.getStart()
						        || token.position.getEnd() > whole_expr_pos.getEnd();
						}
					);
				}
			}

			TokenHoutExprVisitor(
				query::Context&                          ctx,
				std::vector<PrecalculatedSemanticToken>& identified_tokens,
				std::unordered_set<usize>&               resolved_names
			):
				  ctx(ctx),
				  identified_tokens(identified_tokens),
				  resolved_names(resolved_names) {}

			query::Context&                          ctx;
			std::vector<PrecalculatedSemanticToken>& identified_tokens;
			std::unordered_set<usize>&               resolved_names;
			std::unordered_set<code::HOUTExprID>     visited_reusable_exprs;

			~TokenHoutExprVisitor() override = default;

			void out(
				const code::ElementOrigin& origin, TokenType correct_type, lsp::Uint modifiers = 0
			) {
				if_opt_some(getOriginPosition(origin), position) {
					identified_tokens.push_back(
						{ .position = position, .correct_type = correct_type, .modifiers = modifiers }
					);
				}
			}

			void visitIdentifierExpr(const code::IdentifierExpr& elem) override {
				if_opt_some(getOriginPosition(elem.origin), position) {
					resolved_names.insert(position.getEnd());
				}

				switch (kind(elem.symbol)) {
				case SymbolKind::Namespace:
					out(elem.origin, TokenType::Namespace);
					return;
				case SymbolKind::Function:
				case SymbolKind::FunctionDeclaration:
					out(elem.origin, TokenType::Function);
					return;
				case SymbolKind::Method:
					out(elem.origin, TokenType::Method);
					return;
				case SymbolKind::Parameter:
					out(elem.origin, TokenType::Parameter);
					return;
				case SymbolKind::Class:
					out(elem.origin, TokenType::Class);
					return;
				case SymbolKind::Field:
					out(elem.origin, TokenType::Property);
					return;
				case SymbolKind::Const: {
					const auto const_type = constType(ctx, elem.symbol);
					out(elem.origin, const_type, constModifiers(const_type));
					return;
				}
				default:
					out(elem.origin, TokenType::Variable);
					return;
				}
			}

			void visitReusableExpr(const code::ReusableExpr& elem) override {
				if (!visited_reusable_exprs.insert(elem.inner->getID()).second) return;
				elem.inner->acceptVisitor(*this);
			}

			void visitBinaryOperatorExpr(const code::BinaryOperatorExpr& elem) override {
				elem.lhs->acceptVisitor(*this);
				elem.rhs->acceptVisitor(*this);
			}

			void visitUnaryOperatorExpr(const code::UnaryOperatorExpr& elem) override {
				elem.expr->acceptVisitor(*this);
			}

			void visitTernaryOperatorExpr(const code::TernaryOperatorExpr& elem) override {
				elem.condition->acceptVisitor(*this);
				elem.if_true->acceptVisitor(*this);
				elem.if_false->acceptVisitor(*this);
			}

			void visitChainComparisonExpr(const code::ChainComparisonExpr& elem) override {
				for (const auto& comparison: elem.comparisons) comparison->acceptVisitor(*this);
			}

			void visitTupleExpr(const code::TupleExpr& elem) override {
				for (const auto& item: elem.elements) item->acceptVisitor(*this);
			}

			void visitVariantTypeConstructorExpr(
				const code::VariantTypeConstructorExpr& elem
			) override {
				for (const auto& arg: elem.subtypes) arg->acceptVisitor(*this);
			}

			void visitOptionalTypeConstructorExpr(
				const code::OptionalTypeConstructorExpr& elem
			) override {
				elem.value_type->acceptVisitor(*this);
			}

			void visitCallExpr(const code::CallExpr& elem) override {
				elem.callee->acceptVisitor(*this);
				for (const auto& arg: elem.arguments) arg->acceptVisitor(*this);
			}

			void visitAccessExpr(const code::AccessExpr& elem) override {
				elem.base->acceptVisitor(*this);
				out(elem.origin, TokenType::Property);
			}

			void visitIndexExpr(const code::IndexExpr& elem) override {
				elem.base->acceptVisitor(*this);
				elem.index->acceptVisitor(*this);
			}

			void visitSequenceExpr(const code::SequenceExpr& elem) override {
				for (const auto& item: elem.expressions) item->acceptVisitor(*this);
			}

			void visitRefOfExpr(const code::RefOfExpr& elem) override {
				elem.inner->acceptVisitor(*this);
			}

			void visitPtrOfExpr(const code::PtrOfExpr& elem) override {
				elem.inner->acceptVisitor(*this);
			}

			void visitDerefExpr(const code::DerefExpr& elem) override {
				elem.inner->acceptVisitor(*this);
			}

			void visitCastExpr(const code::CastExpr& elem) override {
				elem.source_expr->acceptVisitor(*this);
			}

			void visitLiftToTypeExpr(const code::LiftToTypeExpr& elem) override {
				elem.value_expr->acceptVisitor(*this);
			}
		};

		/**
		 * @brief Do a precalculation pass for the given node.
		 * @return A new context if some visitor accepted the node and did the precalculation,
		 * or empty optional if no visitor supported the node.
		 */
		base::Optional<TokenContext> precalculateTokensForNode(
			query::Context& ctx, pst::Access<pst::LangElement> elem
		) {
			TokenContext result;

			if (TokenTopLevelVisitor::supports(elem))
				TokenTopLevelVisitor::precalculateTokens(ctx, elem, result);
			else if (TokenHoutExprVisitor::supports(elem))
				TokenHoutExprVisitor::precalculateTokens(ctx, elem, result);
			else
				return {};

			// We have to sort the precalculated tokens, because elements like for example
			// methods have their first argument before the method name, meaning we can't ensure
			// the right order without sorting. But the sorting is not expensive
			// because the number of precalculated tokens is very small.
			std::ranges::sort(
				result.precalculated,
				[](const PrecalculatedSemanticToken& a, const PrecalculatedSemanticToken& b) {
					return a.position.getEnd() > b.position.getEnd();  // bigger first, smaller last
				}
			);
			return result;
		}

		void classifyTokens(
			query::Context&                            ctx,
			pst::AccessLocked<pst::LangElement>        element_locked,
			std::vector<ClassifiedToken>&              result,
			TokenContext&                              token_context,
			std::unordered_set<usize>&                 argument_names,
			const std::unordered_map<usize, NextName>& qualified_by
		) {
			if_opt_none(element_locked.illegalAccess()) return;
			auto element = element_locked.illegalAccess().value();

			// The name of a named argument refers to a parameter of the callee. Nothing in the
			// analysis of the call points back at it, so it would fall to the default of the
			// expression around it; the syntax alone says what it is.
			if_opt_some(element.dynamicCast<pst::CallArgument>(), argument) {
				if_opt_some(argument->getArgName(), arg_name) {
					auto name = arg_name.illegalAccess().value();
					argument_names.insert(name->getSourcePosition().illegalAccess().getStart());
				}
			}

			base::Optional<TokenContext> new_local_context;
			if (token_context.precalculate_for_children)
				new_local_context = precalculateTokensForNode(ctx, element);

			auto& local_context
			    = (new_local_context.has_value()) ? new_local_context.value() : token_context;

			auto emit = [&](const CRef<lexer::Token>& token,
			                base::Optional<TokenType> type,
			                lsp::Uint                 modifiers) {
				if_opt_some(type, known) {
					result.push_back(
						{ .position = token->getPosition(), .type = known, .modifiers = modifiers }
					);
				}
			};

			for (auto sub: element->viewSubElements()) {
				variant_match(sub) {
					variant_case(pst::LangElement::SubToken, token) {
						base::Optional<TokenType> type;
						lsp::Uint                 modifiers = 0;
						if (not local_context.precalculated.empty()
						    && local_context.getFirstPrecalculated().isPrecalculatedFor(token)) {
							// Consumed even when the token is not a name, so that it cannot block
							// the entries after it.
							type      = local_context.getFirstPrecalculated().correct_type;
							modifiers = local_context.getFirstPrecalculated().modifiers;
							local_context.advancePrecalculated();
						} else if (argument_names.contains(token->getPosition().getStart())) {
							type = TokenType::Parameter;
						} else if (
							local_context.isQualifier(token->getPosition().getStart(), qualified_by)
						) {
							type = TokenType::Namespace;
						}
						// Named operators like `as` are lexed as identifiers, but the grammar
						// colours them as the keywords they are.
						if (token->getType() == lexer::Token::Type::Identifier
						    && token->asNamedOperator() == lang_def::NamedOperator::NotAnOperator)
							emit(token, type, modifiers);
					}
					variant_case(pst::LangElement::Child, child) {
						classifyTokens(
							ctx, child, result, local_context, argument_names, qualified_by
						);
					}
					variant_case(pst::LangElement::NamedChild, child) {
						classifyTokens(
							ctx, child.element, result, local_context, argument_names, qualified_by
						);
					}
				}
			}
		}

		/**
		 * @brief Maps the start of every name followed by `.` and another name to that next name,
		 * looking through bracket groups: `stuff` to `f` in `stuff.f()`.
		 */
		void collectQualifiers(
			const lexer::Tokens& tokens, std::unordered_map<usize, NextName>& qualified_by
		) {
			for (usize i = 0; i < tokens.size(); i++) {
				const auto& token = tokens.at(i);
				if (token.isRecursive()) collectQualifiers(token.getRecursive(), qualified_by);
				if (i + 2 >= tokens.size() || !token.isIdentifier()) continue;
				const auto& dot  = tokens.at(i + 1);
				const auto& next = tokens.at(i + 2);
				if (dot.getType() == lexer::Token::Type::Operator && dot.getStrValue() == "."
				    && next.isIdentifier())
					qualified_by.emplace(
						token.getPosition().getStart(),
						NextName{ .start = next.getPosition().getStart(),
						          .end   = next.getPosition().getEnd() }
					);
			}
		}

		/**
		 * @brief Encodes the tokens relative to each other, dropping the ones overlapping a token
		 * before them.
		 */
		lsp::SemanticTokens encode(std::vector<ClassifiedToken>& tokens) {
			std::ranges::stable_sort(tokens, {}, [](const ClassifiedToken& token) {
				return token.position.getStart();
			});

			lsp::SemanticTokens result;
			lsp::Uint           previous_line      = 0;
			lsp::Uint           previous_character = 0;
			usize               covered_until      = 0;

			for (const auto& token: tokens) {
				const usize start = token.position.getStart();
				const usize end   = token.position.getEnd() + 1;
				if (start < covered_until) continue;
				covered_until = end;

				auto [line, column]      = token.position.getStartLineColumn();
				const auto lsp_line      = static_cast<lsp::Uint>(line - 1);
				const auto lsp_character = static_cast<lsp::Uint>(column - 1);
				const auto delta_line    = lsp_line - previous_line;

				result.data.push_back(delta_line);
				result.data.push_back(
					delta_line == 0 ? lsp_character - previous_character : lsp_character
				);
				result.data.push_back(static_cast<lsp::Uint>(end - start));
				result.data.push_back(static_cast<lsp::Uint>(token.type));
				result.data.push_back(token.modifiers);

				previous_line      = lsp_line;
				previous_character = lsp_character;
			}
			return result;
		}
	}

	lsp::SemanticTokensLegend semanticTokensLegend() {
		lsp::SemanticTokensLegend legend;
		for (usize i = 0; i < static_cast<usize>(TokenType::MAX_VALUE); i++)
			legend.tokenTypes.push_back(lsp::SemanticTokenTypesEnum(static_cast<TokenType>(i)));
		for (usize i = 0; i < static_cast<usize>(TokenModifier::MAX_VALUE); i++)
			legend.tokenModifiers.push_back(
				lsp::SemanticTokenModifiersEnum(static_cast<TokenModifier>(i))
			);
		return legend;
	}

	lsp::SemanticTokens collectSemanticTokens(
		query::Context& ctx, base::Ref<compiler::frontend::SourceFile> file, bool analyze
	) {
		// A package that does not parse has no reliable PST: report nothing and let the
		// client's grammar colour the file on its own.
		if (!analyze) return {};

		std::vector<ClassifiedToken> tokens;
		TokenContext                 token_context;
		std::unordered_set<usize>    argument_names;

		std::unordered_map<usize, NextName> qualified_by;
		collectQualifiers(file->getPST()->getFile()->getTokenData().tokens, qualified_by);

		classifyTokens(
			ctx, file->getPST()->getRootElement(), tokens, token_context, argument_names, qualified_by
		);
		return encode(tokens);
	}
}
