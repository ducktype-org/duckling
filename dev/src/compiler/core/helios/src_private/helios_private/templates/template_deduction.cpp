// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "template_deduction.hpp"

#include "template_deduction_internal.hpp"

#include <frontend/pst_parser/elements/hierarchy/class_elements/all_class_elements.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/all_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>
#include <helios_private/symbols/generated_symbol_data.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>
#include <helios_private/templates/templates.hpp>

#include <base/collections/optional.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <hashing/add_to_hash.hpp>
#include <hashing/hashing_algorithms.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <algorithm>
#include <expected>
#include <ranges>
#include <utility>

namespace compiler::helios::templates {
	base::Bit256 TemplateDeductionKey::queryUnstablePerfectHash() const {
		hashing::SHA256 hasher;
		hashing::addToHash(hasher, template_sym_id.queryUnstablePerfectHash());
		hashing::addToHash(hasher, positional_argument_types.size());
		for (const auto& type: positional_argument_types)
			hashing::addToHash(hasher, type.queryUnstablePerfectHash());
		hashing::addToHash(hasher, named_argument_types.size());
		for (const auto& [name, type]: named_argument_types) {
			hashing::addToHash(hasher, name);
			hashing::addToHash(hasher, type.queryUnstablePerfectHash());
		}
		return hasher.finalize();
	}

	namespace {
		/**
		 * @brief The declared parameters of a function, a function declaration or a method.
		 */
		pst::AccessLocked<pst::ParamList> getFunctionLikeParams(
			const pst::Access<pst::LangElement>& function_like
		) {
			switch (function_like->getElementKind()) {
			case pst::ElementKind::Fun:
				return function_like.dynamicCast<pst::Fun>().value()->getParams();
			case pst::ElementKind::FunDecl:
				return function_like.dynamicCast<pst::FunDecl>().value()->getParams();
			case pst::ElementKind::ClassMethod:
				return function_like.dynamicCast<pst::Method>().value()->getParams();
			default:
				CORE_PANIC("Deduction on a template of a non-function");
			}
		}

		/**
		 * @brief Bakes the function template with a placeholder for each of its parameters and
		 * returns the parameters of the baked function.
		 */
		std::expected<std::vector<ParameterPattern>, TemplateDeductionFailure> getParameterPatterns(
			query::Context& ctx, SymID template_sym_id, const TemplateDeclarationSignature& signature
		) {
			using TypeOperator = ctv::CompileTimeValue::TypeOperator;

			TemplateBakeKey key{ .template_sym_id = template_sym_id, .template_arguments = {} };
			for (const auto& [index, parameter]: std::views::enumerate(signature.parameters)) {
				auto param_type = parameter.type.getType();
				switch (param_type.getKind()) {
				case tsh::Kind::Meta: {
					// Where the type is expected we create "placeholder" instance
					// used for deduction.
					const auto placeholder = ctx.query<tsh::QueryTemplateDeductionPlaceholderType>({
						.template_symbol = template_sym_id,
						.parameter_index = base::safeIntConv<usize>(index),
					});
					key.template_arguments.emplace_back(
						tsh::ValueType<>::withDefaultsMut(placeholder)
					);
					break;
				}
				case tsh::Kind::Function: {
					if (param_type == tsh::getTypeOperatorType(ctx)) {
						key.template_arguments.emplace_back(TypeOperator(TypeOperator::Placeholder{
							.template_decl   = template_sym_id,
							.parameter_index = base::safeIntConv<usize>(index) }));
						break;
					}
					[[fallthrough]];
				}
				default: {
					return std::unexpected(TemplateDeductionFailure{
						.reason          = TemplateDeductionFailure::Reason::NonTypeParameter,
						.parameter_index = base::safeIntConv<usize>(index),
						.parameter_name  = parameter.name,
					});
				}
				}
			}

			const SymID baked  = ctx.query<QueryBakeTemplateSymID>(key).valueOrThrow();
			const auto  params = getFunctionLikeParams(stmt(ctx, baked).value()).unlock(ctx);

			std::vector<ParameterPattern> patterns;
			for (auto param_locked: *params) {
				const auto param        = param_locked.unlock(ctx);
				const auto param_symbol = ctx.query<QuerySymbolOfSTMT>({ param }).valueOrThrow();
				patterns.push_back({
					.name = name(param_symbol),
					.type = ctx.query<QueryTypeOfSymbol>({ param_symbol })->valueOrThrow(),
				});
			}
			return patterns;
		}

