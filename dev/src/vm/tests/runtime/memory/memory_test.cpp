// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <vm_tester_utils.hpp>

#include <tester/tester.hpp>

#include <vm/core/safe/exceptions.hpp>
#include <vm/core/safe/memory/local_slot_block.hpp>
#include <vm/core/safe/safe_vmprocess.hpp>

#include <array>
#include <cstring>

/**
 * @brief What belongs here: memory management that must WORK while a program runs. That covers
 * destructors running exactly once and the blocks owned by variants being released.
 *
 * Memory errors the VM must detect (leaks, double frees, invalid frees, use after free) go to
 * `runtime/errors/`.
 */
class VmMemoryTest: public VmRuntimeTestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS VmMemoryTest

public:
	VM_RUNTIME_TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(noDoubleDestructorCalls);
		TESTER_ADD_TEST(variantDestructor);
		TESTER_ADD_TEST(vmValueSlots);
		TESTER_ADD_TEST(importDataFromChecksSource);
	}

private:
	/// Copying a VMValue into or out of a variable gives the variable a block only when its type
	/// needs one.
	void vmValueSlots() {
		vm::SafeVMProcess process(vm::PID::fromU64(0), false, false);
		ASSERT_HAS_VALUE(process.doRequest(
			vm::api::request::LoadFiles{ { fs::File(path("variant_destructor.dbc")) } }
		));
		const auto& types = process.getLoadedProgram()->getTypes();

		std::array<byte, 64> number_bytes{};
		vm::LocalSlot        number_slot{ .type  = types.at(base::StrID("i64")).get(),
		                                  .data  = number_bytes.data(),
		                                  .block = nullptr };
		const i64            seven = 7;
		std::memcpy(number_bytes.data(), &seven, sizeof(seven));

		auto number = process.createOwnedVMValue(number_slot);
		ASSERT_EQUAL(number->readBytes<i64>(), 7);
		number->writeBytes<i64>(42);
		number->exportToSlot(number_slot);
		i64 exported = 0;
		std::memcpy(&exported, number_bytes.data(), sizeof(exported));
		ASSERT_EQUAL(exported, 42);
		ASSERT_TRUE(number_slot.block == nullptr);

		// A variant keeps its set alternative in a child view block of its block, which the
		// variable it is copied into needs too.
		auto&       memory       = process.getMemory();
		const auto  variant_type = types.at(base::StrID("IntOrPtr"));
		const usize tag_size     = variant_type->getTypeTagSizeBytes().value().asInt();

		std::array<byte, 64> source_bytes{};
		vm::LocalSlot        source_slot{ .type  = variant_type.get(),
		                                  .data  = source_bytes.data(),
		                                  .block = nullptr };
		memory.setNestedViewBlock(
			vm::createLocalSlotBlock(source_slot, memory), tag_size, types.at(base::StrID("i64"))
		);
		source_bytes.at(0) = byte{ 1 };  // The `i64` alternative, as tags start at 1.
		const i64 payload  = 42;
		std::memcpy(source_bytes.data() + tag_size, &payload, sizeof(payload));
		auto variant = process.createOwnedVMValue(source_slot);

		std::array<byte, 64> variant_bytes{};
		vm::LocalSlot        variant_slot{ .type  = variant_type.get(),
		                                   .data  = variant_bytes.data(),
		                                   .block = nullptr };
		variant->exportToSlot(variant_slot);
		ASSERT_TRUE(variant_slot.block != nullptr);

		auto                read_back       = process.createOwnedVMValue(variant_slot);
		const vm::IVMValue& read_back_value = *read_back;
		const auto          decoded
		    = read_back_value.readData<vm::interpreted_data_variant::Variant>().value();
		ASSERT_EQUAL(decoded.alternative_index, 0);
		ASSERT_EQUAL(
			decoded.referenced->readData<vm::interpreted_data_variant::Primitive>().value().value, 42
		);

		for (auto* value: { &number, &variant, &read_back })
			ASSERT_HAS_VALUE(process.doRequest(vm::api::request::FreeVMValue{ value->refMut() }));
		vm::releaseLocalSlot(source_slot, memory);
		vm::releaseLocalSlot(variant_slot, memory);
		ASSERT_TRUE(process.getMemory().validateMemoryState());
	}

	/// `importDataFrom` copies from a live value of the same process and type, itself included.
	void importDataFromChecksSource() {
		vm::SafeVMProcess process(vm::PID::fromU64(0), false, false);
		vm::SafeVMProcess other_process(vm::PID::fromU64(1), false, false);
		for (auto* loaded: { &process, &other_process }) {
			ASSERT_HAS_VALUE(loaded->doRequest(
				vm::api::request::LoadFiles{ { fs::File(path("variant_destructor.dbc")) } }
			));
		}
		auto&       memory       = process.getMemory();
		const auto& types        = process.getLoadedProgram()->getTypes();
		const auto  i64_type     = types.at(base::StrID("i64"));
		const auto  variant_type = types.at(base::StrID("IntOrPtr"));
		const usize tag_size     = variant_type->getTypeTagSizeBytes().value().asInt();

		std::array<byte, 64> source_bytes{};
		vm::LocalSlot        source_slot{ .type  = variant_type.get(),
		                                  .data  = source_bytes.data(),
		                                  .block = nullptr };
		memory.setNestedViewBlock(vm::createLocalSlotBlock(source_slot, memory), tag_size, i64_type);
		source_bytes.at(0) = byte{ 1 };  // The `i64` alternative, as tags start at 1.
		const i64 payload  = 42;
		std::memcpy(source_bytes.data() + tag_size, &payload, sizeof(payload));

		auto variant         = process.createOwnedVMValue(source_slot);
		auto variant_copy    = process.createOwnedVMValue(variant_type);
		auto number          = process.createOwnedVMValue(i64_type);
		auto foreign_process = other_process.createOwnedVMValue(
			other_process.getLoadedProgram()->getTypes().at(base::StrID("i64"))
		);
		ForeignVMValue foreign_implementation(process.getPID());

		auto payload_of = [](const vm::IVMValue& value) {
			return value.readData<vm::interpreted_data_variant::Variant>()
			    .value()
			    .referenced->readData<vm::interpreted_data_variant::Primitive>()
			    .value()
			    .value;
		};
		variant_copy->importDataFrom(*variant);
		ASSERT_EQUAL(payload_of(*variant_copy), 42);
		variant->importDataFrom(*variant);
		ASSERT_EQUAL(payload_of(*variant), 42);

		assertThrows<vm::exceptions::VMValueMismatchException>(
			[&] { variant_copy->importDataFrom(*number); }, "a value of another type"
		);
		assertThrows<vm::exceptions::VMValueMismatchException>(
			[&] { number->importDataFrom(*foreign_process); }, "a value of another process"
		);
		assertThrows<vm::exceptions::VMValueMismatchException>(
			[&] { number->importDataFrom(foreign_implementation); },
			"a value of another VM implementation"
		);

		ASSERT_HAS_VALUE(process.doRequest(vm::api::request::FreeVMValue{ variant.refMut() }));
		assertThrows<vm::exceptions::VMUseAfterFreeException>(
			[&] { variant_copy->importDataFrom(*variant); }, "a freed source"
		);
		assertThrows<vm::exceptions::VMUseAfterFreeException>(
			[&] { variant->importDataFrom(*variant_copy); }, "a freed destination"
		);

		for (auto* value: { &variant_copy, &number })
			ASSERT_HAS_VALUE(process.doRequest(vm::api::request::FreeVMValue{ value->refMut() }));
		ASSERT_HAS_VALUE(
			other_process.doRequest(vm::api::request::FreeVMValue{ foreign_process.refMut() })
		);
		vm::releaseLocalSlot(source_slot, memory);
		ASSERT_TRUE(memory.validateMemoryState());
		ASSERT_TRUE(other_process.getMemory().validateMemoryState());
	}

	void noDoubleDestructorCalls() {
		runTestOnVm("../../common/programs/no_double_destructor.dbc");
	}

	void variantDestructor() { runTestOnVm("variant_destructor.dbc"); }
};

TESTER_COMMON_MAIN("/src/vm/tests/runtime/memory/");
