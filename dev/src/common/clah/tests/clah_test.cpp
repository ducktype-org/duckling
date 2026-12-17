// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/str/str_utils.hpp>

#include <clah/clah.hpp>
#include <tester/tester.hpp>

#include <array>
#include <iostream>
#include <sstream>
#include <string_view>

class ClahTester: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS ClahTester


public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(simpleTest);
		TESTER_ADD_TEST(positionalTest);
		TESTER_ADD_TEST(emptyArgumentsTest);
		TESTER_ADD_TEST(namedTest);
		TESTER_ADD_TEST(flagTest);
		TESTER_ADD_TEST(multipleFlagsTest);
		TESTER_ADD_TEST(weirdCases);
		TESTER_ADD_TEST(noDefaultValueParser);
		TESTER_ADD_TEST(escapingTest);
		TESTER_ADD_TEST(helpMessageLongEntryWrappingTest);
		TESTER_ADD_TEST(positionalHelpDocumentationTest);

		// Subcommands tests.
		TESTER_ADD_TEST(subcommandBasicTest);
		TESTER_ADD_TEST(subcommandNestedTest);
		TESTER_ADD_TEST(invalidCommandNameTest);
		TESTER_ADD_TEST(globalOptionsTest);
		TESTER_ADD_TEST(preHandlerAndHandlerExecutionOrder);
		TESTER_ADD_TEST(requiredParameterValidation);
		TESTER_ADD_TEST(nestedCommandValidationTest);
		TESTER_ADD_TEST(executeReturnValueTest);
		TESTER_ADD_TEST(executeArgsReturnValueTest);
		TESTER_ADD_TEST(executeReportsErrorsTest);
		TESTER_ADD_TEST(executeSuccessExitTest);
		TESTER_ADD_TEST(missingPositionalTest);
		TESTER_ADD_TEST(unnamedSubcommandTest);
		TESTER_ADD_TEST(coexistingSubcommandsAndPositionals);
		TESTER_ADD_TEST(duplicateSubcommand);
		TESTER_ADD_TEST(parameterAliasValidationTest);
		TESTER_ADD_TEST(conditionalParameterTest);
		TESTER_ADD_TEST(mixedGlobalAndLocalParameters);
		TESTER_ADD_TEST(argumentParsingTest);
		TESTER_ADD_TEST(categoryParserTest);
		TESTER_ADD_TEST(categoryListParserTest);
		TESTER_ADD_TEST(shortParameterAttachedValueTest);
		TESTER_ADD_TEST(shortParameterAttachedValueErrorsTest);
	}