		/**
		 * @brief The template instance data of @p type, if it is a class baked from a class
		 * template.
		 */
		base::Optional<CRef<TemplateInstanceData>> classTemplateInstanceOf(
			const tsh::AbstractType& type
		) {
			if (type.getKind() != tsh::Kind::Class) return {};
			const auto& instance
				= getSymRef(tsh::ClassAbstractType(type).getSymbol())->maybe_template_instance_data;
			if (not instance.has_value() or not instance->maybe_unbaked_template_symbol.has_value())
				return {};
			return CRef<TemplateInstanceData>{ &*instance };
		}

		/**
		 * @brief The value of the constant holding a template argument of a template instance.
		 */
		const ctv::CompileTimeValue& templateArgumentValue(SymID argument_symbol) {
			return getSymRef(argument_symbol)->getGeneratedData<defgen::GeneratedConstant>()->value;
		}

		bool containsPlaceholder(const tsh::AbstractType& type);

		/**
		 * @brief Whether a placeholder occurs anywhere in the template argument @p value.
		 */
		bool containsPlaceholder(const ctv::CompileTimeValue& value) {
			variant_match(value.getStorage()) {
				variant_case(tsh::ValueType<>, type) { return containsPlaceholder(type.getType()); }
				variant_case(ctv::CompileTimeValue::TypeOperator, type_operator) {
					return base::holds<ctv::CompileTimeValue::TypeOperator::Placeholder>(
						type_operator.kind
					);
				}
				variant_case(ctv::CompileTimeValue::TypeTuple, tuple) {
					return std::ranges::any_of(tuple.getElements(), [](const auto& element) {
						return containsPlaceholder(
							ctv::CompileTimeValue::TypeTuple::elementToCtv(element)
						);
					});
				}
			}
			return false;
		}

		/**
		 * @brief Whether a placeholder occurs anywhere in @p type.
		 * @note This is not a part of the algorithm, it's just an optimisation.
		 */
		bool containsPlaceholder(const tsh::AbstractType& type) {
			const auto any_of = [](const std::vector<tsh::ValueType<>>& types) {
				return std::ranges::any_of(types, [](const tsh::ValueType<>& inner) {
					return containsPlaceholder(inner.getType());
				});
			};

			switch (type.getKind()) {
			case tsh::Kind::TemplateDeductionPlaceholder:
				return true;
			case tsh::Kind::Pointer:
				return containsPlaceholder(tsh::PointerAbstractType(type).getUnderlyingType());
			case tsh::Kind::ManyPointer:
				return containsPlaceholder(tsh::ManyPointerAbstractType(type).getUnderlyingType());
			case tsh::Kind::CPointer:
				return containsPlaceholder(tsh::CPointerAbstractType(type).getUnderlyingType());
			case tsh::Kind::Slice:
				return containsPlaceholder(tsh::SliceAbstractType(type).getElementType().getType());
			case tsh::Kind::StaticArray:
				return containsPlaceholder(
					tsh::StaticArrayAbstractType(type).getElementType().getType()
				);
			case tsh::Kind::Tuple:
				return any_of(tsh::TupleAbstractType(type).getComponents());
			case tsh::Kind::Variant:
				return any_of(tsh::VariantAbstractType(type).getUnderlyingTypes());
			case tsh::Kind::Function: {
				const tsh::FunctionAbstractType function(type);
				return any_of(function.getParameterTypes())
				    or containsPlaceholder(function.getResultType().getType());
			}
			case tsh::Kind::Class: {
				const auto instance = classTemplateInstanceOf(type);
				return instance.has_value()
				   and std::ranges::any_of(
						   instance.value()->template_arguments_symbols,
						   [](SymID argument) {
							   return containsPlaceholder(templateArgumentValue(argument));
						   }
				   );
			}
			default:
				return false;
			}
		}

