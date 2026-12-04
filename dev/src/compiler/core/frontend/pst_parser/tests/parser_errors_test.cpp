// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/pst_parser/elements/common/elements_common.hpp>
#include <frontend/pst_parser/elements/common/parser_common_errors.hpp>
#include <frontend/pst_parser/elements/hierarchy/actions/all_actions.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/all_class_elements.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/all_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/lists/all_lists.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/all_statements.hpp>
#include <frontend/pst_parser/elements/implementations/class_elements/class_elements_errors.hpp>
#include <frontend/pst_parser/elements/implementations/declarations/declarations_errors.hpp>
#include <frontend/pst_parser/elements/implementations/declarations/var_parse.hpp>
#include <frontend/pst_parser/elements/implementations/expressions/expressions_errors.hpp>
#include <frontend/pst_parser/elements/implementations/lists/impl_template.hpp>
#include <frontend/pst_parser/elements/implementations/meta/meta_errors.hpp>
#include <frontend/pst_parser/elements/implementations/not_statements/not_statements_errors.hpp>
#include <frontend/pst_parser/elements/implementations/preamble.hpp>
#include <frontend/pst_parser/elements/implementations/statements/statements_errors.hpp>
#include <frontend/pst_parser/pst/parsed_pst.hpp>
#include <frontend/pst_parser/test_utils/pst_test_utils.hpp>

#include <diagnostic/core/diagnostic_arguments.hpp>
#include <diagnostic/source_position.hpp>
#include <tester/tester.hpp>

#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

