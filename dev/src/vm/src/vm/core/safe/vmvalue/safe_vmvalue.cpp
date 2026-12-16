// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "safe_vmvalue.hpp"

#include <base/str/str_utils.hpp>

#include <logger/logger.hpp>

#include <vm/core/safe/exceptions.hpp>
#include <vm/core/safe/memory/local_slot_block.hpp>
#include <vm/core/safe/safe_vmprocess.hpp>

#include <ostream>

namespace {
	void hexdump(std::ostream& out, const byte* ptr, usize buflen, const std::string& indent) {
		const auto* buf = reinterpret_cast<const unsigned char*>(ptr);
		int         i = 0, j = 0;
		for (i = 0; i < buflen; i += 16) {
			out << indent << std::hex << std::setw(6) << std::setfill('0') << i << ": ";
			for (j = 0; j < 16; j++) {
				if (i + j < buflen) {
					out << std::hex << std::setw(2) << std::setfill('0')
					    << static_cast<int>(buf[i + j]) << " ";
				} else {
					out << "   ";
				}
			}
			out << " ";
			for (j = 0; j < 16; j++)
				if (i + j < buflen)
					out << (std::isprint(buf[i + j]) ? static_cast<char>(buf[i + j]) : '.');
			out << '\n';
		}
	}
}

vm::SafeVMValue::SafeVMValue(SafeVMProcess& process, TypeCRef type):
	  data(type->getSize()),
	  my_process(&process),
	  memory(&process.getMemory()),
	  type(type),
	  pointer(memory->allocateDummy(type, data.data()), 0) {
	memory->increaseBlockRefcount(pointer.getBlock());
}

vm::SafeVMValue::~SafeVMValue() {
	if (!pointer.isNull()) CORE_DEV_LOG(DVM, "VMValue not freed!\n");
}

void vm::SafeVMValue::exportData(Pointer dst) const { memory->copyPointedData(dst, pointer, type); }

void vm::SafeVMValue::importData(Pointer src) { memory->copyPointedData(pointer, src, type); }

void vm::SafeVMValue::exportToSlot(LocalSlot& slot) const {
	CORE_ASSERT(slot.type == type.get(), "Exporting a VMValue into a variable of another type!");
	if (slot.block == nullptr && type->needsBlock()) createLocalSlotBlock(slot, *memory);
	if (slot.block != nullptr) {
		exportData({ Ref(slot.block), 0 });
		return;
	}
	// Without a variant in the type, the data has no child blocks to carry over.
	memory->overwriteBytes({ slot.data, type->getSize().asInt() }, data.data(), type);
}

void vm::SafeVMValue::importFromSlot(const LocalSlot& slot) {
	CORE_ASSERT(slot.type == type.get(), "Importing a VMValue from a variable of another type!");
	if (slot.block != nullptr) {
		importData({ Ref(slot.block), 0 });
		return;
	}
	memory->copyBytesIntoPointedData(pointer, slot.data, type);
}

void vm::SafeVMValue::importDataFrom(const IVMValue& source) {
	const auto* safe_source = dynamic_cast<const SafeVMValue*>(&source);
	if (safe_source == nullptr)
		throw exceptions::VMValueMismatchException(
			"the source belongs to another VM implementation"
		);
	if (safe_source->my_process.get() != my_process.get())
		throw exceptions::VMValueMismatchException("the source belongs to another process");
	if (safe_source->type.get() != type.get())
		throw exceptions::VMValueMismatchException(
			base::strConcat(
				"the source has type '",
				safe_source->type->getName().str(),
				"', expected '",
				type->getName().str(),
				"'"
			)
		);
	if (pointer.isNull() || safe_source->pointer.isNull())
		throw exceptions::VMUseAfterFreeException();
	// Copying releases the destination's child blocks first, which would be the source's too.
	if (safe_source == this) return;
	importData(safe_source->pointer);
}

vm::SafeVMValueRef vm::SafeVMValue::asRef() const { return { *my_process.get(), type, pointer }; }

void vm::SafeVMValue::freeData() {
	memory->freeBlockData(pointer.getBlock());
	memory->decreaseBlockRefcount(pointer.getBlock());
	pointer = Pointer::null();
}

vm::PID vm::SafeVMValue::getPID() const { return my_process->getPID(); }

base::CRef<vm::code::valid_type::ValidType> vm::SafeVMValue::getType() const {
	const auto& types = my_process->loader.getHighProgram()->types();
	return types.at(getTypeID());
}

vm::code::valid_type::ValidTypeID vm::SafeVMValue::getTypeID() const {
	// Safe TypeIDs are asserted (in the type builder) to be numerically equal to ValidTypeIDs.
	return code::valid_type::ValidTypeID(type->getID().asInt());
}

Bytes vm::SafeVMValue::getDataSize() const { return type->getSize(); }

byte* vm::SafeVMValue::getBytes() { return data.data(); }

const byte* vm::SafeVMValue::getBytes() const { return data.data(); }

void vm::SafeVMValue::dprint(std::ostream& out, const std::string& indent) const {
	out << indent << "---- VMValue ----\n";
	out << indent << "Type: " << type->getName().str() << " (Size: " << type->getSize().asInt()
	    << " bytes)\n";
	out << indent << "Value:";

	const auto type_name = type->getName();

	if (type_name == base::StrID("i64"))
		out << " " << readBytes<i64>() << " (as i64)\n";
	else if (type_name == base::StrID("i32"))
		out << " " << readBytes<i32>() << " (as i32)\n";
	else if (type_name == base::StrID("i16"))
		out << " " << readBytes<i16>() << " (as i16)\n";
	else if (type_name == base::StrID("byte"))
		out << " " << readBytes<char>() << " (as byte)\n";
	else
		out << " <Unable to interpret>\n";

	out << "Bytes:\n";
	hexdump(out, data.data(), data.size(), indent);
	out << indent << "-----------------\n";
}

base::Optional<vm::InterpretedDataVariant> vm::SafeVMValue::readData() const {
	return asRef().readData();
}