		/**
		 * @brief One way of matching the parameter types with the argument types: the values found
		 * for the template parameters. A template parameter without a value may be anything.
		 */
		struct Solution final {
			std::vector<base::Optional<ctv::CompileTimeValue>> deduced;
		};

		using Solutions = std::vector<Solution>;

		bool sameValue(const ctv::CompileTimeValue& lhs, const ctv::CompileTimeValue& rhs) {
			return lhs.queryUnstablePerfectHash() == rhs.queryUnstablePerfectHash();
		}

		bool sameDeduced(const Solution& lhs, const Solution& rhs) {
			return std::ranges::equal(lhs.deduced, rhs.deduced, [](const auto& l, const auto& r) {
				return l.has_value() == r.has_value()
				   and (l.empty() or sameValue(l.value(), r.value()));
			});
		}

		bool isUnbound(const Solution& solution) {
			return std::ranges::none_of(solution.deduced, [](const auto& value) {
				return value.has_value();
			});
		}

		bool isComplete(const Solution& solution) {
			return std::ranges::all_of(solution.deduced, [](const auto& value) {
				return value.has_value();
			});
		}

		/**
		 * @brief Matches parameter types with placeholders against argument types and collects
		 * all the solutions of the match.
		 *
		 * The match of one argument with its parameter is strict: a part of the argument which
		 * does not fit the parameter, or two values of the same template parameter, give no
		 * solution. A compound type takes the product of the solutions of its components, a variant
		 * the sum of the products over every assignment of its argument alternatives to its
		 * parameter alternatives. The arguments of the call are joined from left to right; when an
		 * argument agrees with no solution so far, the values found before are kept, and the
		 * coercions of the call report the mismatch.
		 */
		class TemplateArgumentDeducer final {
			using TypeOperator = ctv::CompileTimeValue::TypeOperator;

			static constexpr usize MAX_SOLUTIONS = 64;

			usize     parameter_count;
			Solutions solutions;
			bool      overflowed = false;

			[[nodiscard]] Solutions unbound() const {
				return { Solution{ .deduced = decltype(Solution::deduced)(parameter_count) } };
			}

			[[nodiscard]] Solutions bound(usize parameter_index, ctv::CompileTimeValue value) const {
				auto result                                = unbound();
				result.front().deduced.at(parameter_index) = std::move(value);
				return result;
			}

			/**
			 * @brief Removes the repeated solutions and cuts the list to MAX_SOLUTIONS.
			 */
			void limit(Solutions& list) {
				if (list.size() <= 1) return;
				Solutions unique;
				for (auto& solution: list) {
					const bool repeated = std::ranges::any_of(unique, [&](const Solution& other) {
						return sameDeduced(solution, other);
					});
					if (not repeated) unique.push_back(std::move(solution));
				}
				if (unique.size() > MAX_SOLUTIONS) {
					overflowed = true;
					unique.resize(MAX_SOLUTIONS);
				}
				list = std::move(unique);
			}

			/**
			 * @brief Combines every solution of @p left with every solution of @p right. A pair
			 * with different values of the same template parameter is dropped, unless
			 * @p keep_left is set, in which case the value of @p left is kept.
			 */
			Solutions join(const Solutions& left, const Solutions& right, bool keep_left = false) {
				if (right.size() == 1 and isUnbound(right.front())) return left;
				if (left.size() == 1 and isUnbound(left.front())) return right;
				Solutions joined;
				joined.reserve(left.size() * right.size());
				for (const auto& lhs: left) {
					for (const auto& rhs: right) {
						Solution solution = lhs;
						bool     agrees   = true;
						for (auto&& [mine, theirs]: std::views::zip(solution.deduced, rhs.deduced)) {
							if (not theirs.has_value()) continue;
							if (not mine.has_value())
								mine = theirs;
							else if (not sameValue(mine.value(), theirs.value()))
								agrees = false;
						}
						if (agrees or keep_left) joined.push_back(std::move(solution));
					}
				}
				limit(joined);
				return joined;
			}