class PSTErrorTests: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS PSTErrorTests

	struct GenExample;
	static std::vector<GenExample*> examples;

	struct GenExample {
		std::string code;

		GenExample(std::string code): code(std::move(code)) { examples.push_back(this); }

		template<typename Element>
		[[nodiscard]]
		static base::OkBad testCloning(CRef<pst::PST<Element>> pst) {
			if (not pst->hasErrors()) {
				return pst::testElementCloning(
					base::CRef(&*pst->getRootElement().illegalAccess().value())
				);
			}
			return base::OK;
		}

		virtual bool operator()() = 0;
		[[nodiscard]]
		virtual std::string message() const
			= 0;

		virtual ~GenExample() = default;
	};

	template<typename Element, bool good = true, typename Parser = Element>
	struct Example: public GenExample {
		Example(std::string code): GenExample(std::move(code)) {}

		bool operator()() override {
			auto parsed = pst::ParsedPST<Element>::template fromContents<Parser>(
				code, pst::PSTType::Program
			);
			return ((not parsed->hasErrors()) == good && testCloning<Element>(parsed.ref()).isOk());
		}

		[[nodiscard]]
		std::string message() const override {
			std::stringstream ss;
			ss << "Unexpected behaviour while parsing: `" << code << "` as ";
			ss << base::typeName<Element>();
			ss << " expected parsing to " << (good ? "succeed" : "fail") << ".";
			return ss.str();
		}
	};

	template<std::derived_from<pst::Stmt> Element, bool good = true, typename Parser = Element>
	struct ClassStmtExample: public GenExample {
		base::StrID class_name;

		ClassStmtExample(std::string code): GenExample(std::move(code)), class_name("unnamed") {}

		ClassStmtExample(std::string code, const std::string& class_name):
			  GenExample(std::move(code)),
			  class_name(base::StrID(class_name.c_str())) {}

		bool operator()() override {
			auto parsed = pst::ParsedPST<Element>::template fromContents<Parser>(
				this->code,
				makeBox<pst::LangParserContext>(
					class_name, pst::BlockOrderType::Unordered, pst::StmtContext::Class
				),
				hashing::ComponentHash{}
			);
			return ((not parsed->hasErrors()) == good && testCloning<Element>(parsed.ref()).isOk());
		}

		[[nodiscard]]
		std::string message() const override {
			std::stringstream ss;
			ss << "Unexpected behaviour while parsing: `" << this->code << "` as ";
			ss << base::typeName<Element>();
			ss << " in class `" << class_name.str() << "`";
			ss << " expected parsing to " << (good ? "succeed" : "fail") << ".";
			return ss.str();
		}
	};

	template<typename Element, bool good>
	void testExample(Example<Element, good>& example) {
		assertTrue(example(), example.message());
	}

	Example<pst::Attribute, true> simple_attr{ "@pretty(5)" };

	Example<pst::Block, true>  simple_block{ "block {}" };
	Example<pst::Block, false> no_block{ "block" };
	Example<pst::Block, false> no_block_eof{ "block" };

	Example<pst::Stmt, false> not_all_parsed{ "call(3, 5 + 3 = 7);" };

	Example<pst::CodeBlockOrAnyStmt, true> just_block{ "{}" };
	Example<pst::CodeBlockOrAnyStmt, true> just_stmt{ "x=y;" };

	Example<pst::CodeBlock, true>  simple_code_block{ "{}" };
	Example<pst::CodeBlock, false> no_code_block{ "x=y;" };
	Example<pst::CodeBlock, false> no_code_block_eof{ "" };

	Example<pst::UniversalExprHolder, true> typed_literal1{ "100i32" };
	Example<pst::UniversalExprHolder, true> typed_literal4{ "3.14" };
	Example<pst::UniversalExprHolder, true> typed_literal7{ "1e-12f64" };
	Example<pst::UniversalExprHolder, true> typed_literal8{ "0b101001" };

	Example<pst::Const, true>  simple_const{ "const x: i32 = 5" };
	Example<pst::Const, true>  ref_const{ "const x: ref i32 = 5" };
	Example<pst::Const, true>  type_const{ "const x: i32" };
	Example<pst::Const, true>  value_const{ "const x = 5" };
	Example<pst::Const, false> no_name_const{ "const: i32 = 5" };
	Example<pst::Const, false> no_type_const{ "const x:= 5" };
	Example<pst::Const, false> no_value_const{ "const x: i32=" };
	Example<pst::Const, false> no_value_const_eof{ "const x: i32=" };
	Example<pst::Const, false> let_const{ "let x: i32 = 5" };
	Example<pst::Const, false> var_const{ "var x: i32 = 5" };

	Example<pst::CodeBlock, true>  const_after_semicolon{ "{ var x = 1; const Y = 2; }" };
	Example<pst::CodeBlock, false> const_without_semicolon{ "{ var x = 1 const Y = 2; }" };
	Example<pst::CodeBlock, false> const_in_var_type{ "{ var x: const i64 = 1; }" };
	Example<pst::CodeBlock, false> const_after_ref{ "{ var x: ref const i64 = y; }" };
	Example<pst::CodeBlock, false> const_in_result_type{ "{ fun g() -> const i64 = 1; }" };

	Example<pst::Variable, true>  simple_var{ "var x: i32 = 5" };
	Example<pst::Variable, true>  let_var{ "let x: i32 = 5" };
	Example<pst::Variable, true>  ref_var{ "var x: ref i32 = 5" };
	Example<pst::Variable, true>  ref_op_type_var{ "var a: ref = foo()" };
	Example<pst::Variable, true>  ptr_op_type_let{ "let a: ptr = foo()" };
	Example<pst::Variable, false> mut_op_type_let{ "let a: mut = foo()" };
	Example<pst::Stmt, true>      ref_op_type_var_stmt{ "var a : ref = foo();" };
	Example<pst::Variable, true>  type_var{ "var x: i32" };
	Example<pst::Variable, true>  value_var{ "var x = 5" };
	Example<pst::Variable, false> no_name_var{ "var: i32 = 5" };
	Example<pst::Variable, false> no_type_var{ "var x:= 5" };
	Example<pst::Variable, false> no_value_var{ "var x: i32=" };
	Example<pst::Variable, false> no_value_var_eof{ "var x: i32=" };
	Example<pst::Variable, false> const_var{ "const x: i32 = 5" };

	Example<pst::DottedName, true>  simple_dotted{ "std.a.b.*" };
	Example<pst::DottedName, false> bad_dotted{ "std.a.b. .*" };

	Example<pst::Stmt, true> export_using{ "export using a.b.*;" };
	Example<pst::Stmt, true> export_block{ "export { using a.b; fun f() = {} }" };
	Example<pst::Stmt, true> nested_using_stmt{ "using a.b.{c, d};" };
	Example<pst::Stmt, true> hides_group_import_stmt{ "import a.* hides {x, y};" };

	Example<pst::Const, false> bad_stmt_choice{ "block {}" };

	Example<pst::ExprHolder, true, pst::UniversalExprHolder>  simple_expr{ "x + y" };
	Example<pst::ExprHolder, true, pst::UniversalExprHolder>  block_expr{ "x + {return 2 * x;}" };
	Example<pst::ExprHolder, true, pst::UniversalExprHolder>  unit_expr{ "()" };
	Example<pst::ExprHolder, false, pst::UniversalExprHolder> bad_token_expr{ "\"" };

	Example<pst::ExprHolder, true, pst::UniversalExprHolder>  standalone_keyword_op{ "ref" };
	Example<pst::ExprHolder, true, pst::UniversalExprHolder>  fref_prefix{ "fref List[u64]" };
	Example<pst::ExprHolder, true, pst::UniversalExprHolder>  standalone_fref{ "fref" };
	Example<pst::ExprHolder, false, pst::UniversalExprHolder> standalone_symbol_op{ "-" };
	Example<pst::ExprHolder, false, pst::UniversalExprHolder> only_prefix_ops{ "ref mut" };
	Example<pst::ExprHolder, true, pst::UniversalExprHolder> keyword_ops_as_args{ "foo(ref, ptr)" };
	Example<pst::ExprHolder, false, pst::UniversalExprHolder> mut_as_arg{ "foo(ref, mut)" };
	Example<pst::ExprHolder, true, pst::UniversalExprHolder>  nested_fref{ "fref ref i64" };

	Example<pst::Fun, true>  simple_function1{ "fun foo(x: i32, y: i32) -> (i32, i32) = {}" };
	Example<pst::Fun, true>  simple_function2{ "fun foo(x: i32, y: i32 = 1) = {}" };
	Example<pst::Fun, true>  simple_function3{ "fun foo(x: i32, y: i32 = 1,) = {}" };
	Example<pst::Fun, false> bad_function{ "fun foo(x: i32, y) = {}" };
	Example<pst::Fun, false> bad_fun_expr{ "fun foo(t: type) -> type = return t;" };
	Example<pst::Fun, true>  good_fun_expr{ "fun foo(t: type) -> type = ref t;" };
	Example<pst::Fun, true>  let_param{ "fun foo(let x: i32, y: i32) = {}" };
	Example<pst::Fun, true>  var_param{ "fun foo(var x: i32) = {}" };
	Example<pst::Fun, true>  writable_views{
        "fun foo(a: ref mut i32, b: ptr mut i32, c: manyptr mut i32, d: cptr mut i32, "
		 "e: slice mut i32) = {}"
	};
	Example<pst::Fun, false>     mut_before_view{ "fun foo(a: mut ref i32) = {}" };
	Example<pst::Fun, false>     mut_alone{ "fun foo(a: mut i32) = {}" };
	Example<pst::FunDecl, true>  simple_fundecl1{ "fundecl foo(x: i32, y:i32) -> (i32, i32)" };
	Example<pst::FunDecl, true>  simple_fundecl2{ "fundecl foo()" };
	Example<pst::FunDecl, false> bad_fundecl1{ "fundecl foo(a)" };
	Example<pst::Fun, true>      contextual_fixity_names{
        "fun prefix(suffix: i64) -> i64 = { return suffix; }"
	};
	Example<pst::Fun, false> fixity_on_plain_name{ "fun prefix ordinary(n: i64) -> i64 = n;" };

	Example<pst::Fun, true>     operator_function1{ "fun +*(a: i64, b: i64) -> i64 = {}" };
	Example<pst::Fun, true>     prefix_operator_function{ "fun prefix +*(a: i64) -> i64 = {}" };
	Example<pst::Fun, true>     suffix_operator_function{ "fun suffix +*(a: i64) -> i64 = {}" };
	Example<pst::FunDecl, true> operator_fundecl{ "fundecl +*(a: i64, b: i64) -> i64" };
	Example<pst::FunDecl, true> suffix_operator_fundecl{ "fundecl suffix +*(a: i64) -> i64" };
	Example<pst::Class, true>   operator_method{ "class Foo { fun +*(a: u64) -> Foo = {} }" };
	Example<pst::Class, true> suffix_operator_method{ "class Foo { fun suffix +*() -> Foo = {} }" };

	Example<pst::Fun, true> comparison_operator_function{ "fun <(a: i64, b: i64) -> bool = {}" };
	Example<pst::FunDecl, true> comparison_operator_fundecl{ "fundecl ==(a: i64, b: i64) -> bool" };
	Example<pst::Class, true>   comparison_operator_method{
        "class Foo { fun >=(rhs: Foo) -> bool = {} }"
	};

	Example<pst::Class, true> bracket_operator_methods{
		"class Foo { fun ()(a: i64) -> i64 = a; fun []() -> i64 = 0; }"
	};
	Example<pst::Class, false> prefix_bracket_operator_method{
		"class Foo { fun prefix ()(a: i64) -> i64 = a; }"
	};
	Example<pst::Class, false> infix_bracket_operator_method{
		"class Foo { fun infix [](a: i64) -> i64 = a; }"
	};
	Example<pst::Class, false> not_empty_bracket_operator_name{
		"class Foo { fun [a: i64]() -> i64 = a; }"
	};
	Example<pst::Fun, false>     bracket_operator_function{ "fun ()(a: i64) -> i64 = a;" };
	Example<pst::FunDecl, false> bracket_operator_fundecl{ "fundecl [](a: i64) -> i64" };

	Example<pst::Fun, false> assignment_operator_function1{ "fun +*=(a: i64) = {}" };
	Example<pst::Fun, false> bare_assign_operator_function{ "fun =(a: i64) = {}" };
	Example<pst::Fun, false> special_operator_function1{ "fun ->(a: i64) = {}" };
	Example<pst::Fun, false> special_operator_function2{ "fun .?(a: i64) = {}" };

	Example<pst::Fun, true> infix_identifier_function{
		"fun infix contains(a: i64, b: i64) -> bool = {}"
	};
	Example<pst::Fun, true> infix_symbolic_function{ "fun infix +*(a: i64, b: i64) -> i64 = {}" };
	Example<pst::FunDecl, true> infix_identifier_fundecl{
		"fundecl infix contains(a: i64, b: i64) -> bool"
	};
	Example<pst::Class, true> infix_identifier_method{
		"class Foo { fun infix contains(a: u64) -> bool = {} }"
	};
	Example<pst::Fun, true>  contextual_infix_name{ "fun infix(infix: i64) -> i64 = infix;" };
	Example<pst::Fun, false> suffix_on_plain_name{ "fun suffix square(n: i64) -> i64 = n;" };

	Example<pst::Fun, true> ternary_simple_expr{
		"fun foo(t: type) -> type = if x then {return b;} else 2;"
	};
	Example<pst::Fun, false> normal_if_stmt{
		"fun foo(t: type) -> type = if (x) {return a;} else 2;"
	};
	Example<pst::FunDecl, false> reserved_operator_fundecl{ "fundecl ->(a: i64) -> i64" };

	Example<pst::Pattern, true> simple_pattern1{ "pattern IsEven(x: i32) = {}" };
	Example<pst::Pattern, true> simple_pattern2{
		"pattern Point(p: Point) -> (i32, i32) = {return (p.x, p.y);}"
	};
	Example<pst::Pattern, false> no_params_pattern{ "pattern Point() = {}" };
	Example<pst::Pattern, false> two_params_pattern{ "pattern Point(a: T, b: T) = {}" };
	Example<pst::Pattern, false> trailing_comma_pattern{ "pattern Point(a: T,) = {}" };

	Example<pst::If, true>  simple_if{ "if (a == b) {c = d;}" };
	Example<pst::If, true>  simple_if_else{ "if (a == b) {c = d;} else {c = e;}" };
	Example<pst::If, true>  simple_if_else_no_blocks{ "if (a == b) c = d; else c = e;" };
	Example<pst::If, false> empty_if_condition{ "if () {}" };
	Example<pst::If, true>  simple_const_if{ "if const (a == b) {c = d;}" };
	Example<pst::If, true>  const_if_else{ "if const (a == b) {c = d;} else {c = e;}" };
	Example<pst::If, true>  const_if_else_const_if{
        "if const (a == b) {c = d;} else if const (a == c) {c = e;}"
	};
	Example<pst::If, false> const_if_no_condition{ "if const {}" };

	Example<pst::Import, true>  simple_import{ "import std.math.sqrt as sqrt" };
	Example<pst::Import, false> empty_import{ "import" };
	Example<pst::Import, false> empty_nested_import{ "import {}" };
	Example<pst::Import, false> empty_braces_import{ "import A.{}" };
	Example<pst::Import, false> empty_star_import{ "import .*" };
	Example<pst::Import, true>  nested_import{ "import A.B.{C,}" };
	Example<pst::Import, true>  nested_import2{ "import A.B.{C, D.{E, F},}" };
	Example<pst::Import, false> round_nested_import{ "import A.B.(C, D)" };
	Example<pst::Import, false> missing_period_import{ "import A.B{C, D}" };
	Example<pst::Import, false> prefixless_nested_import{ "import A.B.{C, {D, E}}" };
	Example<pst::Import, false> empty_nested_ard_import{ "import A.B.{C, D.{E, F},,}" };
	Example<pst::Import, true>  as_import{ "import A.B.C as D" };
	Example<pst::Import, true>  hides_import{ "import A.B.* hides D" };
	Example<pst::Import, true>  hides_group_import{ "import A.B.* hides {D, G, C,}" };
	// Two selectors, `A.B.* hides D` and `G`: several hidden names need `{}`.
	Example<pst::Import, true>  hides_then_selector_import{ "import A.B.* hides D, G" };
	Example<pst::Import, false> empty_hides_import{ "import A.B.* hides {}" };
	Example<pst::Import, true>  nested_as_import{ "import A.B.{C as D, E}" };
	Example<pst::Import, true>  multiple_import{ "import A.A, B.B" };
	Example<pst::Import, false> trailing_comma_import{ "import A.A, B.B," };
	Example<pst::Stmt, false>   trailing_comma_import_stmt{ "import A.A, B.B,;" };
	Example<pst::Class, false>  trailing_comma_implements{ "class x implements y, " };
	Example<pst::Import, false> star_as_import{ "import A.* as D" };
	Example<pst::Import, false> nested_as_whole_import{ "import A.{B, C} as D" };
	Example<pst::Import, false> dangling_period_import{ "import A.B." };
	Example<pst::Import, false> as_twice_import{ "import A as B as C" };

	Example<pst::Namespace, true> simple_namespace{ "namespace name {}" };

	Example<pst::RoundGroupExpr, true>  simple_round_group{ "(a + b)" };
	Example<pst::RoundGroupExpr, false> bad_round_group{ "a + b" };

	Example<pst::Stmt, true> simple_stmt{ "x = a + b;" };
	Example<pst::Stmt, true> simple_stmt_implicit_return{ "x = a + b" };
	Example<pst::Stmt, true> expand_stmt{ "expand \"return 0;\";" };

	Example<pst::Stmt, true>          return_block_value{ "return { foo(); x };" };
	Example<pst::Stmt, true>          return_block_value_implicit{ "return {1}" };
	Example<pst::Stmt, true>          let_block_value{ "let x = { foo(); 5 } + 1;" };
	Example<pst::Stmt, true>          var_block_value{ "var x: i32 = {1};" };
	Example<pst::Stmt, true>          const_block_value{ "const x = {1};" };
	Example<pst::Stmt, false>         return_assignment{ "return a = 1;" };
	Example<pst::Stmt, false>         let_two_blocks{ "let x = {1} {2};" };
	ClassStmtExample<pst::Stmt, true> field_block_value{ "x: i32 = {1};" };
	Example<pst::Stmt, true>          call_arg_block_value{ "foo({ bar(); 1 }, 2);" };
	Example<pst::Stmt, true>          array_item_block_value{ "x = [{1}, 2];" };
	Example<pst::Stmt, true>          match_value_block{ "x = match ({ y }) { case _ = 1; };" };
	Example<pst::Stmt, true>          match_let_binding{
        "x = match (v) { case let i : i32 = i; case _ = 0; };"
	};
	Example<pst::Stmt, true> match_var_binding{
		"x = match (v) { case var i : i32 = i; case _ = 0; };"
	};
	Example<pst::Stmt, true>  for_iterable_block{ "for (i in { xs }) {}" };
	Example<pst::Stmt, true>  for_let_iterator{ "for (let i: i32 in xs) {}" };
	Example<pst::Stmt, true>  for_var_iterator{ "for (var i in xs) {}" };
	Example<pst::Stmt, false> for_const_iterator{ "for (const i in xs) {}" };
	Example<pst::Stmt, true>  param_default_block{ "fun f(a: i64 = {1}) = {}" };
	Example<pst::Stmt, false> fun_missing_assign{ "fun f() -> i64 { return 1; }" };

	Example<pst::TopLevel, true> simple_top_level{ "fun foo() = {}" };
	Example<pst::TopLevel, true> template_expr_fun_then_stmt{
		"template(T: type) fun f(x: T) -> T = x;\nfun g() = {}"
	};
	Example<pst::TopLevel, true> template_with_specifier{
		"template(T: type) public fun f() = {}\nfun g() = {}"
	};
	Example<pst::TopLevel, true> template_with_attribute{
		"template(T: type) @inline fun f() = {}\nfun g() = {}"
	};
	Example<pst::TopLevel, true> template_with_call_specifier{
		"template(T: type) extern(\"C\") fundecl f();\nfun g() = {}"
	};
	Example<pst::TopLevel, true> nested_template{
		"template(A: type) template(B: type) class P {}\nfun g() = {}"
	};
	Example<pst::TopLevel, false> template_without_decl_at_end{ "template(T: type)" };
	Example<pst::TopLevel, false> template_with_prefix_at_end{ "template(T: type) public" };
	Example<pst::TopLevel, false> template_before_expr_stmt{ "template(T: type)\nprint(1i64);" };
	Example<pst::TopLevel, false> template_before_unnamed_block{
		"template(T: type) {}\nfun g() = {}"
	};
	Example<pst::Class, true> class_with_template_method{
		"class C { template(T: type) fun m(x: T) = {} fun n() = {} }"
	};

	Example<pst::Using, true>  simple_using{ "using std.math" };
	Example<pst::Using, true>  star_using{ "using a.b.*" };
	Example<pst::Using, true>  nested_using{ "using a.b.{c, d}" };
	Example<pst::Using, true>  as_using{ "using a.b.c as d" };
	Example<pst::Using, true>  short_as_using{ "using a as d" };
	Example<pst::Using, true>  nested_as_using{ "using a.b.{c as d, e}" };
	Example<pst::Using, true>  hides_using{ "using a.* hides x" };
	Example<pst::Using, true>  hides_group_using{ "using a.* hides {x,y,z}" };
	Example<pst::Using, true>  multiple_using{ "using a.a, b.b" };
	Example<pst::Using, false> empty_using{ "using" };
	Example<pst::Using, false> star_as_using{ "using a.* as d" };
	Example<pst::Using, false> nested_as_whole_using{ "using a.{b, c} as d" };

	Example<pst::Selector, true>  simple_selector{ "std.a.b.*" };
	Example<pst::Selector, false> bad_selector{ "std.a.b. .*" };

	Example<pst::Stmt, true>  public_specifier{ "public expand \"return 0;\"" };
	Example<pst::Stmt, true>  private_specifier{ "private fun foo() = {}" };
	Example<pst::Stmt, true>  protected_specifier{ "protected class x{}" };
	Example<pst::Stmt, true>  public_block{ "public {class x{}}" };
	Example<pst::Stmt, true>  extern_block{ "extern (\"C\") {class x{}}" };
	Example<pst::Stmt, true>  complex_block{ "public extern (\"C\") debug {class x{}}" };
	Example<pst::Stmt, true>  extern_block_two{ R"(extern ("C", "obj.o") {class x{}})" };
	Example<pst::Stmt, false> bad_specifier{ "def class x{};" };
	Example<pst::Stmt, false> empty_specifier{ "public;" };
	Example<pst::Stmt, false> bad_extern_block{ "extern {class x{}};" };

	Example<pst::UniversalExprHolder, true>  format1{ R"(f"{x} + {y} = {x + y}")" };
	Example<pst::UniversalExprHolder, true>  format2{ R"(f"{x}{y}{z}")" };
	Example<pst::UniversalExprHolder, true>  format3{ R"(f"nothing")" };
	Example<pst::UniversalExprHolder, true>  format4{ R"(f"{x}{y} = z")" };
	Example<pst::UniversalExprHolder, false> bad_format1{ R"(f"{;}")" };

	Example<pst::Stmt, true> trailing_comma_attr_arg_list{
		"@if_system(Windows,) print(\"windows\");"
	};
	Example<pst::Stmt, true> trailing_comma_call_list{ "print(\"windows\",);" };
	Example<pst::Stmt, true> trailing_comma_nested_import{ "import A.B.{C,}" };
	Example<pst::Stmt, true> trailing_comma_parameter_list{ "fun foo(a: A,) = {}" };
	Example<pst::Stmt, true> trailing_comma_template_list{ "x.y[1,];" };
	// The old `:{}` template bake syntax is gone, `x.y[1]` replaced it.
	Example<pst::Stmt, false> old_template_bake_syntax{ "x.y:{1};" };

	Example<pst::For, true>  simple_for{ "for(a in a.b(x, y)) {}" };
	Example<pst::For, true>  simple_typed_for{ "for(a: T, U in a + c) {}" };
	Example<pst::For, false> empty_type_for{ "for(a: in a + c) {}" };
	Example<pst::For, false> no_in_for{ "for(a a + c) {}" };

	Example<pst::Class, true> simple_class{ "class x{}" };
	Example<pst::Class, true> complicated_class{ "class x extends y implements z[], d[T] {}" };
	Example<pst::Class, true> nested_class{
		"class outer { class inner { x: i32 = 0; } x: i32 = 0;}"
	};
	Example<pst::Class, true> complicated_extends_class{ "class B extends ref A {}" };
	Example<pst::Class, true> complicated_extends_class2{ "class B extends 1 + 1 {}" };
	Example<pst::Class, true> complicated_implements_class{
		"class B extends A implements ref A, 1 + 1 {}"
	};
	Example<pst::Class, false> empty_extends_class{ "class x extends {}" };
	Example<pst::Class, false> empty_extends_class2{ "class x extends implements z {}" };
	Example<pst::Class, false> multiple_extends_class{ "class x extends y, z {}" };

	Example<pst::Expand, true>  nested_expand{ R"(expand "expand \"return 0;\";")" };
	Example<pst::Expand, false> empty_expand{ "expand ;" };
	Example<pst::Expand, false> unclosed_expand{ "expand \"return 0;;" };

	Example<pst::TemplateStmt, true>  simple_template{ "template () class C {}" };
	Example<pst::TemplateStmt, false> no_template_list{ "template class C {}" };
	Example<pst::TemplateStmt, false> no_statement{ "template ()" };
	Example<pst::TemplateStmt, true>  identifier_like_template_param{
        "template (fref: funptr(type) -> type) fun a(x: fref List[u64]) -> fref u64 = x;"
	};
	Example<pst::TemplateStmt, true> self_template_param{
		"template (self: type) fun b(x: self) -> self = x;"
	};
	Example<pst::TemplateStmt, false> keyword_template_param{ "template (ref: type) class C {}" };

	ClassStmtExample<pst::Stmt, true> class_using{ "using std.math;" };
	ClassStmtExample<pst::Stmt, true> class_using_as{ "using std.math.sqrt as sqrt;" };

	ClassStmtExample<pst::Stmt, true> public_access_block{ "public {}" };
	ClassStmtExample<pst::Stmt, true> private_access_block{ "private {}" };
	ClassStmtExample<pst::Stmt, true> protected_access_block{ "protected {}" };
	ClassStmtExample<pst::Stmt, true> multi_specifier_block{ "public private {}" };
	ClassStmtExample<pst::Stmt, true> simple_specified_field{ "public global x: i32 = 5;" };
	ClassStmtExample<pst::Stmt, true> global_var_field{ "global var x: i32 = 5;" };
	ClassStmtExample<pst::Stmt, true> global_let_field{ "global let x: i32 = 5;" };

	ClassStmtExample<pst::Field, true>  simple_field{ "x: i32 = 5" };
	ClassStmtExample<pst::Field, true>  var_field{ "var x: i32 = 5" };
	ClassStmtExample<pst::Field, true>  let_field{ "let x: i32 = 5" };
	ClassStmtExample<pst::Field, true>  let_field_without_init{ "let x: i32" };
	ClassStmtExample<pst::Field, false> bad_field{ "x = 5" };
	ClassStmtExample<pst::Field, false> bad_field2{ "x : = 5" };

	ClassStmtExample<pst::Method, true> simple_method{
		"fun foo(x: i32, y: i32) -> (i32, i32) = {}"
	};
	ClassStmtExample<pst::Method, true>  mut_method{ "mut fun push(x: i32) = {}" };
	ClassStmtExample<pst::Method, false> mut_after_fun{ "fun mut push(x: i32) = {}" };
	ClassStmtExample<pst::Stmt, true>    public_mut_method{ "public mut fun push(x: i32) = {}" };
	ClassStmtExample<pst::Stmt, false>   mut_field{ "mut x: i32;" };
	Example<pst::Class, true>            mut_methods_in_class{
        "class Foo { mut fun a() -> i64 = 1; mut fun b() = {} fun c() = {} }"
	};
	Example<pst::Class, true>      mut_operator_method{ "class Foo { mut fun prefix -() = {} }" };
	Example<pst::Stmt, false>      mut_fun_outside_class{ "mut fun foo() = {}" };
	Example<pst::CodeBlock, false> mut_fun_in_block{ "{ mut fun foo() = {} }" };
	ClassStmtExample<pst::Stmt, true> template_mut_method{ "template(T: type) mut fun foo() = {}" };

	ClassStmtExample<pst::Constructor, true> default_constructor{ "name(x: i32) = {}", "name" };
	ClassStmtExample<pst::Constructor, true> named_constructor{
		"name.from_pair(p: (i32, i32)) = {}", "name"
	};
	ClassStmtExample<pst::Constructor, false> bad_constructor1{
		"name.(x: i32, y: i32): z(x, y) = {}", "name"
	};
	ClassStmtExample<pst::Constructor, false> bad_constructor2{ "name.(x: i32, y: i32) -> i32 = {}",
		                                                        "name" };

	ClassStmtExample<pst::CopyConstructor, true> simple_copy_ctor{ "name.copy() = {}", "name" };

	ClassStmtExample<pst::MoveConstructor, true> simple_move_ctor{ "name.move() = {}", "name" };

	ClassStmtExample<pst::Destructor, true>  simple_destructor{ "name.destroy() = {}", "name" };
	ClassStmtExample<pst::Destructor, false> non_empty_destructor{ "name.destroy(x: i32) = {}",
		                                                           "name" };

	// @todo Some weird position bug for later
	// Example<pst::Variable, true> simpleVariable{"var x: i32 = 5"};
	// Example<pst::Variable, true> simpleLetVariable{"let x: i32 = 5"};

	Example<pst::While, true> simple_while{ "while (x < 5) {}" };

	Example<pst::UniversalExprHolder, true>  simple_ternary{ "if 5 then '\\n' else y" };
	Example<pst::UniversalExprHolder, false> bad1_ternary{ "if if 5 then x else y" };
	Example<pst::UniversalExprHolder, false> bad2_ternary{ "+ if 5 then x else y" };
	Example<pst::UniversalExprHolder, false> bad3_ternary{ "if 5 else y" };
	Example<pst::UniversalExprHolder, true>  const_ternary{ "if const a == b then x else y" };
	Example<pst::UniversalExprHolder, true>  const_ternary_group{ "if const (a) then x else y" };
	Example<pst::UniversalExprHolder, false> const_ternary_no_condition{ "if const then x else y" };
	Example<pst::UniversalExprHolder, false> const_ternary_no_else{ "if const a then x" };

	Example<pst::UniversalExprHolder, true> range_operator{ "x[1 .. 10]" };
	Example<pst::UniversalExprHolder, true> range_operator_to{ "x[.. 10]" };
	Example<pst::UniversalExprHolder, true> range_operator_from{ "x[1 ..]" };
	Example<pst::UniversalExprHolder, true> range_operator_no_spaces{ "x[1..10]" };

	Example<pst::ExprStmt, true>  simple_assign{ "x = y" };
	Example<pst::ExprStmt, true>  simple_string_assign{ "x = \"left\"" };
	Example<pst::ExprStmt, false> bad_assign{ "x = y = z" };
	Example<pst::ExprStmt, false> bad_operator{ "x = y z + 3" };
	// A prefix operator only starts the whole expression, otherwise it needs parentheses.
	Example<pst::UniversalExprHolder, false> prefix_right_after_binary{ "x * -1" };
	Example<pst::UniversalExprHolder, true>  prefix_after_binary_in_parentheses{ "x * (-1)" };

	Example<pst::UniversalExprHolder, true> simple_operators{ "++ ++ 3 + 5 ++" };
	Example<pst::UniversalExprHolder, true> text_operator{ "++ ++ 3 + 5 kg ++" };
	Example<pst::UniversalExprHolder, true> new_operators{ "<> 3 <> 'x' <>" };
	Example<pst::UniversalExprHolder, true> all_integer_operators{ "1 + 2 - 3 * 4 / 5 % 6 ** 7" };
	Example<pst::UniversalExprHolder, true> all_boolean_operators{
		"true and true or false and not false"
	};
	Example<pst::UniversalExprHolder, true>  prefix_named{ "ref const T.Y" };
	Example<pst::UniversalExprHolder, false> bad_operators{ "++ ++ ++ ++" };

	Example<pst::UniversalExprHolder, true> simple_block_expr{ "x::size() + {return 2;}" };

	Example<pst::UniversalExprHolder, true> simple_round_expr{ "x.?y + (x, y)" };

	Example<pst::UniversalExprHolder, true> simple_chain_expr{ "(x * t).y.z(4)[3]" };

	Example<pst::UniversalExprHolder, true> simple_template_expr{ "(x * t).y[x, y]::z[abc](4)[3]" };

	Example<pst::FlowPattern, true> flow_tuple_simple{ "(1, x)" };
	Example<pst::FlowPattern, true> flow_tuple_nested{ "(1, (x, _))" };
	Example<pst::FlowPattern, true> flow_deconstructor_simple{ "Point(x, y)" };
	Example<pst::FlowPattern, true> flow_deconstructor_nested{ "Circle(Point(0, 0), r)" };
	Example<pst::FlowPattern, true> flow_as_binding{ "Rectangle(a, b) as rect" };
	Example<pst::FlowPattern, true> flow_type_constraint_simple{ "x : A | B" };
	Example<pst::FlowPattern, true> flow_type_constraint_tuple{ "(a, b) : Point" };
	Example<pst::FlowPattern, true> flow_full_deconstructor{ "Rectangle(w, h) as rect : Shape" };
	Example<pst::FlowPattern, true> flow_full_wildcard{ "_ as value : A | B" };
	Example<pst::FlowPattern, true> flow_subpattern_complex{
		"Response(200, Payload(u as user : User, _ as token : Token))"
	};
	Example<pst::FlowPattern, true>  flow_subpattern_in_tuple{ "(x : i32, y as coord_y : f64)" };
	Example<pst::FlowPattern, true>  flow_block_expr{ "{ x + y * z; }" };
	Example<pst::FlowPattern, false> flow_tuple_empty{ "()" };
	Example<pst::FlowPattern, false> flow_tuple_unclosed{ "(1, x" };
	Example<pst::FlowPattern, false> flow_deconstructor_empty_args{ "None()" };
	Example<pst::FlowPattern, false> flow_deconstructor_unclosed{ "Point(x, y" };
	Example<pst::FlowPattern, false> flow_as_binding_no_identifier{ "(a, b) as" };
	Example<pst::FlowPattern, false> flow_as_binding_keyword{ "_ as if" };
	Example<pst::FlowPattern, false> flow_type_constraint_no_type{ "x :" };

	Example<pst::AssignmentExprHolder, true> match_big{
		R"(match (x) {
        case 1                  = print("one");
        case "kajak"            = 1;
        case my_var             = true; 
        case true              	= { let y = x + 1; return y; };
        case (0, 0)             = false;
        case (_, 0)             = print("four");
        case { x == true; }     = print("five");
        case Even(x)            = print("six");
        case Rectangle(_, _) as colorful : Colorful = print("seven");
        case Y(X(x1, x2) as x, y)                   = print("eight");
        case (a, b) if a > 0 and b > 0              = print("nine");
                    if a < 0 and b < 0              = print("ten");
        case _ : A | C                              = print("eleven");
        case _                                      = print("did not match");
    })"
	};
	Example<pst::AssignmentExprHolder, true>  match_no_cases_in_block{ R"(match (value) {})" };
	Example<pst::AssignmentExprHolder, false> match_no_value_expr{ R"(match { case _ = 1; })" };
	Example<pst::AssignmentExprHolder, false> match_no_parens_for_value{
		R"(match x { case _ = 1; })"
	};
	Example<pst::AssignmentExprHolder, false> match_empty_parens_for_value{
		R"(match () { case _ = 1; })"
	};
	Example<pst::AssignmentExprHolder, false> match_no_curly_braces{ R"(match(x))" };
	Example<pst::AssignmentExprHolder, false> match_unclosed_curly_braces{
		R"(match(x) { case _ = 1)"
	};
	Example<pst::AssignmentExprHolder, false> match_case_no_pattern{ R"(match(x) { case = 1; })" };
	Example<pst::AssignmentExprHolder, false> match_case_no_body{ R"(match(x) { case 1; })" };
	Example<pst::AssignmentExprHolder, false> match_case_no_equals{
		R"(match(x) { case 1 "one"; })"
	};
	Example<pst::AssignmentExprHolder, false> match_case_if_guard_no_condition{
		R"(match(x) { case _ if = 1; })"
	};
	Example<pst::AssignmentExprHolder, false> match_case_if_guard_no_body{
		R"(match(x) { case _ if x > 0; })"
	};
	Example<pst::AssignmentExprHolder, false> match_if_after_default_branch{
		R"(match(x) { case _ = 1; if x > 10 = 2; })"
	};
	Example<pst::AssignmentExprHolder, false> match_default_branch_after_if{
		R"(match(x) { case _ if x > 10 = 2; = 2; })"
	};
	Example<pst::AssignmentExprHolder, false> match_junk_between_cases{
		R"(match(x) { case 1 = "one"; let y = 5; case 2 = "two"; })"
	};

	void exampleTests() {
		for (auto e: examples) {
			std::println(std::cerr, "{}", e->code);
			assertTrue((*e)(), e->message(), false);
		}
	}

	/** Reject invalid targets in the parser and resume at the following statement. */
	void testActionTargetErrors() {
		const auto check = [&](const std::string& code,
		                       std::string_view   diagnostic_name,
		                       std::string_view   phrase,
		                       std::string_view   invalid_token,
		                       pst::ElementKind   following_kind) {
			auto parsed = pst::ParsedPST<>::fromContents(code, pst::PSTType::Program);
			ASSERT_EQUAL(u64{ 1 }, parsed->getLogger()->errorCount());
			ASSERT_EQUAL(u64{ 1 }, parsed->getLogger()->messageCount());
			std::stringstream output;
			parsed->getLogger()->terminalPrint(output);
			assertTrue(output.str().find(phrase) != std::string::npos, code + "\n" + output.str());

			std::vector<base::CRef<dia::dia_args::Diagnostic>> diagnostics;
			parsed->getLogger()->collectDiagnostics(diagnostics);
			ASSERT_EQUAL(usize{ 1 }, diagnostics.size());
			ASSERT_EQUAL(diagnostic_name, diagnostics[0]->main_message.metadata.name);
			if (!invalid_token.empty()) {
				const auto* location = dynamic_cast<const dia::dia_args::CodeLocationComponent*>(
					&*diagnostics[0]->main_message.arguments.at("code_location")
				);
				ASSERT_TRUE(location != nullptr);
				ASSERT_EQUAL(u64{ 1 }, location->location.line);
				ASSERT_EQUAL(code.find(invalid_token) + 1, location->location.column);
			}

			auto statements = parsed->getRootElement().illegalAccess().value()->getStatements();
			ASSERT_TRUE(!statements.empty());
			ASSERT_EQUAL(
				following_kind, statements.back().illegalAccess().value()->getElementKind()
			);
			if (following_kind == pst::ElementKind::Action) {
				ASSERT_HAS_VALUE(statements.back().illegalAccess().value().dynamicCast<pst::Return>(
				));
			}
		};

		struct Case {
			std::string_view target;
			std::string_view diagnostic;
			std::string_view phrase;
			std::string_view invalid_token;
		};

		const std::array cases = {
			Case{ .target        = "42",
			      .diagnostic    = "invalid_control_flow_target",
			      .phrase        = "Expected a control-flow target",
			      .invalid_token = "42" },
			Case{ .target        = "\"while\"",
			      .diagnostic    = "invalid_control_flow_target",
			      .phrase        = "Expected a control-flow target",
			      .invalid_token = "\"while\"" },
			Case{ .target        = "true",
			      .diagnostic    = "invalid_control_flow_target",
			      .phrase        = "Expected a control-flow target",
			      .invalid_token = "true" },
			Case{ .target        = "while[i32]",
			      .diagnostic    = "control_flow_target_arguments",
			      .phrase        = "cannot have arguments or indexing",
			      .invalid_token = "[" },
			Case{ .target        = "target[i32]",
			      .diagnostic    = "control_flow_target_arguments",
			      .phrase        = "cannot have arguments or indexing",
			      .invalid_token = "[" },
			Case{ .target        = "while[A[B]]",
			      .diagnostic    = "control_flow_target_arguments",
			      .phrase        = "cannot have arguments or indexing",
			      .invalid_token = "[" },
			Case{ .target        = "target(A())",
			      .diagnostic    = "control_flow_target_arguments",
			      .phrase        = "cannot have arguments or indexing",
			      .invalid_token = "(" },
			Case{ .target        = "target.member",
			      .diagnostic    = "unexpected_control_flow_target_tokens",
			      .phrase        = "Unexpected tokens after",
			      .invalid_token = "." },
			Case{ .target        = "target extra",
			      .diagnostic    = "unexpected_control_flow_target_tokens",
			      .phrase        = "Unexpected tokens after",
			      .invalid_token = "extra" },
			Case{ .target        = "target + 1",
			      .diagnostic    = "unexpected_control_flow_target_tokens",
			      .phrase        = "Unexpected tokens after",
			      .invalid_token = "+" },
			Case{ .target        = "while:{i32}",
			      .diagnostic    = "unexpected_control_flow_target_tokens",
			      .phrase        = "Unexpected tokens after",
			      .invalid_token = ":" },
		};
		for (const auto action: { "break", "continue" }) {
			for (const auto& test_case: cases) {
				check(
					base::strConcat(action, " ", test_case.target, "; return 7;"),
					test_case.diagnostic,
					test_case.phrase,
					test_case.invalid_token,
					pst::ElementKind::Action
				);
			}
			for (const auto& [next_statement, kind]: {
					 std::pair{ "return 7;", pst::ElementKind::Action },
					 std::pair{ "var value = 7;", pst::ElementKind::Variable },
					 std::pair{ "while (true) {}", pst::ElementKind::While },
				 }) {
				check(
					base::strConcat(action, " while[i32]; ", next_statement),
					"control_flow_target_arguments",
					"cannot have arguments or indexing",
					"[",
					kind
				);
				check(
					base::strConcat(action, " while ", next_statement),
					"missing_control_flow_target_semicolon",
					"after the control-flow target",
					"",
					kind
				);
			}
		}
	}

	void diagnosticTests() {
		using dia::testDiagnosticMessage;
		std::stringstream ss;

		testDiagnosticMessage<pst::error::BlockStartError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::error::DuplicateSemicolon>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::error::MisplacedMutError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::error::MutBeforeViewError>(
			ss, dia::SourcePosition::fakePosition(), "ref"
		);
		testDiagnosticMessage<pst::BadStatementChoice<pst::Using>>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::NonEmptyError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::NoSpecifierError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::PatternArgumentCountError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::PatternBracketError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::ForBracketError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::TemplateNotDeclarationError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::VariableNoTypeAndValueError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::BadValueError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MoreThanValueError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadUnitExprError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MultipleTernaryError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::PartialTernaryError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::ImproperTernaryError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadStrValueError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MoreThanStrValueError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadRoundExprError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MatchRoundBracketError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::NotACaseExpression>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MatchCurlyBracketError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::OnlyPrefixError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::PrefixAfterBinaryOperatorError>(
			ss, dia::SourcePosition::fakePosition(), "*", "-"
		);
		testDiagnosticMessage<pst::BadCharValueError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MoreThanCharValueError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadChainExprError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadCallError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadBlockError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::NoAtomError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MultipleAssignmentError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadAccessError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::EmptyStatementError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::UnrecognizedPatternInCaseError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::RoundExprStartError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::MatchCaseWithNoBodyError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::DoubleDefaultBranchError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::UnconditionedBranchAfterConditionedError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::AttrStarError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::EmptyExprError>(
			ss, dia::SourcePosition::fakePosition(), "DUMMY TOKEN"
		);
		testDiagnosticMessage<pst::BadSelectorError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::BadSpecifierCallError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::InvalidControlFlowTargetError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::ControlFlowTargetArgumentsError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::UnexpectedControlFlowTargetTokensError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::MissingControlFlowTargetSemicolonError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::InvalidExternContentWarning>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::NoExternArgumentError>(ss, dia::SourcePosition::fakePosition());
		testDiagnosticMessage<pst::ReservedOperatorFunNameError>(
			ss, dia::SourcePosition::fakePosition(), std::string("->")
		);
		testDiagnosticMessage<pst::AssignmentOperatorFunNameError>(
			ss, dia::SourcePosition::fakePosition(), std::string("+*=")
		);
		testDiagnosticMessage<pst::BracketOperatorOutsideClassError>(
			ss, dia::SourcePosition::fakePosition(), std::string("()")
		);
		testDiagnosticMessage<pst::BracketOperatorNameNotEmptyError>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::error::BracketOperatorFixityError>(
			ss, dia::SourcePosition::fakePosition()
		);

		testDiagnosticMessage<
			pst::OpeningBracketMissingError<pst::internal::NameGetters::inheritanceList>>(
			ss, dia::SourcePosition::fakePosition(), lexer::Token::BracketType::Round
		);
		testDiagnosticMessage<pst::EmptyListError<pst::internal::NameGetters::inheritanceList>>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::EmptyListElementError<pst::internal::NameGetters::inheritanceList>>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::EmptyFieldError<pst::internal::NameGetters::inheritanceList>>(
			ss, dia::SourcePosition::fakePosition()
		);
		testDiagnosticMessage<pst::NoSeparatorError<pst::internal::NameGetters::inheritanceList>>(
			ss, dia::SourcePosition::fakePosition()
		);
		std::cerr << ss.str();
	}

	/**
	 * @brief Prints the text of the diagnostics into a string.
	 */
	template<class Element>
	static std::string renderedDiagnostics(CRef<pst::ParsedPST<Element>> parsed) {
		std::stringstream raw;
		parsed->getLogger()->terminalPrint(raw);
		return raw.str();
	}

	/**
	 * @brief Tests the error messages that reference `Sentinels` (tokens that act as a boundary
	 * like EOF, end of brackets, etc.). These errors shouldn't directly reference `Sentinel` tokens
	 * and should describe them properly.
	 */
	void sentinelMessageTests() {
		// Tests regarding the end of a fallback window.
		{
			auto parsed = pst::ParsedPST<>::fromContents(
				"fun main() = {\n    var\n}\n", pst::PSTType::Program
			);
			const std::string text = renderedDiagnostics(parsed.ref());

			assertTrue(
				text.find("Sentinel") == std::string::npos,
				base::strConcat("the internal token kind leaked into the message, got:\n", text)
			);
			assertTrue(
				text.find("the end of the statement") != std::string::npos,
				base::strConcat("a trailing `var` should describe the boundary, got:\n", text)
			);
			assertTrue(
				text.find("''") == std::string::npos,
				base::strConcat("an empty quoted payload was printed, got:\n", text)
			);
			// The caret must point at the boundary, not leak a later token.
			assertTrue(
				text.find(":3:1") != std::string::npos,
				base::strConcat("the caret moved away from the boundary, got:\n", text)
			);
		}

		// Tests regarding the end of a file.
		{
			auto parsed
				= pst::ParsedPST<pst::FlowPattern>::fromContents("(a, b) as", pst::PSTType::Program);
			const std::string text = renderedDiagnostics(parsed.ref());

			assertTrue(
				text.find("Sentinel") == std::string::npos,
				base::strConcat("the internal token kind leaked into the message, got:\n", text)
			);
			assertTrue(
				text.find("but got: EOF.") != std::string::npos,
				base::strConcat("a truncated pattern should report EOF, got:\n", text)
			);
		}

		// Tests regarding the end of a bracketed expression.
		{
			auto parsed = pst::ParsedPST<>::fromContents(
				"fun main() = {\n    match (x) {\n        case (a, b) as\n    }\n}\n",
				pst::PSTType::Program
			);
			const std::string text = renderedDiagnostics(parsed.ref());

			assertTrue(
				text.find("Sentinel") == std::string::npos,
				base::strConcat("the internal token kind leaked into the message, got:\n", text)
			);
			assertTrue(
				text.find("the end of the '}' group") != std::string::npos,
				base::strConcat(
					"a pattern cut by a closing brace should name the group, got:\n", text
				)
			);
		}

		{
			auto parsed = pst::ParsedPST<>::fromContents(
				"fun main() = {\n    var if = 10;\n}\n", pst::PSTType::Program
			);
			const std::string text = renderedDiagnostics(parsed.ref());

			assertTrue(
				text.find("Keyword 'if'") != std::string::npos,
				base::strConcat("a real keyword lost its rendering, got:\n", text)
			);
			assertTrue(
				text.find("Sentinel") == std::string::npos,
				base::strConcat("a real keyword was reported as a sentinel, got:\n", text)
			);
		}
	}

	/**
	 * @brief A class statement whose name cannot be parsed must not crash the parser.
	 */
	void classWithoutNameTests() {
		for (const std::string_view code:
		     { "class {}\n", "fun class() = {}\n", "let a: class = ()\n" }) {
			auto parsed = pst::ParsedPST<>::fromContents(code, pst::PSTType::Program);

			assertTrue(
				parsed->hasErrors(),
				base::strConcat("`", code, "` is invalid and should produce a diagnostic")
			);
			const std::string text = renderedDiagnostics(parsed.ref());
			assertTrue(
				text.find("Expected an identifier here") != std::string::npos,
				base::strConcat("expected an identifier diagnostic, got:\n", text)
			);
		}
	}

	/**
	 * @brief Parses a program with a single parsing error and checks that the broken statement was
	 * dropped as a whole while the following code was parsed.
	 */
	void assertRecovered(
		std::string_view code, std::string_view dropped_element, std::string_view kept_element
	) {
		auto              parsed      = pst::ParsedPST<>::fromContents(code, pst::PSTType::Program);
		const std::string diagnostics = renderedDiagnostics(parsed.ref());
		assertTrue(
			parsed->getLogger()->errorCount() == 1,
			base::strConcat("expected exactly one error for `", code, "`, got:\n", diagnostics)
		);

		std::stringstream tree;
		parsed->dprint(tree);
		assertTrue(
			tree.str().find(dropped_element) == std::string::npos,
			base::strConcat(
				"`", dropped_element, "` should be dropped from `", code, "`, got:\n", tree.str()
			)
		);
		assertTrue(
			tree.str().find(kept_element) != std::string::npos,
			base::strConcat(
				"`", kept_element, "` should be kept in `", code, "`, got:\n", tree.str()
			)
		);
	}

	/**
	 * @brief Tests that an error inside an element that changes the parser context is handled by
	 * the statement fallback instead of leaving a partially parsed element in the tree.
	 */
	void contextRecoveryTests() {
		assertRecovered("class 5 { }\nfun g() = {}", "\"Class\"", R"("value" : "g")");
		assertRecovered("class { }\nfun g() = {}", "\"Class\"", R"("value" : "g")");
		assertRecovered("namespace { }\nfun g() = {}", "\"Namespace\"", R"("value" : "g")");
		assertRecovered("namespace { ;; }\nfun g() = {}", "\"Namespace\"", R"("value" : "g")");
		assertRecovered("fun 5() = { }\nfun g() = {}", R"("value" : "5")", R"("value" : "g")");
		assertRecovered("fun f() = { while { } let a = 1; }", "\"While\"", "\"Let\"");
		assertRecovered("fun f() = { if { } let a = 1; }", "\"If\"", "\"Let\"");
		assertRecovered("fun f() = { for x { a = b } let k = 1; }", "\"For\"", "\"Let\"");
		assertRecovered(
			"template(T: type) fun 5() = {}\nfun g() = {}",
			"\"Template Statement\"",
			R"("value" : "g")"
		);
		assertRecovered(
			"template(T: type) class 5 {}\nfun g() = {}",
			"\"Template Statement\"",
			R"("value" : "g")"
		);
		assertRecovered(
			"template class C {}\nfun g() = {}", "\"Template Statement\"", R"("value" : "g")"
		);
		assertRecovered(
			"fun f() = { template class C {} let a = 1; }", "\"Template Statement\"", "\"Let\""
		);
		assertRecovered(
			"fun f() = { template(T: type) let = 5; let a = 1; }",
			"\"Template Statement\"",
			"\"Let\""
		);
	}

	/**
	 * @brief Tests that a program always has a root element, even when it could not be tokenized
	 * or a parsing error was not caught by any statement fallback.
	 */
	void rootAlwaysExistsTests() {
		for (std::string_view code:
		     { "\"abc", "}", "\xff\xfe", "@@@", "fun f() = {}\n@5\nfun g() = {}" }) {
			auto parsed = pst::ParsedPST<>::fromContents(code, pst::PSTType::Program);
			assertTrue(parsed->hasErrors(), base::strConcat("expected errors for `", code, "`"));
			assertTrue(
				parsed->getRootElement().illegalAccess().has_value(),
				base::strConcat("missing root element for `", code, "`")
			);
		}
	}

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(exampleTests);
		TESTER_ADD_TEST(testActionTargetErrors);
		TESTER_ADD_TEST(diagnosticTests);
		TESTER_ADD_TEST(sentinelMessageTests);
		TESTER_ADD_TEST(classWithoutNameTests);
		TESTER_ADD_TEST(contextRecoveryTests);
		TESTER_ADD_TEST(rootAlwaysExistsTests);
	}

public:
	~PSTErrorTests() override = default;
};

std::vector<PSTErrorTests::GenExample*> PSTErrorTests::examples = {};

TESTER_COMMON_MAIN("/src/compiler/core/frontend/pst_parser/tests/");