private:
	void simpleTest() {
		auto       par = clah::Clah("prog");
		std::array argv{ "./prog", "1", "test", "3" };
		auto       res = par.parse(argv.size(), argv.begin());

		ASSERT_EQUAL("prog", res.getFilePath());
		ASSERT_EQUAL("1 test 3", res.getArgs());
		ASSERT_EQUAL(0, res.getNamedParameterCount());
		ASSERT_EQUAL(0, res.getFlagCount());
		ASSERT_EQUAL(0, res.getPositionalParameterCount());
		ASSERT_EQUAL(3, res.getExtraParameterCount());

		ASSERT_EQUAL("1", *res.getExtra<std::string>(0));
		ASSERT_EQUAL("test", *res.getExtra<std::string>(1));
		ASSERT_EQUAL("3", *res.getExtra<std::string>(2));
	}

	void positionalTest() {
		auto par = clah::Clah("prog")
		               .addPositional(clah::StringParser::make())
		               .addPositional(clah::IntParser::make())
		               .addPositional(clah::RangeParser::make())
		               .setDefaultValueParser(clah::RangeParser::make());

		std::array argv{ "prog", "test", "2", "-2..3", "-5..-1" };
		auto       res = par.parse(argv.size(), argv.begin());

		ASSERT_EQUAL("prog", res.getFilePath());  // now, prog is invoked without "./"
		ASSERT_EQUAL(0, res.getNamedParameterCount());
		ASSERT_EQUAL(0, res.getFlagCount());
		ASSERT_EQUAL(3, res.getPositionalParameterCount());
		ASSERT_EQUAL(1, res.getExtraParameterCount());

		ASSERT_EQUAL("test", res.getPositional<std::string>(0));
		ASSERT_EQUAL(2, res.getPositional<i64>(1));

		const auto range = res.getPositional<clah::RangeParser::Range>(2);
		ASSERT_EQUAL(-2, range.begin);
		ASSERT_EQUAL(3, range.end);

		const auto extra_range = res.getExtra<clah::RangeParser::Range>(0).value();
		ASSERT_EQUAL(-5, extra_range.begin);
		ASSERT_EQUAL(-1, extra_range.end);

		argv.back() = "-2..x";
		assertThrows<clah::exceptions::InvalidParameterName>(
			[&]() { par.parse(argv.size(), argv.begin()); },
			"A malformed range should be rejected as an unknown option."
		);
	}

	void emptyArgumentsTest() {
		auto clah = clah::Clah("prog").add(
			clah::ParamBuilder::ofValue(clah::StringParser::make())
				.addLongName("value")
				.addShortDesc("A string value.")
				.build()
		);
		const std::string        args  = R"("" "" --value "" tail "" "")";
		const auto               words = base::strSplit(args);
		std::vector<const char*> argv{ "./prog" };
		for (const auto& word: words) argv.push_back(word == "\"\"" ? "" : word.c_str());

		const std::array results{ clah.parse(argv.size(), argv.data()), clah.parseArgs(args) };
		const std::array expected_extras{ "", "", "tail", "", "" };
		for (const auto& result: results) {
			ASSERT_EQUAL("", result.getValue<std::string>("value").value());
			ASSERT_EQUAL(expected_extras.size(), result.getExtraParameterCount());
			for (usize i = 0; i < expected_extras.size(); ++i)
				ASSERT_EQUAL(expected_extras.at(i), result.getExtra<std::string>(i).value());
		}
	}

	void namedTest() {
		auto       par = clah::Clah("prog")
		                     .setDefaultValueParser(clah::IntParser::make())
		                     .add(
								 clah::ParamBuilder::ofValue(clah::IntParser::make())
									 .addShortName('n')
									 .addLongName("nnn")
									 .addShortDesc("Desc")
									 .required()
									 .build()
							 );
		std::array argv{ "./prog", "-1", "-n", "-20" };
		auto       res = par.parse(argv.size(), argv.begin());

		ASSERT_EQUAL(1, res.getNamedParameterCount());
		ASSERT_EQUAL(0, res.getFlagCount());
		ASSERT_EQUAL(0, res.getPositionalParameterCount());
		ASSERT_EQUAL(1, res.getExtraParameterCount());

		ASSERT_EQUAL(-1, res.getExtra<i64>(0).value());
		ASSERT_EQUAL(-20, res.getValue<i64>('n').value());
		ASSERT_EQUAL(-20, res.getValue<i64>("nnn").value());
		ASSERT_EQUAL("-20", res.getRaw('n').value());

		ASSERT_EQUAL(true, res.isParam('n'));
		ASSERT_EQUAL(false, res.isParam("sth"));
	}

	void flagTest() {
		auto       par = clah::Clah("prog")
		                     .setDefaultValueParser(clah::IntParser::make())
		                     .add(
								 clah::ParamBuilder::ofFlag()
									 .addShortName('f')
									 .addLongName("flag")
									 .addShortDesc("Desc")
									 .build()
							 );
		std::array argv{ "./prog" };
		auto       res = par.parse(argv.size(), argv.begin());

		ASSERT_EQUAL(0, res.getNamedParameterCount());
		ASSERT_EQUAL(0, res.getFlagCount());
		ASSERT_EQUAL(0, res.getPositionalParameterCount());
		ASSERT_EQUAL(0, res.getExtraParameterCount());

		std::array argv2{ "./prog", "-f", "123" };
		auto       res2 = par.parse(argv2.size(), argv2.begin());

		ASSERT_EQUAL(0, res2.getNamedParameterCount());
		ASSERT_EQUAL(1, res2.getFlagCount());
		ASSERT_EQUAL(0, res2.getPositionalParameterCount());
		ASSERT_EQUAL(1, res2.getExtraParameterCount());

		ASSERT_EQUAL(123, res2.getExtra<i64>(0).value());
		ASSERT_EQUAL(true, res2.isFlag('f'));
		ASSERT_EQUAL(true, res2.isFlag("flag"));
	}

	void multipleFlagsTest() {
		auto par
		    = clah::Clah("prog")
		          .setDefaultValueParser(clah::IntParser::make())
		          .add(clah::ParamBuilder::ofFlag().addShortName('a').addShortDesc("Desc").build())
		          .add(clah::ParamBuilder::ofFlag().addShortName('b').addShortDesc("Desc").build())
		          .add(
					  clah::ParamBuilder::ofValue(clah::IntParser::make())
						  .addShortName('c')
						  .addShortDesc("Desc")
						  .build()
				  );

		std::array argv{ "./prog", "-abc", "-123" };
		auto       res = par.parse(argv.size(), argv.begin());

		ASSERT_EQUAL(2, res.getFlagCount());
		ASSERT_EQUAL(1, res.getNamedParameterCount());

		ASSERT_EQUAL(true, res.isFlag('a'));
		ASSERT_EQUAL(true, res.isFlag('b'));
		ASSERT_EQUAL(-123, res.getValue<i64>('c').value());
	}

	void weirdCases() {
		auto       par = clah::Clah("prog");
		std::array argv{ "./prog", "--" };

		assertThrows<clah::exceptions::ExpectedParameterIdentifier>(
			[&]() { par.parse(argv.size(), argv.data()); },
			"Should throw ExpectedParameterIdentifier exception."
		);
	}

	void noDefaultValueParser() {
		auto clah = clah::Clah("prog")
		                .addPositional(clah::IntParser::make())
		                .setDefaultValueParser(nullptr);
		ASSERT_EQUAL(true, nullptr == clah.getDefaultValueParser());  // Sketchy

		std::array argv{ "./prog", "-123" };
		auto       res = clah.parse(argv.size(), argv.begin());

		ASSERT_EQUAL(0, res.getExtraParameterCount());
		ASSERT_EQUAL(1, res.getPositionalParameterCount());
		ASSERT_EQUAL(-123, res.getPositional<i64>(0));

		try {
			clah.parseArgs(R"(-123 "" tail)");
		} catch (const clah::exceptions::NoDefaultValueParser& e) {
			ASSERT_TRUE(std::string_view(e.what()).ends_with(R"(Extra values: "..."" tail")"));
			return;
		}
		fail("Should throw NoDefaultValueParser for a quoted extra argument.");
	}

	void escapingTest() {
/// We need this define because of the usages below
/// - the std::string_view can't be used with string literal to create a vector
/// - const char* can't be automatically concatenated by the compiler with the string literal
#define STR_ARG "a \" b"

		auto clah = clah::Clah("prog").add(
			clah::ParamBuilder::ofValue(clah::StringParser::make())
				.addShortName('f')
				.addLongName("file")
				.addShortDesc("test")
				.build()
		);
		// The const char* has to stay because the clah.parse requires this signature.
		auto correctly_parses_argument
		    = [&](const std::vector<const char*>& argv, const std::string& expected) {
				  auto res = clah.parse(argv.size(), argv.data());
				  ASSERT_EQUAL(expected, *res.getValue<std::string>('f'));
			  };
		correctly_parses_argument({ "./prog", "-f", STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "-f=", STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "-f", "=" STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "-f=" STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "--file", STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "--file=", STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "--file", "=" STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "--file=" STR_ARG }, STR_ARG);
		correctly_parses_argument({ "./prog", "--file=abc" }, "abc");
	}

	void helpMessageLongEntryWrappingTest() {
		auto clah = clah::Clah("prog")
		                .add(
							clah::ParamBuilder::ofFlag()
								.addLongName("option-name-that-exceeds-padding")
								.addShortDesc("Option description.")
								.build()
						)
		                .addSubcommand(
							clah::Clah("command-name-that-exceeds-padding", "Command description.")
						)
		                .addSubcommand(clah::Clah("short", "Short command description."));

		std::array argv{ "./prog" };
		auto       result       = clah.parse(argv.size(), argv.data());
		auto       help_message = clah::HelpMessageGenerator::generate(clah, result);
		auto       indentation  = std::string(27, ' ');

		ASSERT_TRUE(
			help_message.find(
				"  --option-name-that-exceeds-padding\n" + indentation + "Option description."
			)
		    != std::string::npos
		);
		ASSERT_TRUE(
			help_message.find(
				" command-name-that-exceeds-padding\n" + indentation + "Command description."
			)
		    != std::string::npos
		);
		ASSERT_TRUE(
			help_message.find(" short                     Short command description.")
		    != std::string::npos
		);
	}

	void positionalHelpDocumentationTest() {
		auto clah
		    = clah::Clah("prog")
		          .addPositional(
					  clah::CategoryParser::make("option", std::vector<std::string>{ "set", "del" }),
					  "Breakpoint operation. Possible values are: set, del."
				  )
		          .addPositional(clah::IntParser::make("line"), "Source line number.")
		          .addPositional(
					  clah::StringParser::make("argument-name-that-exceeds-padding"),
					  "Long argument description."
				  );

		std::array argv{ "./prog", "set", "42", "value" };
		auto       result       = clah.parse(argv.size(), argv.data());
		auto       help_message = clah::HelpMessageGenerator::generate(clah, result);

		ASSERT_TRUE(
			help_message.find(
				"Command arguments:\n- <option>" + std::string(17, ' ')
		        + "Breakpoint operation. Possible values are: set, del."
			)
		    != std::string::npos
		);
		ASSERT_TRUE(
			help_message.find("- <line>" + std::string(19, ' ') + "Source line number.")
		    != std::string::npos
		);
		ASSERT_TRUE(
			help_message.find(
				"- <argument-name-that-exceeds-padding>\n" + std::string(27, ' ')
		        + "Long argument description."
			)
		    != std::string::npos
		);

		auto undocumented
		    = clah::Clah("undocumented").addPositional(clah::StringParser::make("value"));
		std::array undocumented_argv{ "./undocumented", "value" };
		auto       undocumented_result
		    = undocumented.parse(undocumented_argv.size(), undocumented_argv.data());
		auto undocumented_help
		    = clah::HelpMessageGenerator::generate(undocumented, undocumented_result);

		ASSERT_TRUE(undocumented_help.find("Command arguments:") == std::string::npos);
	}

	void subcommandBasicTest() {
		auto clah = clah::Clah("prog").addSubcommand(
			clah::Clah("test", "A test command")
				.add(clah::ParamBuilder::ofFlag().addShortName('f').addShortDesc("desc").build())
		);

		std::array argv{ "./prog", "test", "-f" };
		auto       res = clah.parse(argv.size(), argv.data());

		ASSERT_EQUAL("test", res.getMatchedCommand().value()->getName());
		ASSERT_EQUAL("A test command", res.getMatchedCommand().value()->getDescription());
		ASSERT_EQUAL(true, res.isFlag('f'));

		const auto& path = res.getCommandPath();
		ASSERT_EQUAL(2, path.size());
		ASSERT_EQUAL("prog", path[0]->getName());
		ASSERT_EQUAL("test", path[1]->getName());
	}

	void subcommandNestedTest() {
		auto clah = clah::Clah("git").addSubcommand(
			clah::Clah("remote", "Manage remotes")
				.addSubcommand(
					clah::Clah("add", "Add a remote")
						.addPositional(clah::StringParser::make("name"))
						.addPositional(clah::StringParser::make("url"))
				)
		);

		std::array argv{ "./git", "remote", "add", "origin", "http://git.com" };
		auto       res = clah.parse(argv.size(), argv.data());

		ASSERT_EQUAL("add", res.getMatchedCommand().value()->getName());
		ASSERT_EQUAL(2, res.getPositionalParameterCount());
		ASSERT_EQUAL("origin", res.getPositional<std::string>(0));
		ASSERT_EQUAL("http://git.com", res.getPositional<std::string>(1));

		const auto& path = res.getCommandPath();
		ASSERT_EQUAL(3, path.size());
		ASSERT_EQUAL("git", path[0]->getName());
		ASSERT_EQUAL("remote", path[1]->getName());
		ASSERT_EQUAL("add", path[2]->getName());
	}

	void invalidCommandNameTest() {
		auto clah = clah::Clah("prog").addSubcommand(
			clah::Clah("compile_package", "Compile a package")
				.add(
					clah::ParamBuilder::ofValue(clah::StringParser::make())
						.addShortName('n')
						.addShortDesc("Package name")
						.build()
				)
		);

		std::array argv{ "./prog", "comple_package", "-n", "main" };
		assertThrows<clah::exceptions::InvalidCommandName>(
			[&]() { clah.parse(argv.size(), argv.data()); },
			"Clah did not reject an invalid command name."
		);

		auto check_help = [&](const std::vector<const char*>& args, const char* command) {
			try {
				clah.parse(args.size(), args.data());
			} catch (const clah::exceptions::HelpException& e) {
				const auto& result = e.parsing_result;
				ASSERT_EQUAL(command, result.getMatchedCommand().value()->getName());
				return;
			}
			fail("Clah should stop parsing after the help option.");
		};

		check_help({ "./prog", "--help", "comple_package" }, "prog");
		check_help({ "./prog", "compile_package", "--help", "--unknown" }, "compile_package");
		check_help({ "./prog", "compile_package", "-hx" }, "compile_package");
		ASSERT_EQUAL(0, clah.execute("compile_package --help --unknown"));
	}

	void globalOptionsTest() {
		auto clah
		    = clah::Clah("prog")
		          .add(
					  clah::ParamBuilder::ofFlag().addLongName("verbose").addShortDesc("desc").build()
				  )
		          .addSubcommand(
					  clah::Clah("upload", "Upload a file")
						  .addPositional(clah::StringParser::make("file"))
				  );

		std::array argv{ "./prog", "--verbose", "upload", "data.zip" };
		auto       res = clah.parse(argv.size(), argv.data());

		ASSERT_EQUAL("upload", res.getMatchedCommand().value()->getName());
		ASSERT_EQUAL(true, res.isFlag("verbose"));
		ASSERT_EQUAL("data.zip", res.getPositional<std::string>(0));
	}

	void preHandlerAndHandlerExecutionOrder() {
		std::vector<std::string> call_order;
		auto                     clah = clah::Clah("prog")
		                                    .setPreHandler([&](const clah::ParsingResult&) -> int {
							call_order.emplace_back("pre_handler");
							return 421;
											})
		                                    .addSubcommand(
												clah::Clah("cmd", "A command")
													.setHandler([&](const clah::ParsingResult&) -> int {
									call_order.emplace_back("handler");
									return 123;
													})
											);

		std::array argv{ "./prog", "cmd" };
		int        exit_code = clah.execute(argv.size(), argv.data());

		ASSERT_EQUAL(123, exit_code);
		ASSERT_EQUAL(2, call_order.size());
		ASSERT_EQUAL("pre_handler", call_order[0]);
		ASSERT_EQUAL("handler", call_order[1]);
	}

	void requiredParameterValidation() {
		auto clah = clah::Clah("prog").addSubcommand(
			clah::Clah("login", "Log in")
				.add(
					clah::ParamBuilder::ofValue(clah::StringParser::make())
						.addLongName("user")
						.addShortDesc("desc")
						.required()
						.build()
				)
		);

		// Missing --user param.
		std::array argv_bad{ "./prog", "login" };
		assertThrows<clah::exceptions::MissingRequiredParameter>(
			[&]() { clah.parse(argv_bad.size(), argv_bad.data()); },
			"Clah did not find a missing required parameter."
		);

		std::array argv_ok{ "./prog", "login", "--user", "admin" };
		auto       res = clah.parse(argv_ok.size(), argv_ok.data());

		const auto& path = res.getCommandPath();
		ASSERT_EQUAL(2, path.size());
		ASSERT_EQUAL("prog", path[0]->getName());
		ASSERT_EQUAL("login", path[1]->getName());
		ASSERT_EQUAL("login", res.getMatchedCommand().value()->getName());
		ASSERT_EQUAL("admin", res.getValue<std::string>("user").value());
	}

	void nestedCommandValidationTest() {
		auto clah = clah::Clah("prog").addSubcommand(
			clah::Clah("remote")
				.add(
					clah::ParamBuilder::ofValue(clah::StringParser::make())
						.addLongName("context")
						.addShortDesc("Select a context.")
						.required()
						.build()
				)
				.addCustomVerification(
					[](const clah::ParsingResult& result) -> clah::VerificationResult {
						if (result.getValue<std::string>("context").value() != "demo")
							return std::unexpected("Unknown context.");
						return clah::VerificationPassed{};
					}
				)
				.addSubcommand(
					clah::Clah("add").add(
						clah::ParamBuilder::ofValue(clah::StringParser::make())
							.addLongName("target")
							.addShortDesc("Select a target.")
							.required()
							.build()
					)
				)
		);

		try {
			clah.parseArgs("remote add");
			fail("Clah should report the missing leaf parameter first.");
		} catch (const clah::exceptions::MissingRequiredParameter& e) {
			ASSERT_EQUAL(R"(Missing parameter: "target")", std::string_view(e.what()));
		}

		assertThrows<clah::exceptions::MissingRequiredParameter>(
			[&]() { clah.parseArgs("remote add --target origin"); },
			"Clah should require --context on the intermediate command."
		);
		assertThrows<clah::exceptions::CustomVerificationFailed>(
			[&]() { clah.parseArgs("remote --context invalid add --target origin"); },
			"Clah should run the intermediate command's custom verification."
		);
		clah.parseArgs("remote --context demo add --target origin");
	}

	void coexistingSubcommandsAndPositionals() {
		assertThrows<clah::exceptions::CoexistingPositionalAndSubcommand>(
			[&]() {
				auto clah = clah::Clah("prog").addSubcommand(
					clah::Clah("test", "desc")
						.addPositional(clah::IntParser::make())
						.addSubcommand(clah::Clah("tests", "desc"))
				);
			},
			"Clah did not find a coexisting subcommand and positional argument."
		);

		assertThrows<clah::exceptions::CoexistingPositionalAndSubcommand>(
			[&]() {
				auto clah = clah::Clah("prog").addSubcommand(
					clah::Clah("test", "desc")
						.addSubcommand(clah::Clah("tests", "desc"))
						.addPositional(clah::IntParser::make())
				);
			},
			"Clah did not find a coexisting subcommand and positional argument."
		);
	}

	void duplicateSubcommand() {
		assertThrows<clah::exceptions::DuplicateSubcommand>(
			[&]() {
				auto clah
			        = clah::Clah("prog")
			              .addSubcommand(
							  clah::Clah("test", "desc").addPositional(clah::IntParser::make())
						  )
			              .addSubcommand(
							  clah::Clah("test", "desc").addPositional(clah::IntParser::make())
						  );
			},
			"Clah did not find a coexisting subcommand and positional argument."
		);
	}

	void parameterAliasValidationTest() {
		auto flag = [](char short_name, base::RawView long_name) {
			return clah::ParamBuilder::ofFlag()
			    .addShortName(short_name)
			    .addLongName(long_name)
			    .addShortDesc("")
			    .build();
		};
		auto clah = clah::Clah("prog").add(flag('n', "namespace"));
		assertThrows<clah::exceptions::ClahException>(
			[&]() { clah.add(flag('n', "name")); },
			"Clah should reject a short alias shared by two options on the same command."
		);
		try {
			clah.add(flag('h', "host"));
			fail("Clah should reject reuse of -h.");
		} catch (const clah::exceptions::ClahException& e) {
			ASSERT_TRUE(std::string_view(e.what()).contains("conflicts with '--help'"));
		}
		assertThrows<clah::exceptions::ClahException>(
			[&]() { clah.add(flag('x', "help")); }, "Clah should reject reuse of --help."
		);

		assertThrows<clah::exceptions::ClahException>(
			[&]() {
				clah.addSubcommand(
					clah::Clah("remote").addSubcommand(clah::Clah("add").add(flag('n', "name")))
				);
			},
			"Clah should reject a short alias shared by an ancestor and a descendant."
		);

		assertThrows<clah::exceptions::ClahException>(
			[&]() { clah.addSubcommand(clah::Clah("sub").add(flag('m', "namespace"))); },
			"Clah should reject a long alias shared by an ancestor and a descendant."
		);

		clah.addSubcommand(
			clah::Clah("list")
				.add(flag('a', "app"))
				.addSubcommand(clah::Clah("nested").add(flag('z', "zed")))
		);
		clah.addSubcommand(clah::Clah("show").add(flag('a', "app")));
		assertThrows<clah::exceptions::ClahException>(
			[&]() { clah.add(flag('b', "app")); },
			"Clah should reject a long alias already used by a subcommand."
		);
		assertThrows<clah::exceptions::ClahException>(
			[&]() { clah.add(flag('y', "zed")); },
			"Clah should reject a long alias already used by a grandchild."
		);
	}

	void executeReturnValueTest() {
		auto clah = clah::Clah("prog").addSubcommand(
			clah::Clah("test", "desc").setHandler([](const clah::ParsingResult&) { return 42; })
		);
		std::array argv{ "./prog", "test" };
		int        exit_code = clah.execute(argv.size(), argv.data());
		ASSERT_EQUAL(42, exit_code);
	}

	void executeArgsReturnValueTest() {
		auto clah = clah::Clah("prog").addSubcommand(
			clah::Clah("test", "desc").setHandler([](const clah::ParsingResult&) { return 42; })
		);
		std::string args      = "test";
		int         exit_code = clah.execute(args);
		ASSERT_EQUAL(42, exit_code);
	}

	/** @brief Runs `run` with `std::cerr` redirected and returns what it printed there. */
	template<typename Func>
	static std::string captureCerr(const Func& run) {
		std::stringstream captured;
		auto*             original_cerr = std::cerr.rdbuf(captured.rdbuf());
		try {
			run();
		} catch (...) {
			std::cerr.rdbuf(original_cerr);
			throw;
		}
		std::cerr.rdbuf(original_cerr);
		return captured.str();
	}

	void executeReportsErrorsTest() {
		auto clah = clah::Clah("prog")
		                .addSubcommand(
							clah::Clah("remote", "Manage remotes")
								.addSubcommand(
									clah::Clah("add", "Add a remote")
										.setHandler([](const clah::ParsingResult&) { return 7; })
								)
						)
		                .addSubcommand(clah::Clah("build", "Has no handler"));

		// A command that has subcommands cannot run on its own.
		int         exit_code = 0;
		std::string output    = captureCerr([&]() { exit_code = clah.execute("remote"); });
		ASSERT_EQUAL(1, exit_code);
		ASSERT_TRUE(output.contains(
			R"(Command "remote" cannot be executed on its own. Please specify a subcommand.)"
		));
		ASSERT_TRUE(output.contains(R"(Use "--help" for available options.)"));

		// The same holds for the root command.
		std::array argv_root{ "./prog" };
		output
		    = captureCerr([&]() { exit_code = clah.execute(argv_root.size(), argv_root.data()); });
		ASSERT_EQUAL(1, exit_code);
		ASSERT_TRUE(output.contains(R"(Command "prog" cannot be executed on its own.)"));

		// A leaf command without a handler is reported, with the program name in the hint.
		std::array argv_build{ "./prog", "build" };
		output = captureCerr([&]() {
			exit_code = clah.execute(argv_build.size(), argv_build.data());
		});
		ASSERT_EQUAL(1, exit_code);
		ASSERT_TRUE(output.contains(R"(No handler specified for the executed command: "build".)"));
		ASSERT_TRUE(output.contains(R"(Use "./prog --help" for available options.)"));

		// A parsing error is reported the same way instead of escaping execute().
		output = captureCerr([&]() { exit_code = clah.execute("remote ad"); });
		ASSERT_EQUAL(1, exit_code);
		ASSERT_TRUE(output.contains("[Clah error]: "));

		ASSERT_EQUAL(7, clah.execute("remote add"));
	}

	void executeSuccessExitTest() {
		bool handler_ran = false;
		auto clah        = clah::Clah("prog").addSubcommand(
			clah::Clah("version", "desc").setHandler([&](const clah::ParsingResult& result) -> int {
				handler_ran = true;
				throw clah::exceptions::SuccessExitException(result);
			})
		);

		std::string output = captureCerr([&]() { ASSERT_EQUAL(0, clah.execute("version")); });
		ASSERT_TRUE(handler_ran);
		ASSERT_EQUAL("", output);
	}

	void missingPositionalTest() {
		auto clah = clah::Clah("prog")
		                .addPositional(clah::IntParser::make())
		                .addPositional(clah::StringParser::make("name"));

		try {
			clah.parseArgs("1");
			fail("Clah did not find a missing positional parameter.");
		} catch (const clah::exceptions::PositionalParameterExpected& e) {
			ASSERT_EQUAL(
				"Expected positional parameter at position: 1, of type: <name>",
				std::string_view(e.what())
			);
		}

		assertThrows<clah::exceptions::PositionalParameterExpected>(
			[&]() { clah.parseArgs(""); }, "Clah did not find two missing positional parameters."
		);

		auto res = clah.parseArgs("1 duck");
		ASSERT_EQUAL(1, res.getPositional<i64>(0));
		ASSERT_EQUAL("duck", res.getPositional<std::string>(1));
	}

	void unnamedSubcommandTest() {
		try {
			auto clah = clah::Clah("prog").addSubcommand(clah::Clah(""));
			fail("Clah accepted a subcommand without a name.");
		} catch (const clah::exceptions::UnnamedSubcommand& e) {
			ASSERT_EQUAL(
				R"(Tried to add a subcommand with no name to command:"prog".)",
				std::string_view(e.what())
			);
		}
	}

	void conditionalParameterTest() {
		auto clah
		    = clah::Clah("prog")
		          .add(clah::ParamBuilder::ofFlag().addShortName('a').addShortDesc("desc").build())
		          .add(
					  clah::ParamBuilder::ofFlag()
						  .addShortName('b')
						  .addShortDesc("desc")
						  .conditional(
							  [](const clah::ParsingResult& res) { return res.isFlag('a'); },
							  "Flag -b requires flag -a"
						  )
						  .build()
				  );
		std::array argv1{ "./prog", "-b" };
		assertThrows<clah::exceptions::MissingConditionalParameter>(
			[&]() { clah.parse(argv1.size(), argv1.data()); },
			"Clah did not find a missing conditional parameter."
		);

		std::array argv2{ "./prog", "-a", "-b" };

		auto        res  = clah.parse(argv2.size(), argv2.data());
		const auto& path = res.getCommandPath();
		ASSERT_EQUAL(1, path.size());
		ASSERT_EQUAL("prog", path[0]->getName());
		ASSERT_EQUAL("prog", res.getMatchedCommand().value()->getName());
		ASSERT_EQUAL(true, res.isFlag('a'));
		ASSERT_EQUAL(true, res.isFlag('b'));
	}

	void mixedGlobalAndLocalParameters() {
		auto clah = clah::Clah("prog")
		                .add(
							clah::ParamBuilder::ofValue(clah::StringParser::make())
								.addLongName("global")
								.addShortDesc("desc")
								.build()
						)
		                .addSubcommand(
							clah::Clah("cmd", "desc")
								.add(
									clah::ParamBuilder::ofValue(clah::StringParser::make())
										.addLongName("local")
										.addShortDesc("desc")
										.build()
								)
						);

		std::array argv{ "./prog", "--global", "g_val", "cmd", "--local", "l_val" };
		auto       res = clah.parse(argv.size(), argv.data());

		ASSERT_EQUAL("g_val", res.getValue<std::string>("global").value());
		ASSERT_EQUAL("l_val", res.getValue<std::string>("local").value());

		// Wrong order `--global` is not visible for the cmd subcommand.
		std::array argv2{ "./prog", "cmd", "--global", "g_val", "--local", "l_val" };
		assertThrows<clah::exceptions::InvalidParameterName>(
			[&]() { clah.parse(argv2.size(), argv2.data()); },
			"Clah did not find an invalid parameter name."
		);
	}

	void argumentParsingTest() {
		auto clah1 = clah::Clah()
		                 .add(
							 clah::ParamBuilder::ofFlag()
								 .addShortName('v')
								 .addLongName("verbose")
								 .addShortDesc("desc")
								 .build()
						 )
		                 .add(
							 clah::ParamBuilder::ofValue(clah::StringParser::make())
								 .addLongName("config")
								 .addShortDesc("desc")
								 .required()
								 .build()
						 );

		std::string args1 = "-v --config ~/.config/nvim/init.lua";
		auto        res1  = clah1.parseArgs(args1);

		ASSERT_EQUAL("", res1.getFilePath());
		ASSERT_EQUAL(args1, res1.getArgs());
		ASSERT_EQUAL(true, res1.isFlag('v'));
		ASSERT_EQUAL(true, res1.isFlag("verbose"));
		ASSERT_EQUAL("~/.config/nvim/init.lua", *res1.getValue<std::string>("config"));
		ASSERT_EQUAL(0, res1.getExtraParameterCount());

		auto clah2
		    = clah::Clah()
		          .add(clah::ParamBuilder::ofFlag().addLongName("version").addShortDesc("").build())
		          .addSubcommand(
					  clah::Clah("remote", "Manage remotes")
						  .add(
							  clah::ParamBuilder::ofFlag().addShortName('v').addShortDesc("").build()
						  )
						  .addPositional(clah::StringParser::make("name"))
				  );

		std::string args2 = "remote -v my-origin";
		auto        res2  = clah2.parseArgs(args2);
		ASSERT_EQUAL("remote", res2.getMatchedCommand().value()->getName());
		ASSERT_EQUAL(true, res2.isFlag('v'));
		ASSERT_EQUAL(false, res2.isFlag("version"));
		ASSERT_EQUAL("my-origin", res2.getPositional<std::string>(0));
	}

	void categoryParserTest() {
		auto clah = clah::Clah("prog").add(
			clah::ParamBuilder::ofValue(
				clah::CategoryParser::make(std::vector<std::string>{ "low", "medium", "high" })
			)
				.addLongName("priority")
				.addShortDesc("Priority level")
				.required()
				.build()
		);

		std::array argv_ok{ "./prog", "--priority", "medium" };
		auto       res_ok = clah.parse(argv_ok.size(), argv_ok.data());
		ASSERT_EQUAL("medium", *res_ok.getValue<std::string>("priority"));

		std::array argv_bad{ "./prog", "--priority", "urgent" };
		assertThrows<clah::exceptions::ValueParsingException>(
			[&]() { clah.parse(argv_bad.size(), argv_bad.data()); },
			"Clah did not reject an invalid category value."
		);
	}

	void categoryListParserTest() {
		auto clah = clah::Clah("prog").addPositional(
			clah::CategoryListParser::make(
				clah::CategoryParser::make(std::vector<std::string>{ "cpu", "memory", "disk" })
			)
		);

		std::array argv_ok{ "./prog", "cpu, memory,disk" };
		auto       res_ok = clah.parse(argv_ok.size(), argv_ok.data());

		auto values = res_ok.getPositional<std::vector<std::string>>(0);
		ASSERT_EQUAL(3, values.size());
		ASSERT_EQUAL("cpu", values[0]);
		ASSERT_EQUAL("memory", values[1]);
		ASSERT_EQUAL("disk", values[2]);

		std::array argv_bad{ "./prog", "cpu,gpu" };
		assertThrows<clah::exceptions::ValueParsingException>(
			[&]() { clah.parse(argv_bad.size(), argv_bad.data()); },
			"Clah did not reject an invalid category in category-list parser."
		);
	}

	clah::Clah makeAttachedValueClah() {
		return clah::Clah("prog")
		    .add(clah::ParamBuilder::ofFlag().addShortName('v').addShortDesc("Verbose").build())
		    .add(
				clah::ParamBuilder::ofValue(clah::IntParser::make())
					.addShortName('O')
					.addShortDesc("Optimization level")
					.build()
			)
		    .add(
				clah::ParamBuilder::ofValue(clah::StringParser::make())
					.addShortName('o')
					.addShortDesc("Output")
					.build()
			);
	}

	void shortParameterAttachedValueTest() {
		auto clah = makeAttachedValueClah();

		auto parses_optimization_level
		    = [&](const std::vector<const char*>& argv, i64 expected, bool verbose) {
				  auto res = clah.parse(argv.size(), argv.data());
				  ASSERT_EQUAL(expected, res.getValue<i64>('O').value());
				  ASSERT_EQUAL(verbose, res.isFlag('v'));
				  ASSERT_EQUAL(0, res.getExtraParameterCount());
			  };
		// The value glued to the name, like `gcc -O3`.
		parses_optimization_level({ "./prog", "-O3" }, 3, false);
		parses_optimization_level({ "./prog", "-O3", "-v" }, 3, true);
		parses_optimization_level({ "./prog", "-O-1" }, -1, false);
		// The value in the next word or after `=` keeps working.
		parses_optimization_level({ "./prog", "-O", "3" }, 3, false);
		parses_optimization_level({ "./prog", "-O=3" }, 3, false);
		// Flags before the value parameter in the same group.
		parses_optimization_level({ "./prog", "-vO2" }, 2, true);
		parses_optimization_level({ "./prog", "-vO", "2" }, 2, true);

		// The value parameter ends the group, the rest of the word is its value.
		std::array argv{ "./prog", "-ov.txt", "-O1" };
		auto       res = clah.parse(argv.size(), argv.data());
		ASSERT_EQUAL("v.txt", *res.getValue<std::string>('o'));
		ASSERT_EQUAL(1, res.getValue<i64>('O').value());
		ASSERT_EQUAL(false, res.isFlag('v'));
	}

	void shortParameterAttachedValueErrorsTest() {
		auto clah = makeAttachedValueClah();

		auto throws = [&]<typename E>(std::vector<const char*> argv, const std::string& msg) {
			assertThrows<E>([&]() { clah.parse(argv.size(), argv.data()); }, msg);
		};
		throws.operator()<clah::exceptions::ValueParsingException>(
			{ "./prog", "-O3v" }, "The whole rest of the word should be the value of -O."
		);
		throws.operator()<clah::exceptions::ParameterRequiresValue>(
			{ "./prog", "-vO" }, "-O at the end of the arguments has no value."
		);
		throws.operator()<clah::exceptions::DuplicatedParameter>(
			{ "./prog", "-O3", "-O2" }, "-O was passed twice."
		);
		throws.operator()<clah::exceptions::InvalidParameterName>(
			{ "./prog", "-vx" }, "There is no parameter named x."
		);
		throws.operator()<clah::exceptions::ExpectedParameterIdentifier>(
			{ "./prog", "-v=1" }, "A flag does not take a value."
		);
	}
};

TESTER_COMMON_MAIN("/src/common/clah/tests/");