			static TypeOperator typeOperatorOf(tsh::ReferenceKind ref_kind) {
				switch (ref_kind) {
				case tsh::ReferenceKind::Direct:
					return TypeOperator::Direct{};
				case tsh::ReferenceKind::Ref:
					return TypeOperator::Ref{};
				case tsh::ReferenceKind::Box:
					return TypeOperator::Box{};
				}
				CORE_UNREACHABLE();
			}

			/**
			 * @brief @p type with the mutability reset, unless it is a `ref`, the only kind of
			 * value whose mutability is a part of the type.
			 */
			static tsh::ValueType<> normalized(const tsh::ValueType<>& type) {
				if (type.getRefKind() == tsh::ReferenceKind::Ref) return type;
				return type.withMutability(tsh::Mutability::Mutable);
			}

			/**
			 * @brief Whether an argument with the reference of @p arg can be passed where the
			 * reference of @p param is expected. An immutable `ref` accepts a mutable one.
			 */
			static bool referenceMatches(const tsh::ValueType<>& param, const tsh::ValueType<>& arg) {
				if (param.getRefKind() != arg.getRefKind()) return false;
				return param.getRefKind() != tsh::ReferenceKind::Ref
				    or param.getMutability() == arg.getMutability()
				    or param.getMutability() == tsh::Mutability::Immutable;
			}

			/**
			 * @brief Matches a `typeoperator` placeholder applied to an operand, like `refkind T`.
			 * The reference kind of the argument determines the operator, and the operand is
			 * matched with the direct argument.
			 */
			Solutions matchTypeOperator(
				const tsh::TemplateDeductionPlaceholderAbstractType& placeholder,
				const tsh::ValueType<>&                              param,
				const tsh::ValueType<>&                              arg,
				bool                                                 top_level
			) {
				if (param.getRefKind() != tsh::ReferenceKind::Direct) return {};
				const auto& operand    = placeholder.getOperand().value();
				const auto  direct_arg = normalized(arg.toDirect());
				return join(
					bound(placeholder.getParameterIndex(), typeOperatorOf(arg.getRefKind())),
					top_level ? deduce(operand, direct_arg) : matchNested(operand, direct_arg)
				);
			}

			/**
			 * @brief Matches a type nested in another one, where the reference kind is a part of
			 * the matched value.
			 */
			Solutions matchNested(const tsh::ValueType<>& param, const tsh::ValueType<>& arg) {
				using enum tsh::TemplateDeductionPlaceholderAbstractType::PlaceholderKind;

				const auto placeholder
					= param.getType().tryAs<tsh::TemplateDeductionPlaceholderAbstractType>();
				if (placeholder.empty()) {
					if (not referenceMatches(param, arg)) return {};
					return matchAbstractType(param.getType(), arg);
				}

				switch (placeholder->getPlaceholderKind()) {
				case RefKind:
					return matchTypeOperator(placeholder.value(), param, arg, false);
				case TemplateType:
					if (param.getRefKind() == tsh::ReferenceKind::Direct)
						return bound(placeholder->getParameterIndex(), normalized(arg));
					if (not referenceMatches(param, arg)) return {};
					return bound(placeholder->getParameterIndex(), normalized(arg.toDirect()));
				}
				CORE_UNREACHABLE();
			}

			/**
			 * @brief Helper to use when we want to match nested each value for example in a tuple
			 * of composite type.
			 */
			Solutions matchEach(
				const std::vector<tsh::ValueType<>>& params,
				const std::vector<tsh::ValueType<>>& args
			) {
				if (params.size() != args.size()) return {};
				auto result = unbound();
				for (const auto& [param, arg]: std::views::zip(params, args))
					result = join(result, matchNested(param, arg));
				return result;
			}

