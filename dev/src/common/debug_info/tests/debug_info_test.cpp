// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <debug_info/debug_info.hpp>
#include <debug_info/debug_info_builder.hpp>
#include <debug_info/debug_info_io.hpp>

#include <ser/base/all.hpp>
#include <ser/ser.hpp>
#include <ser/std/all.hpp>
#include <tester/tester.hpp>

#include <cstddef>
#include <format>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace debug_info;

/**
 * @brief The schema hash of the .di format, pinned on purpose.
 * @details It is `ser::schemaHash` of DebugInfo with DI_STREAM's options, and it changes whenever
 * the shape of DebugInfo - and so the .di format the VM debugger reads - does. Bumping it must be
 * a deliberate step: every .di written before the change becomes a SchemaMismatch. The new value
 * is the one the failing assertion below prints.
 */
constexpr u64 DI_SCHEMA_HASH = 0xA3'DC'70'B2'7F'1D'30'C7;

/** @brief The size of the envelope in front of every .di payload. */
constexpr usize HEADER_SIZE = ::ser::StreamHeader::SERIALIZED_SIZE;

class DebugInfoTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS DebugInfoTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(builderTest);
		TESTER_ADD_TEST(serializationRoundTripTest);
		TESTER_ADD_TEST(invalidStreamTest);
		TESTER_ADD_TEST(formatEnvelopeTest);
		TESTER_ADD_TEST(resolvePositionsTest);
		TESTER_ADD_TEST(debugPrintTest);
		TESTER_ADD_TEST(mergeGlobalsTest);
	}

