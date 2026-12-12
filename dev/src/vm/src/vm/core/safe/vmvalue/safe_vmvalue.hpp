// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <vm/api/data/process_info.hpp>
#include <vm/core/safe/memory/frame.hpp>
#include <vm/core/safe/memory/memory.hpp>
#include <vm/core/safe/type_metadata/definitions.hpp>
#include <vm/core/safe/vmvalue/safe_vmvalueref.hpp>
#include <vm/core/vmvalue/ivmvalue.hpp>
#include <vm/utils/interpret.hpp>

#include <ostream>

namespace vm {
	class SafeVMProcess;

	/**
	 * @brief Storage for a value in the safe VM. It is meant to import a value into / export a
	 * value out of the VM. It is NOT meant to be used by the internal memory module.
	 * @note Passed data is copied.
	 * @note SafeVMValues can be used only in the processes which were used when initializing them.
	 * They can't be transferred in between different processes.
	 *
	 * @note There are two ways to create a SafeVMValue:
	 * 1) with `SafeVMProcess::createVMValue()` - the value is owned by the process (kept alive in
	 * its list of owned values) and its data is freed automatically when the process is
	 * deinitialized. 2) with `SafeVMProcess::createOwnedVMValue()` - ownership is transferred to
	 * the caller, who is responsible for freeing the data (the destructor does not free it).
	 * Outside of the VM that is done with `api::freeVMValue`.
	 */
	class SafeVMValue final: public IVMValue {
	private:
		friend class SafeVMProcess;
		// @note: This is because we call freeData() in `call_builtinfunc` opcode implementation.
		friend class OpFuns;
		friend class SafeExtCContext;
		friend class SafeVMThread;

		/**
		 * @brief Creates an empty SafeVMValue of the specified type.
		 */
		SafeVMValue(SafeVMProcess& process, TypeCRef type);

		std::vector<byte>  data;        /// data.size() == type.getSize()
		Ref<SafeVMProcess> my_process;  /// The process for which the SafeVMValue exists.
		Ref<Memory>        memory;

		/// True when the VMValue is owned by the process (i.e. function return values). The process
		/// frees them on it's own.
		bool owned_by_process = false;

		/**
		 * @brief Frees the data of the SafeVMValue (deinitializes the blocks in the memory module).
		 * This function has to be called manually when using values created with the
		 * `SafeVMProcess::createOwnedVMValue()` function (process-owned values are freed for you).
		 *
		 * @note At first glance, one could wonder why do you have to manually call freeData()
		 * instead of putting the free'ing logic into the destructor. The answer is - freeing blocks
		 * in the memory module isn't exception free.
		 *
		 * @note Private, because it is not synchronized with the process. Only the VM internals
		 * can call it directly, everyone else frees a value with `api::freeVMValue`.
		 */
		void freeData();

	public:
		SafeVMValue(const SafeVMValue&)            = delete;
		SafeVMValue(SafeVMValue&&)                 = default;
		SafeVMValue& operator=(const SafeVMValue&) = delete;
		SafeVMValue& operator=(SafeVMValue&&)      = default;

		~SafeVMValue() override;

		/** @brief Copies the value's data into the safe VM memory pointed to by `dst`. */
		void exportData(Pointer dst) const;

		/** @brief Fills the value's data with the bytes pointed to by `src`. */
		void importData(Pointer src);

		/**
		 * @brief Copies the value into a local variable. The variable gets a block only when its
		 * type needs one, see `Type::needsBlock`.
		 */
		void exportToSlot(LocalSlot& slot) const;

		/** @brief Fills the value from a local variable, without giving the variable a block. */
		void importFromSlot(const LocalSlot& slot);

		/**
		 * @brief Copies the data of `source` into this value.
		 * @throws exceptions::VMValueMismatchException when `source` belongs to another VM
		 * implementation or process, or has another type.
		 * @throws exceptions::VMUseAfterFreeException when either value was freed.
		 */
		void importDataFrom(const IVMValue& source) override;

		[[nodiscard]] SafeVMValueRef asRef() const;

		[[nodiscard]] base::CRef<code::valid_type::ValidType> getType() const override;

		[[nodiscard]] code::valid_type::ValidTypeID getTypeID() const override;

		[[nodiscard]] Bytes getDataSize() const override;

		[[nodiscard]] base::Optional<InterpretedDataVariant> readData() const override;

		[[nodiscard]] PID getPID() const override;

		/// Safe VM runtime type metadata of the stored value.
		TypeCRef type;

	private:
		Pointer pointer;

	public:
		[[nodiscard]] byte* getBytes() override;

		[[nodiscard]] const byte* getBytes() const override;

		/** @copydoc IVMValue::dprint */
		void dprint(std::ostream& out, const std::string& indent = "") const override;
	};
}