			/**
			 * @brief Matches the alternatives of a variant parameter with the alternatives of a
			 * variant argument. An argument alternative of the same type as a concrete alternative
			 * of the parameter is matched with it, every other one with any pattern alternative.
			 */
			Solutions matchVariant(
				const tsh::VariantAbstractType& param, const tsh::VariantAbstractType& arg
			) {
				std::vector<tsh::ValueType<>>  patterns;
				std::vector<tsh::AbstractType> concrete;
				for (const auto& alternative: param.getUnderlyingTypes())
					if (containsPlaceholder(alternative.getType()))
						patterns.push_back(alternative);
					else
						concrete.push_back(alternative.getType());
				if (patterns.empty()) return {};

				auto result = unbound();
				for (const auto& alternative: arg.getUnderlyingTypes()) {
					if (std::ranges::contains(concrete, alternative.getType())) continue;
					Solutions next;
					for (const auto& pattern: patterns) {
						const auto choice = join(result, matchNested(pattern, alternative));
						next.insert(next.end(), choice.begin(), choice.end());
					}
					limit(next);
					result = std::move(next);
				}
				return result;
			}

			/**
			 * @brief Matches a template argument of a class instance with the corresponding
			 * template argument of another instance of the same class template.
			 */
			Solutions matchTemplateArgument(
				const ctv::CompileTimeValue& param, const ctv::CompileTimeValue& arg
			) {
				if (not containsPlaceholder(param))
					return sameValue(param, arg) ? unbound() : Solutions{};

				variant_match(param.getStorage()) {
					variant_case(tsh::ValueType<>, param_type) {
						const auto arg_type = arg.get<tsh::ValueType<>>();
						if (not arg_type.has_value()) return {};
						return matchNested(param_type, arg_type.value());
					}
					variant_case(TypeOperator, param_operator) {
						const auto arg_operator = arg.get<TypeOperator>();
						if (not arg_operator.has_value()
						    or base::holds<TypeOperator::Placeholder>(arg_operator->kind))
							return {};
						return bound(
							std::get<TypeOperator::Placeholder>(param_operator.kind).parameter_index,
							arg_operator.value()
						);
					}
					variant_case(ctv::CompileTimeValue::TypeTuple, param_tuple) {
						const auto arg_tuple = arg.get<ctv::CompileTimeValue::TypeTuple>();
						if (not arg_tuple.has_value()
						    or param_tuple.getElements().size() != arg_tuple->getElements().size())
							return {};
						auto result = unbound();
						for (const auto& [param_element, arg_element]:
						     std::views::zip(param_tuple.getElements(), arg_tuple->getElements()))
							result = join(
								result,
								matchTemplateArgument(
									ctv::CompileTimeValue::TypeTuple::elementToCtv(param_element),
									ctv::CompileTimeValue::TypeTuple::elementToCtv(arg_element)
								)
							);
						return result;
					}
				}
				return {};
			}

			/**
			 * @brief Matches the template arguments of two instances of the same class template.
			 */
			Solutions matchClassTemplateInstance(
				const tsh::AbstractType& param, const tsh::AbstractType& arg
			) {
				const auto param_instance = classTemplateInstanceOf(param);
				const auto arg_instance   = classTemplateInstanceOf(arg);
				if (not param_instance.has_value() or not arg_instance.has_value()
				    or param_instance.value()->maybe_unbaked_template_symbol
				           != arg_instance.value()->maybe_unbaked_template_symbol)
					return {};

				auto result = unbound();
				for (const auto& [param_argument, arg_argument]: std::views::zip(
						 param_instance.value()->template_arguments_symbols,
						 arg_instance.value()->template_arguments_symbols
					 ))
					result = join(
						result,
						matchTemplateArgument(
							templateArgumentValue(param_argument),
							templateArgumentValue(arg_argument)
						)
					);
				return result;
			}

