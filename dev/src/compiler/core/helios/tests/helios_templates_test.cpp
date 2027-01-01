// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <ctv/ctv.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/test_utils/helios_test_utils.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/templates/template_deduction_internal.hpp>
#include <helios_private/templates/templates.hpp>

#include <base/extend_cpp/variant_match.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/entry/with_context_do.hpp>
#include <tester/tester.hpp>

#include <functional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace compiler;
using namespace compiler::helios;
using namespace compiler::helios::test_utils;
using helios::templates::NotDetermined;
using helios::templates::ParameterPattern;
using query::utils::withContextDo;

/**
 * @brief Tests of the template argument deduction: the matching of parameter types with
 * placeholders against argument types, and the deduction of a called function template.
 */
class HeliosTemplatesTests final: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS HeliosTemplatesTests

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(testPatternMatching);
		TESTER_ADD_TEST(testReferenceKinds);
		TESTER_ADD_TEST(testVariants);
		TESTER_ADD_TEST(testJoiningArguments);
		TESTER_ADD_TEST(testFailures);
		TESTER_ADD_TEST(testQueryEndToEnd);
		TESTER_ADD_TEST(testParameterTypeChanged);
	}

private:
	using TypeOperator = ctv::CompileTimeValue::TypeOperator;
	using Reason       = templates::TemplateDeductionFailure::Reason;
	using Deduced      = std::variant<std::vector<ctv::CompileTimeValue>, NotDetermined>;

	static constexpr std::string_view FIXTURE = R"(
		template(T: type)
		fun target(x: T) -> bool = true;

		template(T: type)
		class List {
			v: T;
		}

		template(T: type)
		fun ident(x: T) -> T = x;

		template(T: type, refkind: typeoperator)
		fun forward(x: refkind T) -> refkind T = x;

		template(T: type)
		fun conditional(x: if T != i32 then T else bool) -> bool = true;

		fun main() -> i32 = 0i32;
	)";

	/**
	 * @brief Builds the types of the test cases. The placeholders belong to the function
	 * template `target` and the class instances are instances of `List` from FIXTURE.
	 */
	struct Types final {
		query::Context& ctx;
		SymID           target;
		SymID           list;

		[[nodiscard]] tsh::ValueType<> direct(const tsh::AbstractType& type) const {
			return tsh::ValueType<>::direct(type);
		}

		[[nodiscard]] tsh::ValueType<> i16() const {
			return direct(
				tsh::getIntegralType(ctx, 16, tsh::IntegralAbstractType::Signedness::Signed)
			);
		}

		[[nodiscard]] tsh::ValueType<> i32() const {
			return direct(
				tsh::getIntegralType(ctx, 32, tsh::IntegralAbstractType::Signedness::Signed)
			);
		}

		[[nodiscard]] tsh::ValueType<> i64() const {
			return direct(
				tsh::getIntegralType(ctx, 64, tsh::IntegralAbstractType::Signedness::Signed)
			);
		}

		[[nodiscard]] tsh::ValueType<> u8() const {
			return direct(
				tsh::getIntegralType(ctx, 8, tsh::IntegralAbstractType::Signedness::Unsigned)
			);
		}

		[[nodiscard]] tsh::ValueType<> u16() const {
			return direct(
				tsh::getIntegralType(ctx, 16, tsh::IntegralAbstractType::Signedness::Unsigned)
			);
		}

		[[nodiscard]] tsh::ValueType<> boolean() const { return direct(tsh::getBoolType()); }

		[[nodiscard]] tsh::ValueType<> f32() const { return direct(tsh::getFloatType(ctx, 32)); }

		/**
		 * @brief The placeholder of the `type` template parameter @p index.
		 */
		[[nodiscard]] tsh::ValueType<> param(usize index) const {
			return direct(ctx.query<tsh::QueryTemplateDeductionPlaceholderType>(
				{ .template_symbol = target, .parameter_index = index }
			));
		}

		/**
		 * @brief The placeholder of the `typeoperator` template parameter @p index applied to
		 * @p operand, like `refkind T`.
		 */
		[[nodiscard]] tsh::ValueType<> applied(usize index, const tsh::ValueType<>& operand) const {
			return direct(ctx.query<tsh::QueryTemplateDeductionPlaceholderType>(
				{ .template_symbol = target,
				  .parameter_index = index,
				  .placeholder_kind
			      = tsh::TemplateDeductionPlaceholderAbstractType::RefKind{ .operand = operand } }
			));
		}

		[[nodiscard]] tsh::ValueType<> cptr(const tsh::ValueType<>& pointee) const {
			return direct(ctx.query<tsh::QueryCPointerType>({ .pointee = pointee }));
		}

		[[nodiscard]] tsh::ValueType<> tuple(std::vector<tsh::ValueType<>> components) const {
			return direct(ctx.query<tsh::QueryTupleType>({ std::move(components) }));
		}

		[[nodiscard]] tsh::ValueType<> variant(std::vector<tsh::ValueType<>> alternatives) const {
			return direct(ctx.query<tsh::QueryVariantType>({ std::move(alternatives) }));
		}

		[[nodiscard]] tsh::ValueType<> function(
			std::vector<tsh::ValueType<>> parameters,
			const tsh::ValueType<>&       result,
			tsh::FunctionKind             kind
		) const {
			return direct(ctx.query<tsh::QueryFunctionType>(
				{ .parameter_types = std::move(parameters), .result_type = result, .kind = kind }
			));
		}

		/**
		 * @brief The instance `List[element]`, baked like any other use of the class template.
		 */
		[[nodiscard]] tsh::ValueType<> listOf(const tsh::ValueType<>& element) const {
			const SymID instance
			    = ctx.query<templates::QueryBakeTemplateSymID>(
						 { .template_sym_id    = list,
						   .template_arguments = { ctv::CompileTimeValue(element) } }
				).valueOrThrow();
			return direct(ctx.query<tsh::QueryClassType>(instance));
		}
	};

	/**
	 * @brief Runs @p test with the types of a freshly compiled FIXTURE module.
	 */
	static void withTypes(const std::function<void(const Types&)>& test) {
		const auto module = frontend::createModuleTreeFromContents(FIXTURE);
		const auto scope  = getModuleScope(module);
		const auto target = getChain("target", scope).back();
		const auto list   = getChain("List", scope).back();
		withContextDo([&](query::Context& ctx) {
			test(Types{ .ctx = ctx, .target = target, .list = list });
		});
	}

	/**
	 * @brief Deduces the template arguments of one positional parameter per argument.
	 */
	static Deduced deduce(
		usize                                parameter_count,
		const std::vector<tsh::ValueType<>>& params,
		const std::vector<tsh::ValueType<>>& args
	) {
		std::vector<ParameterPattern> patterns;
		for (const auto& [index, param]: std::views::enumerate(params))
			patterns.push_back({ .name = base::StrID("p" + std::to_string(index)), .type = param });
		return templates::deduceTemplateArguments(parameter_count, patterns, args, {});
	}

	void assertDeduced(const Deduced& deduced, const std::vector<ctv::CompileTimeValue>& expected) {
		const auto* arguments = std::get_if<std::vector<ctv::CompileTimeValue>>(&deduced);
		ASSERT_TRUE(arguments != nullptr);
		ASSERT_EQUAL(expected.size(), arguments->size());
		for (const auto& [want, got]: std::views::zip(expected, *arguments))
			ASSERT_EQUAL(want.toString(), got.toString());
	}

	void assertNotDetermined(const Deduced& deduced, Reason reason, usize parameter_index) {
		const auto* failure = std::get_if<NotDetermined>(&deduced);
		ASSERT_TRUE(failure != nullptr);
		ASSERT_TRUE(failure->reason == reason);
		ASSERT_EQUAL(parameter_index, failure->parameter_index);
	}

	/**
	 * @brief The placeholders are found inside every kind of compound type.
	 */
	void testPatternMatching() {
		withTypes([&](const Types& t) {
			const auto param_t = t.param(0);
			const auto param_u = t.param(1);

			assertDeduced(
				deduce(
					1,
					{ param_t.toRef(tsh::ViewAccess::ReadOnly) },
					{ t.i32().toRef(tsh::ViewAccess::ReadOnly) }
				),
				{ t.i32() }
			);
			assertDeduced(deduce(1, { t.cptr(param_t) }, { t.cptr(t.i32()) }), { t.i32() });
			assertDeduced(
				deduce(2, { t.tuple({ param_t, param_u }) }, { t.tuple({ t.i32(), t.boolean() }) }),
				{ t.i32(), t.boolean() }
			);
			assertDeduced(
				deduce(
					1, { t.variant({ param_t, t.i32() }) }, { t.variant({ t.boolean(), t.i32() }) }
				),
				{ t.boolean() }
			);
			assertDeduced(deduce(1, { t.listOf(param_t) }, { t.listOf(t.i32()) }), { t.i32() });
			assertDeduced(
				deduce(1, { t.listOf(t.cptr(param_t)) }, { t.listOf(t.cptr(t.i32())) }), { t.i32() }
			);
			assertDeduced(
				deduce(
					2,
					{ t.function({ param_t, t.i32() }, param_u, tsh::FunctionKind::Raw) },
					{ t.function({ t.i32(), t.i32() }, t.boolean(), tsh::FunctionKind::Raw) }
				),
				{ t.i32(), t.boolean() }
			);
		});
	}

	/**
	 * @brief A `typeoperator` placeholder takes the reference kind of the argument.
	 */
	void testReferenceKinds() {
		withTypes([&](const Types& t) {
			const auto refkind_t = t.applied(1, t.param(0));

			assertDeduced(
				deduce(2, { refkind_t }, { t.i64().toRef(tsh::ViewAccess::ReadOnly) }),
				{ t.i64(), TypeOperator(TypeOperator::Ref{}) }
			);
			assertDeduced(
				deduce(2, { refkind_t }, { t.i64() }),
				{ t.i64(), TypeOperator(TypeOperator::Direct{}) }
			);
			assertDeduced(
				deduce(
					2, { t.tuple({ refkind_t, t.i32() }) }, { t.tuple({ t.i64().toBox(), t.i32() }) }
				),
				{ t.i64(), TypeOperator(TypeOperator::Box{}) }
			);
		});
	}

	/**
	 * @brief Every assignment of the variant alternatives is tried, only the ones which fit
	 * exactly give a solution.
	 */
	void testVariants() {
		withTypes([&](const Types& t) {
			const auto param_t = t.param(0);
			const auto param_u = t.param(1);
			const auto param_v = t.param(2);

			assertDeduced(
				deduce(
					3,
					{ t.variant({ t.tuple({ param_t, param_t }), t.tuple({ param_u, param_v }) }) },
					{ t.variant({ t.tuple({ t.i32(), t.i64() }), t.tuple({ t.i32(), t.i32() }) }) }
				),
				{ t.i32(), t.i32(), t.i64() }
			);

			const auto nested_param = t.variant({ param_t, t.variant({ param_u, param_v }) });
			const auto nested_arg   = t.variant({ t.i64(), t.variant({ t.boolean(), t.f32() }) });
			assertNotDetermined(deduce(3, { nested_param }, { nested_arg }), Reason::Ambiguous, 1);
			assertDeduced(
				deduce(3, { nested_param, param_u }, { nested_arg, t.boolean() }),
				{ t.i64(), t.boolean(), t.f32() }
			);
		});
	}

	/**
	 * @brief The arguments are joined from left to right: a later argument picks the solutions it
	 * agrees with, or keeps the earlier values when it agrees with none.
	 */
	void testJoiningArguments() {
		withTypes([&](const Types& t) {
			const auto param_t = t.param(0);
			const auto param_u = t.param(1);

			assertDeduced(
				deduce(
					2,
					{ t.variant({ param_t, param_u }), param_u },
					{ t.variant({ t.i32(), t.i64() }), t.i64() }
				),
				{ t.i32(), t.i64() }
			);
			assertDeduced(deduce(1, { param_t, param_t }, { t.i64(), t.i32() }), { t.i64() });
			assertDeduced(
				deduce(1, { t.variant({ param_t, t.i32() }), param_t }, { t.boolean(), t.i64() }),
				{ t.i64() }
			);
		});
	}

	/**
	 * @brief The deduction fails with the reason of the failure and the first template parameter
	 * which is not determined.
	 */
	void testFailures() {
		withTypes([&](const Types& t) {
			const auto param_t = t.param(0);
			const auto param_u = t.param(1);

			assertNotDetermined(
				deduce(1, { t.tuple({ param_t, param_t }) }, { t.tuple({ t.i64(), t.i32() }) }),
				Reason::Undeduced,
				0
			);
			assertNotDetermined(
				deduce(1, { t.variant({ param_t, t.i32() }) }, { t.boolean() }), Reason::Undeduced, 0
			);
			assertNotDetermined(
				deduce(2, { t.variant({ param_t, param_u }) }, { t.variant({ t.i32(), t.i64() }) }),
				Reason::Ambiguous,
				0
			);
			assertNotDetermined(
				deduce(
					5,
					{ t.variant({ param_t, param_u, t.param(2), t.param(3), t.param(4) }) },
					{ t.variant({ t.i16(), t.i32(), t.i64(), t.u8(), t.u16() }) }
				),
				Reason::Overflow,
				0
			);
		});
	}

	/**
	 * @brief The query deduces the template arguments of the function templates of a module,
	 * including a `typeoperator` from the reference kind of the argument.
	 */
	void testQueryEndToEnd() {
		const auto module  = frontend::createModuleTreeFromContents(FIXTURE);
		const auto scope   = getModuleScope(module);
		const auto ident   = getChain("ident", scope).back();
		const auto forward = getChain("forward", scope).back();

		withContextDo([&](query::Context& ctx) {
			const auto query = [&](SymID function, const tsh::ValueType<>& arg) {
				return std::get<std::vector<ctv::CompileTimeValue>>(
					ctx.query<templates::QueryTemplateArgumentDeduction>(
						   { .template_sym_id           = function,
						     .positional_argument_types = { arg },
						     .named_argument_types      = {} }
					)->valueOrThrow()
				);
			};
			const auto i64 = tsh::ValueType<>::direct(
				tsh::getIntegralType(ctx, 64, tsh::IntegralAbstractType::Signedness::Signed)
			);

			assertDeduced(query(ident, i64), { i64 });
			assertDeduced(query(forward, i64), { i64, TypeOperator(TypeOperator::Direct{}) });
			assertDeduced(
				query(forward, i64.toRef(tsh::ViewAccess::ReadOnly)),
				{ i64, TypeOperator(TypeOperator::Ref{}) }
			);
			assertDeduced(query(forward, i64.toBox()), { i64, TypeOperator(TypeOperator::Box{}) });
		});
	}

	/**
	 * @brief The deduction fails when the parameter type of the instance is not the one the
	 * argument was matched with, because it depends on a condition on the template parameter.
	 */
	void testParameterTypeChanged() {
		const auto module      = frontend::createModuleTreeFromContents(FIXTURE);
		const auto conditional = getChain("conditional", getModuleScope(module)).back();

		withContextDo([&](query::Context& ctx) {
			const auto deduction = ctx.query<templates::QueryTemplateArgumentDeduction>(
				{ .template_sym_id           = conditional,
				  .positional_argument_types = { tsh::ValueType<>::direct(
					  tsh::getIntegralType(ctx, 32, tsh::IntegralAbstractType::Signedness::Signed)
				  ) },
				  .named_argument_types      = {} }
			);
			const auto& failure
			    = std::get<templates::TemplateDeductionFailure>(deduction->valueOrThrow());
			ASSERT_TRUE(failure.reason == Reason::ParameterTypeChanged);
			ASSERT_EQUAL(0UZ, failure.parameter_index);
		});
	}

public:
	~HeliosTemplatesTests() override = default;
};

TESTER_COMMON_MAIN("/src/compiler/core/helios/tests/")