private:
	/** Builds a small but complete DebugInfo for reuse across tests
	 * (note that it uses both kinds of SourcePosition, which is incorrect outside of testing).
	 */
	static debug_info::DebugInfo makeTestDebugInfo() {
		auto line_position = FilePosition{
			.file_path    = "test.duck",
			.start_line   = 1,
			.start_column = 0,
			.end_line     = 10,
			.end_column   = 1,
		};

		auto pst_position = PstHashPostion{ .postion_scope_begin = base::Bit256{ 0, 1, 2, 4 },
			                                .postion_scope_end   = base::Optional<base::Bit256>{
                                                base::Bit256{ 4, 3, 2, 1 } } };


		SourcePosition func_pos;
		func_pos.line_col_position = line_position;

		line_position.start_line = line_position.end_line = 2;
		SourcePosition instr0_pos;
		instr0_pos.line_col_position = line_position;

		SourcePosition instr4_pos;
		line_position.start_line = line_position.end_line = 3;
		instr4_pos.line_col_position                      = line_position;

		SourcePosition var0_pos;
		line_position.start_line = line_position.end_line = 4;
		var0_pos.line_col_position                        = pst_position;

		DebugInfoBuilder debug_info_builder(Target::DBC, SourcePositionsType::LineColumn);
		debug_info_builder.setModulePath("test.dbc");

		return debug_info_builder.addType("_TMyType", "MyType")
		    .addType("_TOther", TypeMetadata{ .name = "Other" })
		    .addGlobal("_Gcounter", "counter", func_pos)
		    .addGlobal("_Gno_pos", "no_pos", std::nullopt)
		    .beginFunction("_Zfoo", "foo", func_pos)
		    .addParameter(0, "param_a", instr0_pos)
		    .addParameter(1, "param_b", std::nullopt)
		    .addInstruction(0, instr0_pos)
		    .addInstruction(4, instr4_pos)
		    .addVariableInit(0, "local_x", var0_pos)
		    .addVariableInit(8, "local_y", std::nullopt)
		    .end()
		    .build();
	}

	void builderTest() {
		using namespace debug_info;

		auto info = makeTestDebugInfo();

		assertTrue(info.target == Target::DBC, "Target should be DBC");
		assertTrue(info.module_path == "test.dbc", "Module path incorrect");
		assertTrue(
			info.source_positions_type == SourcePositionsType::LineColumn,
			"Source positions type incorrect"
		);


		assertTrue(info.types.size() == 2, "Expected 2 types");
		assertTrue(info.functions.size() == 1, "Expected 1 function");
		assertTrue(info.globals.size() == 2, "Expected 2 globals");

		const auto& counter = info.globals.at("_Gcounter");
		assertTrue(counter.name == "counter", "Global name incorrect");
		ASSERT_HAS_VALUE(counter.position, "Global position should be present");
		assertTrue(
			std::get<FilePosition>(counter.position->line_col_position).start_line == 1,
			"Global: start_line incorrect"
		);
		ASSERT_NO_VALUE(
			info.globals.at("_Gno_pos").position, "Global without position should have none"
		);

		const auto& func = info.functions.at("_Zfoo");
		ASSERT_HAS_VALUE(func.function_name, "Function name should be present");
		assertTrue(*func.function_name == "foo", "Function name incorrect");
		assertTrue(func.parameter_indexes_to_metadata.size() == 2, "Expected 2 parameters");
		assertTrue(func.instr_offsets_to_metadata.size() == 2, "Expected 2 instructions");
		assertTrue(
			func.instr_offsets_to_variable_init.size() == 2, "Expected 2 variable initializations"
		);

		// Instructions are stored in insertion order from the builder
		bool found0 = false, found4 = false;
		for (const auto& [offset, meta]: func.instr_offsets_to_metadata) {
			if (offset == 0) {
				found0         = true;
				const auto& fp = std::get<FilePosition>(meta.position.line_col_position);
				assertTrue(fp.start_line == 2, "Instr 0: start_line incorrect");
			} else if (offset == 4) {
				found4         = true;
				const auto& fp = std::get<FilePosition>(meta.position.line_col_position);
				assertTrue(fp.start_line == 3, "Instr 4: start_line incorrect");
			}
		}
		assertTrue(found0, "Instruction at offset 0 not found");
		assertTrue(found4, "Instruction at offset 4 not found");

		const auto& [var_offset, var_meta] = func.instr_offsets_to_variable_init.front();
		assertTrue(var_offset == 0, "Variable init offset incorrect");
		assertTrue(var_meta.name == "local_x", "Variable name incorrect");
		ASSERT_HAS_VALUE(var_meta.position, "Variable position should be present");

		const auto& [var_offset2, var_meta2] = func.instr_offsets_to_variable_init.at(1);
		assertTrue(var_offset2 == 8, "Second variable init offset incorrect");
		assertTrue(var_meta2.name == "local_y", "Second variable name incorrect");
		ASSERT_NO_VALUE(var_meta2.position, "Second variable position should be absent");
	}

	void serializationRoundTripTest() {
		auto info = makeTestDebugInfo();

		// Serialize
		std::ostringstream oss;
		debug_info::saveToStream(info, oss);
		const std::string first_bytes = oss.str();

		assertTrue(!first_bytes.empty(), "Serialized debug info should not be empty");

		// Deserialize
		std::istringstream iss(first_bytes);
		auto               result = debug_info::loadFromStream(iss);
		ASSERT_HAS_VALUE(result, "Deserialization of a valid stream should succeed");

		// Serialize again and compare - the same object has to produce the same bytes
		std::ostringstream oss2;
		debug_info::saveToStream(*result, oss2);
		const std::string second_bytes = oss2.str();

		assertTrue(first_bytes == second_bytes, "Round-trip bytes should be identical");

		// Spot-check deserialized values
		assertTrue(result->target == debug_info::Target::DBC, "Round-trip: target incorrect");
		assertTrue(result->module_path == "test.dbc", "Round-trip: module_path incorrect");
		assertTrue(result->types.size() == 2, "Round-trip: wrong number of types");
		assertTrue(result->functions.size() == 1, "Round-trip: wrong number of functions");
		assertTrue(result->globals.size() == 2, "Round-trip: wrong number of globals");
		assertTrue(
			result->globals.at("_Gcounter").name == "counter", "Round-trip: global name incorrect"
		);
		ASSERT_HAS_VALUE(
			result->globals.at("_Gcounter").position, "Round-trip: global position missing"
		);
		ASSERT_NO_VALUE(
			result->globals.at("_Gno_pos").position, "Round-trip: global position should be absent"
		);
		assertTrue(
			result->functions.at("_Zfoo").parameter_indexes_to_metadata.size() == 2,
			"Round-trip: wrong number of parameters"
		);
		assertTrue(
			result->functions.at("_Zfoo").instr_offsets_to_metadata.size() == 2,
			"Round-trip: wrong number of instructions"
		);
		assertTrue(
			result->functions.at("_Zfoo").instr_offsets_to_variable_init.size() == 2,
			"Round-trip: wrong number of variable initializations"
		);
		const auto& round_trip_vars = result->functions.at("_Zfoo").instr_offsets_to_variable_init;
		ASSERT_HAS_VALUE(
			round_trip_vars.at(0).second.position,
			"Round-trip: first variable position should be present"
		);
		ASSERT_NO_VALUE(
			round_trip_vars.at(1).second.position,
			"Round-trip: second variable position should be absent"
		);
		const auto& round_trip_params = result->functions.at("_Zfoo").parameter_indexes_to_metadata;
		ASSERT_HAS_VALUE(
			round_trip_params.at(0).second.position,
			"Round-trip: first parameter position should be present"
		);
		ASSERT_NO_VALUE(
			round_trip_params.at(1).second.position,
			"Round-trip: second parameter position should be absent"
		);
	}

	/** @brief What loadFromStream does with something that is not debug info. */
	void invalidStreamTest() {
		// Not a stream this module wrote at all
		{
			std::istringstream iss("not debug info at all, just text");
			auto               result = debug_info::loadFromStream(iss);
			ASSERT_NO_VALUE(result, "Garbage bytes should fail to load");
		}

		// Empty input
		{
			std::istringstream iss("");
			auto               result = debug_info::loadFromStream(iss);
			ASSERT_NO_VALUE(result, "Empty input should fail to load");
		}

		// A valid stream cut short
		{
			std::ostringstream oss;
			debug_info::saveToStream(makeTestDebugInfo(), oss);
			const std::string whole = oss.str();

			std::istringstream iss(whole.substr(0, whole.size() / 2));
			auto               result = debug_info::loadFromStream(iss);
			ASSERT_NO_VALUE(result, "A truncated stream should fail to load");
		}


		{
			std::vector<std::byte> raw;
			const auto             wrote = ::ser::write(raw, makeTestDebugInfo());
			ASSERT_HAS_VALUE(wrote, "The bare payload should still be writable");

			std::istringstream iss(std::string(reinterpret_cast<const char*>(raw.data()), raw.size())
			);
			auto result = debug_info::loadFromStream(iss);
			ASSERT_NO_VALUE(result, "A payload with no envelope should fail to load");
		}

		{
			std::ostringstream oss;
			debug_info::saveToStream(makeTestDebugInfo(), oss);
			std::string whole = oss.str();

			// schema_hash sits right after the eight magic bytes - see stream/header.hpp.
			whole[8] = static_cast<char>(whole[8] ^ 0x01);

			std::istringstream iss(whole);
			auto               result = debug_info::loadFromStream(iss);
			ASSERT_NO_VALUE(result, "A foreign schema_hash should fail to load");
		}

		// Entry order is the object's own, not a canonical one: what a stream holds is what
		// the builder produced, so a reordered vector is a different object and not a
		// damaged file. The round-trip above is what pins that it comes back unchanged.
	}

	/**
	 * @brief The on-disk shape of a .di file, pinned.
	 *
	 * The VM debugger reads this format from a separately launched binary, so nothing at
	 * build time makes the writer and the reader agree - a golden file used to, and a
	 * checked-in binary for a format that moves with every field would only get regenerated
	 * to green. The envelope is the durable version of that guarantee, and this is what
	 * fails when the format changes: update the constant deliberately, and know that every
	 * .di file written by an older compiler is now SchemaMismatch rather than data.
	 */
	void formatEnvelopeTest() {
		std::ostringstream oss;
		debug_info::saveToStream(makeTestDebugInfo(), oss);
		const std::string whole = oss.str();

		assertTrue(whole.size() > HEADER_SIZE, "A .di file carries a 32-byte header");
		assertEqual(std::string("SER\0DINF", 8), whole.substr(0, 8), "magic + the .di user magic");

		const auto header = ::ser::peekHeader(
			std::span<const std::byte>{ reinterpret_cast<const std::byte*>(whole.data()),
		                                whole.size() },
			debug_info::DI_STREAM.user_magic
		);
		ASSERT_HAS_VALUE(header, "The header must read back");
		assertEqual(
			DI_SCHEMA_HASH,
			header->schema_hash,
			std::format(
				"The .di schema hash changed - so did the format the VM debugger reads. New value: "
				"0x{:016X}",
				header->schema_hash
			)
		);
		assertEqual(
			u64{ whole.size() - HEADER_SIZE }, header->payload_size, "payload_size pins the length"
		);
	}

	void resolvePositionsTest() {
		// Build two functions whose positions are PstHashPostion.
		// Also add one variable init to verify nested metadata gets resolved too.

		auto make_hash_pos = [&](u64 a, u64 b) -> SourcePosition {
			return SourcePosition{ .line_col_position = PstHashPostion{
									   .postion_scope_begin = base::Bit256{ a, b, 0, 0 },
									   .postion_scope_end   = std::nullopt,
								   } };
		};

		DebugInfo info = DebugInfoBuilder(Target::DBC, SourcePositionsType::PstHash)
		                     .addGlobal("_Gglobal", "global", make_hash_pos(5, 50))
		                     .beginFunction("_Zfoo", "foo", make_hash_pos(1, 10))
		                     .addParameter(0, "arg_foo", make_hash_pos(10, 100))
		                     .addVariableInit(7, "local_foo", make_hash_pos(11, 110))
		                     .end()
		                     .beginFunction("_Zbar", "bar", make_hash_pos(2, 20))
		                     .end()
		                     .build();

		assertTrue(
			info.source_positions_type == SourcePositionsType::PstHash,
			"Before resolve: type should be PstHash"
		);

		// Resolver: encodes (a, b) from the hash into a deterministic FilePosition.
		info.resolvePositions([](const PstHashPostion& p) -> FilePosition {
			return FilePosition{
				.file_path    = "resolved.duck",
				.start_line   = p.postion_scope_begin.data.at(0),
				.start_column = p.postion_scope_begin.data.at(1),
				.end_line     = p.postion_scope_begin.data.at(0),
				.end_column   = p.postion_scope_begin.data.at(1),
			};
		});

		assertTrue(
			info.source_positions_type == SourcePositionsType::LineColumn,
			"After resolve: type should be LineColumn"
		);

		const auto check_func = [&](const std::string& mangled, u64 expected_line) {
			const auto& func = info.functions.at(mangled);
			const auto& fp   = std::get<FilePosition>(func.position->line_col_position);
			assertTrue(fp.file_path == "resolved.duck", mangled + ": file_path incorrect");
			assertTrue(fp.start_line == expected_line, mangled + ": start_line incorrect");
		};

		check_func("_Zfoo", 1);
		check_func("_Zbar", 2);

		const auto& foo_var
			= info.functions.at("_Zfoo").instr_offsets_to_variable_init.at(0).second;
		ASSERT_HAS_VALUE(foo_var.position, "Variable position should be present after resolve");
		const auto& var_fp = std::get<FilePosition>(foo_var.position->line_col_position);
		assertTrue(foo_var.name == "local_foo", "Variable name should be preserved");
		assertTrue(var_fp.file_path == "resolved.duck", "Variable init: file_path incorrect");
		assertTrue(var_fp.start_line == 11, "Variable init: start_line incorrect");
		assertTrue(var_fp.start_column == 110, "Variable init: start_column incorrect");

		const auto& foo_param = info.functions.at("_Zfoo").parameter_indexes_to_metadata.at(0);
		assertTrue(foo_param.first == 0, "Parameter index should be preserved");
		assertTrue(foo_param.second.name == "arg_foo", "Parameter name should be preserved");
		ASSERT_HAS_VALUE(foo_param.second.position, "Parameter position should be present");
		const auto& param_fp = std::get<FilePosition>(foo_param.second.position->line_col_position);
		assertTrue(param_fp.file_path == "resolved.duck", "Parameter: file_path incorrect");
		assertTrue(param_fp.start_line == 10, "Parameter: start_line incorrect");
		assertTrue(param_fp.start_column == 100, "Parameter: start_column incorrect");

		const auto& global = info.globals.at("_Gglobal");
		ASSERT_HAS_VALUE(global.position, "Global position should be present after resolve");
		const auto& global_fp = std::get<FilePosition>(global.position->line_col_position);
		assertTrue(global_fp.file_path == "resolved.duck", "Global: file_path incorrect");
		assertTrue(global_fp.start_line == 5, "Global: start_line incorrect");
		assertTrue(global_fp.start_column == 50, "Global: start_column incorrect");
	}

	void mergeGlobalsTest() {
		DebugInfo info = DebugInfoBuilder(Target::DBC, SourcePositionsType::LineColumn)
		                     .addGlobal("_Ga", "a", std::nullopt)
		                     .build();
		info.mergeFrom(DebugInfoBuilder(Target::DBC, SourcePositionsType::LineColumn)
		                   .addGlobal("_Gb", "b", std::nullopt)
		                   .build());

		assertTrue(info.globals.size() == 2, "Merged debug info should have both globals");
		assertTrue(info.globals.at("_Ga").name == "a", "Merge: first global name incorrect");
		assertTrue(info.globals.at("_Gb").name == "b", "Merge: second global name incorrect");
	}

	/** @brief What a developer reading a DebugInfo dump gets to see. */
	void debugPrintTest() {
		const auto contains = [](const std::string& haystack, std::string_view needle) {
			return haystack.find(needle) != std::string::npos;
		};

		const auto dump = makeTestDebugInfo().toString();

		std::ostringstream oss;
		makeTestDebugInfo().debugPrint(oss);
		assertTrue(oss.str() == dump, "toString and debugPrint should produce the same text");

		assertTrue(contains(dump, "target: DBC"), "Dump should name the target");
		assertTrue(contains(dump, "module_path: test.dbc"), "Dump should name the module path");
		assertTrue(
			contains(dump, "source_positions_type: LineColumn"),
			"Dump should name the source positions type"
		);

		assertTrue(contains(dump, "function _Zfoo {"), "Dump should open the function block");
		assertTrue(contains(dump, "name: foo"), "Dump should show the demangled function name");
		assertTrue(
			contains(dump, "position: test.duck:1:0 - 10:1"),
			"Dump should show a FilePosition as file:line:column"
		);

		assertTrue(contains(dump, "parameters: 2"), "Dump should count the parameters");
		assertTrue(
			contains(dump, "[0] param_a -> test.duck:2:0 - 2:1"),
			"Dump should show a parameter by index"
		);
		assertTrue(
			contains(dump, "[1] param_b -> <unknown>"), "Dump should mark a missing position"
		);

		assertTrue(contains(dump, "instructions: 2"), "Dump should count the instructions");
		assertTrue(
			contains(dump, "@0 -> test.duck:2:0 - 2:1"), "Dump should show an instruction by offset"
		);

		assertTrue(contains(dump, "variable inits: 2"), "Dump should count the variable inits");
		assertTrue(contains(dump, "@0 local_x -> pst["), "Dump should show a PST-hash position");
		assertTrue(contains(dump, "@8 local_y -> <unknown>"), "Dump should show every variable");

		assertTrue(contains(dump, "types: 2"), "Dump should count the types");
		assertTrue(contains(dump, "_TMyType -> MyType"), "Dump should map a type to its name");

		assertTrue(contains(dump, "globals: 2"), "Dump should count the globals");
		assertTrue(
			contains(dump, "_Gcounter counter -> test.duck:1:0 - 10:1"),
			"Dump should show a global with its name and position"
		);
		assertTrue(
			contains(dump, "_Gno_pos no_pos -> <unknown>"),
			"Dump should mark a global without position"
		);

		// An empty DebugInfo says so instead of printing bare zeroes.
		const auto empty_dump = DebugInfoBuilder(Target::DBC, SourcePositionsType::PstHash)
		                            .beginFunction("_Zempty", std::nullopt, std::nullopt)
		                            .end()
		                            .build()
		                            .toString();
		assertTrue(contains(empty_dump, "module_path: <none>"), "Empty module path should show");
		assertTrue(contains(empty_dump, "name: <unnamed>"), "Missing function name should show");
		assertTrue(contains(empty_dump, "position: <unknown>"), "Missing position should show");
		assertTrue(contains(empty_dump, "parameters: none"), "Empty parameters should show as none");
		assertTrue(contains(empty_dump, "types: none"), "Empty types should show as none");
		assertTrue(contains(empty_dump, "globals: none"), "Empty globals should show as none");
	}
};

TESTER_COMMON_MAIN("/src/common/debug_info/tests/");