			/**
			 * @brief Matches the abstract type of the parameter with the one of the argument.
			 * Equal types match, a compound type of the same kind matches component by component,
			 * anything else does not match.
			 */
			Solutions matchAbstractType(
				const tsh::AbstractType& param, const tsh::ValueType<>& arg_symbol
			) {
				const tsh::AbstractType arg = arg_symbol.getType();

				if (param == arg) return unbound();

				if (param.getKind() != arg.getKind()) return {};

				switch (param.getKind()) {
				case tsh::Kind::Variant:
					return matchVariant(
						tsh::VariantAbstractType(param), tsh::VariantAbstractType(arg)
					);
				case tsh::Kind::Pointer:
					return matchNested(
						tsh::PointerAbstractType(param).getPointee(),
						tsh::PointerAbstractType(arg).getPointee()
					);
				case tsh::Kind::ManyPointer:
					return matchNested(
						tsh::ManyPointerAbstractType(param).getPointee(),
						tsh::ManyPointerAbstractType(arg).getPointee()
					);
				case tsh::Kind::CPointer:
					return matchNested(
						tsh::CPointerAbstractType(param).getPointee(),
						tsh::CPointerAbstractType(arg).getPointee()
					);
				case tsh::Kind::Slice:
					return matchNested(
						tsh::SliceAbstractType(param).getElementType(),
						tsh::SliceAbstractType(arg).getElementType()
					);
				case tsh::Kind::StaticArray:
					return matchNested(
						tsh::StaticArrayAbstractType(param).getElementType(),
						tsh::StaticArrayAbstractType(arg).getElementType()
					);
				case tsh::Kind::Tuple:
					return matchEach(
						tsh::TupleAbstractType(param).getComponents(),
						tsh::TupleAbstractType(arg).getComponents()
					);
				case tsh::Kind::Function: {
					const tsh::FunctionAbstractType param_function(param);
					const tsh::FunctionAbstractType arg_function(arg);
					if (param_function.getFunctionKind() != arg_function.getFunctionKind())
						return {};
					return join(
						matchEach(
							param_function.getParameterTypes(), arg_function.getParameterTypes()
						),
						matchNested(param_function.getResultType(), arg_function.getResultType())
					);
				}
				case tsh::Kind::Class:
					return matchClassTemplateInstance(param, arg);
				default:
					return {};
				}
			}

			/**
			 * @brief Matches the type of a function parameter with the type of its argument. The
			 * reference kind of the argument only says how it is passed, so a placeholder at the
			 * top is bound to the bare type of the argument.
			 */
			Solutions deduce(const tsh::ValueType<>& param, const tsh::ValueType<>& arg) {
				using enum tsh::TemplateDeductionPlaceholderAbstractType::PlaceholderKind;

				const auto placeholder
					= param.getType().tryAs<tsh::TemplateDeductionPlaceholderAbstractType>();
				if (placeholder.empty()) return matchAbstractType(param.getType(), arg);

				switch (placeholder->getPlaceholderKind()) {
				case RefKind:
					return matchTypeOperator(placeholder.value(), param, arg, true);
				case TemplateType:
					return bound(
						placeholder->getParameterIndex(),
						tsh::ValueType<>::withDefaultsMut(arg.getType())
					);
				}
				CORE_UNREACHABLE();
			}

			/**
			 * @brief The first template parameter without a value in all of @p list, or else the
			 * first one which is not bound to the same value in all of @p list.
			 */
			[[nodiscard]] usize firstUndetermined(const Solutions& list) const {
				if (list.empty()) return 0;
				for (usize i = 0; i < parameter_count; i++)
					if (std::ranges::none_of(list, [&](const Solution& solution) {
							return solution.deduced.at(i).has_value();
						}))
						return i;
				for (usize i = 0; i < parameter_count; i++) {
					const auto& first = list.front().deduced.at(i);
					if (not first.has_value()) return i;
					const bool determined
						= std::ranges::all_of(list, [&](const Solution& solution) {
							  const auto& value = solution.deduced.at(i);
							  return value.has_value() and sameValue(value.value(), first.value());
						  });
					if (not determined) return i;
				}
				return 0;
			}

