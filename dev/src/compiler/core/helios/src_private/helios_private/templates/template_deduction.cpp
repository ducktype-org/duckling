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
		 * @brief The names and types of the parameters of the function baked as @p baked.
		 */
		std::vector<ParameterPattern> getBakedParameters(query::Context& ctx, SymID baked) {
			const auto params = getFunctionLikeParams(stmt(ctx, baked).value()).unlock(ctx);

			std::vector<ParameterPattern> parameters;
			for (auto param_locked: *params) {
				const auto param        = param_locked.unlockIfLocked(ctx);
				const auto param_symbol = ctx.query<QuerySymbolFromPST>({ param }).valueOrThrow();
				parameters.push_back(
					{
						.name = name(param_symbol),
						.type = ctx.query<QueryTypeOfSymbol>({ param_symbol })
						            ->valueOrThrow()
						            .getValueType(),
					}
				);
			}
			return parameters;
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
					key.template_arguments.emplace_back(tsh::ValueType<>::direct(placeholder));
					break;
				}
				case tsh::Kind::Function: {
					if (param_type == tsh::getTypeOperatorType(ctx)) {
						key.template_arguments.emplace_back(TypeOperator(
							TypeOperator::Placeholder{ .template_decl = template_sym_id,
							                           .parameter_index
						                               = base::safeIntConv<usize>(index) }
						));
						break;
					}
					[[fallthrough]];
				}
				default: {
					return std::unexpected(
						TemplateDeductionFailure{
							.reason          = TemplateDeductionFailure::Reason::NonTypeParameter,
							.parameter_index = base::safeIntConv<usize>(index),
							.parameter_name  = parameter.name,
						}
					);
				}
				}
			}

			return getBakedParameters(ctx, ctx.query<QueryBakeTemplateSymID>(key).valueOrThrow());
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
						   instance.value()->template_arguments_symbols, [](SymID argument) {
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

		/**
		 * @brief The `typeoperator` value which applies @p ref_kind.
		 */
		ctv::CompileTimeValue::TypeOperator typeOperatorOf(tsh::ReferenceKind ref_kind) {
			using TypeOperator = ctv::CompileTimeValue::TypeOperator;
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
							if (theirs.empty()) continue;
							if (mine.empty())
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

			/**
			 * @brief Matches a `typeoperator` placeholder applied to an operand, like `refkind T`.
			 * The reference kind of the argument determines the operator, and the operand is
			 * matched with the direct argument.
			 */
			Solutions matchTypeOperator(
				const tsh::TemplateDeductionPlaceholderAbstractType& placeholder,
				const tsh::ValueType<>&                              operand,
				const tsh::ValueType<>&                              param,
				const tsh::ValueType<>&                              arg,
				bool                                                 top_level
			) {
				if (param.getRefKind() != tsh::ReferenceKind::Direct) return {};
				const auto direct_arg = arg.toDirect();
				return join(
					bound(placeholder.getParameterIndex(), typeOperatorOf(arg.getRefKind())),
					top_level ? deduce(operand, direct_arg) : matchValueType(operand, direct_arg)
				);
			}

			/**
			 * @brief Matches a type nested in another one, where the reference kind is a part of
			 * the matched value.
			 */
			Solutions matchValueType(const tsh::ValueType<>& param, const tsh::ValueType<>& arg) {
				using Placeholder = tsh::TemplateDeductionPlaceholderAbstractType;

				const auto placeholder = param.getType().tryAs<Placeholder>();
				if (placeholder.empty()) {
					if (param.getRefKind() != arg.getRefKind()) return {};
					return matchAbstractType(param.getType(), arg);
				}

				variant_match(placeholder->getPlaceholderKind()) {
					variant_case(Placeholder::RefKind, ref_kind) {
						return matchTypeOperator(
							placeholder.value(), ref_kind.operand, param, arg, false
						);
					}
					variant_case_novalue(Placeholder::TemplateType) {
						if (param.getRefKind() == tsh::ReferenceKind::Direct)
							return bound(placeholder->getParameterIndex(), arg);
						if (param.getRefKind() != arg.getRefKind()) return {};
						return bound(placeholder->getParameterIndex(), arg.toDirect());
					}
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
					result = join(result, matchValueType(param, arg));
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
						const auto choice = join(result, matchValueType(pattern, alternative));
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
						return matchValueType(param_type, arg_type.value());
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
						// A class template can take a tuple of types as its argument:
						//   template(T: (type, type))
						//   class Box { v1: T._1; v2: T._2; };
						// so a parameter `Box[(T, U)]` given `Box[(i64, i32)]` is matched element
						// by element, deducing T = i64 and U = i32.
						// This case is rare and not essential: it can be removed if it gets in the
						// way, such calls then need explicit template arguments.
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
				if (param_instance.empty() or arg_instance.empty()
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

				// Not an optimisation: equal types without placeholders, like `i64` or a
				// non-template class, only match here, the switch below rejects them.
				if (param == arg) return unbound();

				if (param.getKind() != arg.getKind()) return {};

				switch (param.getKind()) {
				case tsh::Kind::Variant:
					return matchVariant(
						tsh::VariantAbstractType(param), tsh::VariantAbstractType(arg)
					);
				case tsh::Kind::Pointer:
					return matchValueType(
						tsh::PointerAbstractType(param).getPointee(),
						tsh::PointerAbstractType(arg).getPointee()
					);
				case tsh::Kind::ManyPointer:
					return matchValueType(
						tsh::ManyPointerAbstractType(param).getPointee(),
						tsh::ManyPointerAbstractType(arg).getPointee()
					);
				case tsh::Kind::CPointer:
					return matchValueType(
						tsh::CPointerAbstractType(param).getPointee(),
						tsh::CPointerAbstractType(arg).getPointee()
					);
				case tsh::Kind::Slice:
					return matchValueType(
						tsh::SliceAbstractType(param).getElementType(),
						tsh::SliceAbstractType(arg).getElementType()
					);
				case tsh::Kind::StaticArray:
					return matchValueType(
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
						matchValueType(param_function.getResultType(), arg_function.getResultType())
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
				using Placeholder = tsh::TemplateDeductionPlaceholderAbstractType;

				const auto placeholder = param.getType().tryAs<Placeholder>();

				if (placeholder.empty()) return matchAbstractType(param.getType(), arg);

				variant_match(placeholder->getPlaceholderKind()) {
					variant_case(Placeholder::RefKind, ref_kind) {
						return matchTypeOperator(
							placeholder.value(), ref_kind.operand, param, arg, true
						);
					}
					variant_case_novalue(Placeholder::TemplateType) {
						return bound(
							placeholder->getParameterIndex(), tsh::ValueType<>::direct(arg.getType())
						);
					}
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
				// This is an optimization.
				if (not containsPlaceholder(param.getType())) return;
				if (solutions.size() == 1 and isComplete(solutions.front())) return;

				const auto argument_solutions = deduce(param, arg);
				if (argument_solutions.empty()) return;
				auto joined = join(solutions, argument_solutions);
				solutions   = joined.empty() ? join(solutions, argument_solutions, true)
				                             : std::move(joined);
			}

			/**
			 * @brief The deduced template arguments if exactly one solution binds all the template
			 * parameters.
			 */
			[[nodiscard]] std::variant<std::vector<ctv::CompileTimeValue>, NotDetermined> result() const {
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

		/**
		 * @brief Checks that the parameter types of a template instance are the parameter types
		 * with placeholders with the deduced template arguments put in place of the placeholders.
		 *
		 * The pattern and the instance type are walked together. Outside the placeholders they
		 * have to be equal, and at a placeholder the instance has to hold the deduced value. A
		 * parameter type which depends on a condition on a template parameter, like
		 * `if T != i32 then T else bool`, is built differently for the placeholder and for the
		 * deduced type, so it fails the check. A variant is not checked, because putting a
		 * variant or one of the other alternatives in place of a placeholder flattens it.
		 */
		class InstanceChecker final {
			using TypeOperator = ctv::CompileTimeValue::TypeOperator;
			using Placeholder  = tsh::TemplateDeductionPlaceholderAbstractType;

			const std::vector<ctv::CompileTimeValue>& arguments;

			[[nodiscard]] bool isDeduced(
				usize parameter_index, const ctv::CompileTimeValue& value
			) const {
				return sameValue(arguments.at(parameter_index), value);
			}

			[[nodiscard]] bool matchesTemplateType(
				const Placeholder&      placeholder,
				const tsh::ValueType<>& param,
				const tsh::ValueType<>& instance
			) const {
				if (param.getRefKind() == tsh::ReferenceKind::Direct)
					return isDeduced(placeholder.getParameterIndex(), instance);
				const auto deduced
				    = arguments.at(placeholder.getParameterIndex()).get<tsh::ValueType<>>();
				return deduced.has_value() and param.getRefKind() == instance.getRefKind()
				   and deduced->getType() == instance.getType();
			}

			[[nodiscard]] bool matchesEach(
				const std::vector<tsh::ValueType<>>& params,
				const std::vector<tsh::ValueType<>>& instances
			) const {
				return params.size() == instances.size()
				   and std::ranges::all_of(
						   std::views::zip(params, instances), [&](const auto& pair) {
							   return matches(std::get<0>(pair), std::get<1>(pair));
						   }
				   );
			}

			[[nodiscard]] bool matchesTemplateArgument(
				const ctv::CompileTimeValue& param, const ctv::CompileTimeValue& instance
			) const {
				if (not containsPlaceholder(param)) return sameValue(param, instance);

				variant_match(param.getStorage()) {
					variant_case(tsh::ValueType<>, param_type) {
						const auto instance_type = instance.get<tsh::ValueType<>>();
						return instance_type.has_value()
						   and matches(param_type, instance_type.value());
					}
					variant_case(TypeOperator, param_operator) {
						return isDeduced(
							std::get<TypeOperator::Placeholder>(param_operator.kind).parameter_index,
							instance
						);
					}
					variant_case(ctv::CompileTimeValue::TypeTuple, param_tuple) {
						const auto instance_tuple
						    = instance.get<ctv::CompileTimeValue::TypeTuple>();
						if (not instance_tuple.has_value()
						    or param_tuple.getElements().size()
						           != instance_tuple->getElements().size())
							return false;
						return std::ranges::all_of(
							std::views::zip(
								param_tuple.getElements(), instance_tuple->getElements()
							),
							[&](const auto& pair) {
								return matchesTemplateArgument(
									ctv::CompileTimeValue::TypeTuple::elementToCtv(std::get<0>(pair)),
									ctv::CompileTimeValue::TypeTuple::elementToCtv(std::get<1>(pair))
								);
							}
						);
					}
				}
				return false;
			}

			[[nodiscard]] bool matchesClassTemplateInstance(
				const tsh::AbstractType& param, const tsh::AbstractType& instance
			) const {
				const auto param_instance = classTemplateInstanceOf(param);
				const auto other_instance = classTemplateInstanceOf(instance);
				if (param_instance.empty() or other_instance.empty()
				    or param_instance.value()->maybe_unbaked_template_symbol
				           != other_instance.value()->maybe_unbaked_template_symbol)
					return false;

				return std::ranges::all_of(
					std::views::zip(
						param_instance.value()->template_arguments_symbols,
						other_instance.value()->template_arguments_symbols
					),
					[&](const auto& pair) {
						return matchesTemplateArgument(
							templateArgumentValue(std::get<0>(pair)),
							templateArgumentValue(std::get<1>(pair))
						);
					}
				);
			}

			[[nodiscard]] bool matchesAbstractType(
				const tsh::AbstractType& param, const tsh::AbstractType& instance
			) const {
				if (param.getKind() != instance.getKind()) return false;

				switch (param.getKind()) {
				case tsh::Kind::Variant:
					return true;
				case tsh::Kind::Pointer:
					return matches(
						tsh::PointerAbstractType(param).getPointee(),
						tsh::PointerAbstractType(instance).getPointee()
					);
				case tsh::Kind::ManyPointer:
					return matches(
						tsh::ManyPointerAbstractType(param).getPointee(),
						tsh::ManyPointerAbstractType(instance).getPointee()
					);
				case tsh::Kind::CPointer:
					return matches(
						tsh::CPointerAbstractType(param).getPointee(),
						tsh::CPointerAbstractType(instance).getPointee()
					);
				case tsh::Kind::Slice:
					return matches(
						tsh::SliceAbstractType(param).getElementType(),
						tsh::SliceAbstractType(instance).getElementType()
					);
				case tsh::Kind::StaticArray:
					return tsh::StaticArrayAbstractType(param).getSize()
					        == tsh::StaticArrayAbstractType(instance).getSize()
					   and matches(
							   tsh::StaticArrayAbstractType(param).getElementType(),
							   tsh::StaticArrayAbstractType(instance).getElementType()
					   );
				case tsh::Kind::Tuple:
					return matchesEach(
						tsh::TupleAbstractType(param).getComponents(),
						tsh::TupleAbstractType(instance).getComponents()
					);
				case tsh::Kind::Function: {
					const tsh::FunctionAbstractType param_function(param);
					const tsh::FunctionAbstractType instance_function(instance);
					return param_function.getFunctionKind() == instance_function.getFunctionKind()
					   and matchesEach(
							   param_function.getParameterTypes(),
							   instance_function.getParameterTypes()
					   )
					   and matches(
							   param_function.getResultType(), instance_function.getResultType()
					   );
				}
				case tsh::Kind::Class:
					return matchesClassTemplateInstance(param, instance);
				default:
					return false;
				}
			}

		public:
			explicit InstanceChecker(const std::vector<ctv::CompileTimeValue>& arguments):
				  arguments(arguments) {}

			/**
			 * @brief Whether @p instance is @p param with the deduced template arguments in place
			 * of its placeholders.
			 */
			[[nodiscard]] bool matches(
				const tsh::ValueType<>& param, const tsh::ValueType<>& instance
			) const {
				if (not containsPlaceholder(param.getType())) return param == instance;

				const auto placeholder = param.getType().tryAs<Placeholder>();
				if (placeholder.empty())
					return param.getRefKind() == instance.getRefKind()
					   and matchesAbstractType(param.getType(), instance.getType());

				variant_match(placeholder->getPlaceholderKind()) {
					variant_case(Placeholder::RefKind, ref_kind) {
						return isDeduced(
								   placeholder->getParameterIndex(),
								   typeOperatorOf(instance.getRefKind())
							   )
						   and matches(ref_kind.operand, instance.toDirect());
					}
					variant_case_novalue(Placeholder::TemplateType) {
						return matchesTemplateType(placeholder.value(), param, instance);
					}
				}
				CORE_UNREACHABLE();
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

			auto arguments = std::get<std::vector<ctv::CompileTimeValue>>(std::move(result));

			UNPACK_QRESULT(
				const SymID instance =,
				ctx.query<QueryBakeTemplateSymID>({
					.template_sym_id    = key.template_sym_id,
					.template_arguments = arguments,
				})
			);
			const auto            instance_parameters = getBakedParameters(ctx, instance);
			const InstanceChecker checker(arguments);
			for (const auto& [index, pair]:
			     std::views::enumerate(std::views::zip(patterns, instance_parameters))) {
				const auto& [pattern, instance_parameter] = pair;
				if (not checker.matches(pattern.type, instance_parameter.type)) {
					return TemplateDeductionResult{ TemplateDeductionFailure{
						.reason          = TemplateDeductionFailure::Reason::ParameterTypeChanged,
						.parameter_index = base::safeIntConv<usize>(index),
						.parameter_name  = pattern.name,
					} };
				}
			}

			return TemplateDeductionResult{ std::move(arguments) };
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTemplateArgumentDeduction);
}