		public:
			explicit TemplateArgumentDeducer(usize parameter_count):
				  parameter_count(parameter_count),
				  solutions(unbound()) {}

			/**
			 * @brief Joins the solutions so far with the solutions of matching the next argument
			 * of the call with its parameter. An argument which fits its parameter in no way is
			 * skipped, and one which agrees with no solution so far only adds the values of the
			 * template parameters which are not bound yet.
			 */
			void addArgument(const tsh::ValueType<>& param, const tsh::ValueType<>& arg) {
				if (not containsPlaceholder(param.getType())) return;
				if (solutions.size() == 1 and isComplete(solutions.front())) return;
				const auto argument = deduce(param, arg);
				if (argument.empty()) return;
				auto joined = join(solutions, argument);
				solutions   = joined.empty() ? join(solutions, argument, true) : std::move(joined);
			}

			/**
			 * @brief The deduced template arguments if exactly one solution binds all the template
			 * parameters.
			 */
			[[nodiscard]] std::variant<std::vector<ctv::CompileTimeValue>, NotDetermined> result(
			) const {
				Solutions complete = solutions;
				// We erase those solutions that have some parameter not determined.
				std::erase_if(complete, [](const Solution& solution) {
					return not isComplete(solution);
				});

				if (overflowed or complete.size() != 1) {
					using enum TemplateDeductionFailure::Reason;
					return NotDetermined{
						.reason = overflowed       ? Overflow
						        : complete.empty() ? Undeduced
						                           : Ambiguous,
						.parameter_index
						= firstUndetermined(complete.empty() ? solutions : complete),
					};
				}

				std::vector<ctv::CompileTimeValue> arguments;
				arguments.reserve(parameter_count);
				for (const auto& value: complete.front().deduced)
					arguments.push_back(value.value());
				return arguments;
			}
		};
	}

	std::variant<std::vector<ctv::CompileTimeValue>, NotDetermined> deduceTemplateArguments(
		usize                                                        template_parameter_count,
		const std::vector<ParameterPattern>&                         patterns,
		const std::vector<tsh::ValueType<>>&                         positional_argument_types,
		const std::vector<std::pair<base::StrID, tsh::ValueType<>>>& named_argument_types
	) {
		TemplateArgumentDeducer deducer(template_parameter_count);

		for (const auto& [pattern, arg]: std::views::zip(patterns, positional_argument_types))
			deducer.addArgument(pattern.type, arg);

		for (const auto& [arg_name, arg]: named_argument_types) {
			const auto pattern = std::ranges::find(patterns, arg_name, &ParameterPattern::name);
			if (pattern != patterns.end()) deducer.addArgument(pattern->type, arg);
		}

		return deducer.result();
	}

	struct IMPLEMENT_QUERY(QueryTemplateArgumentDeduction, query::QResult<TemplateDeductionResult>) {
		static auto provide(Context& ctx, const QKey& key) -> PResult {
			CORE_ASSERT(
				isFunctionTemplate(ctx, key.template_sym_id),
				"Template argument deduction on a template of a non-function"
			);

			const auto signature
				= getTemplateDeclarationSignature(ctx, key.template_sym_id).valueOrThrow();

			const auto patterns_result = getParameterPatterns(ctx, key.template_sym_id, signature);
			if (not patterns_result.has_value())
				return TemplateDeductionResult{ patterns_result.error() };
			const auto& patterns = patterns_result.value();

			auto result = deduceTemplateArguments(
				signature.parameters.size(),
				patterns,
				key.positional_argument_types,
				key.named_argument_types
			);
			if (const auto* not_determined = std::get_if<NotDetermined>(&result)) {
				return TemplateDeductionResult{ TemplateDeductionFailure{
					.reason          = not_determined->reason,
					.parameter_index = not_determined->parameter_index,
					.parameter_name = signature.parameters.at(not_determined->parameter_index).name,
				} };
			}

			return TemplateDeductionResult{
				std::get<std::vector<ctv::CompileTimeValue>>(std::move(result))
			};
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTemplateArgumentDeduction);
}
