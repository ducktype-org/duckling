// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <backends/llvm/llvm_backend.hpp>
#include <backends/llvm_private/abi_converter.hpp>
#include <global_state/backend_options.hpp>
#include <llvm_helpers/llvm_helpers.hpp>

#include <concepts>
#include <mutex>
#include <ranges>
#include <type_traits>
#include <utility>
#include <vector>

LLVM_INCLUDE_BEGIN()

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/ManagedStatic.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

LLVM_INCLUDE_END()

#include "call_lowering.hpp"
#include "llvm_lowering.hpp"
#include "module_impl.hpp"
#include "type_from_layout.hpp"

#include <ctv/numeric_value.hpp>
#include <lir/lir_structure/lir_structure.hpp>
#include <tsl/type_layout.hpp>

#include <base/collections/maps.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/misc/int_conv.hpp>
#include <base/pointers/box.hpp>
#include <base/pointers/ref.hpp>

#include <init/init.hpp>
#include <logger/logger.hpp>

// useful: https://github.com/llvm/llvm-project/tree/main/llvm/examples
namespace {
	/**
	 * @brief Converts a NumericValue into its corresponding llvm::Constant representation.
	 * @param numeric The NumericValue to convert.
	 * @param llvm_type The expected LLVM type.
	 * @return The created llvm::Constant*.
	 */
	auto numericValueToLLVMConstant(
		const compiler::numeric_value::NumericValue& numeric, const Ref<llvm::Type> llvm_type
	) {
		return std::visit(
			[&](auto&& val) -> llvm::Constant* {
				using T = std::decay_t<decltype(val)>;

				if constexpr (std::is_integral_v<T>) {
					if (!llvm_type->isIntegerTy()) {
						CORE_PANIC(
							"LLVM lowering: Type mismatch. NumericValue is integer, but LLVM type "
							"is not"
						);
					}

					if constexpr (std::is_signed_v<T>)
						return llvm::ConstantInt::getSigned(llvm_type.get(), static_cast<i64>(val));
					else
						return llvm::ConstantInt::get(llvm_type.get(), static_cast<u64>(val), false);
				} else if constexpr (std::is_same_v<T, f32>) {
					if (!llvm_type->isFloatTy()) {
						CORE_PANIC(
							"LLVM lowering: Type mismatch. NumericValue is f32, but LLVM type is "
							"not"
						);
					}
					return llvm::ConstantFP::get(llvm_type.get(), static_cast<f64>(val));
				} else if constexpr (std::is_same_v<T, f64>) {
					if (!llvm_type->isDoubleTy()) {
						CORE_PANIC(
							"LLVM lowering: Type mismatch. NumericValue is f64, but LLVM type is "
							"not"
						);
					}
					return llvm::ConstantFP::get(llvm_type.get(), val);
				} else {
					CORE_PANIC("LLVM lowering: Unsupported numeric type in NumericValue");
				}
			},
			numeric.getStorage()
		);
	}

	/// Number of fields of the `String` class: pointer, length, capacity and offset.
	constexpr unsigned STRING_FIELD_COUNT = 4;
	/// Number of fields of a char slice: pointer and length.
	constexpr unsigned CHAR_SLICE_FIELD_COUNT = 2;

	/**
	 * @brief Converts a char backed CTV (a char slice or a `String`) into its corresponding
	 * llvm::Constant representation.
	 *
	 * Both are structs starting with a pointer to the characters and their length, so they share
	 * the private constant global holding the bytes. `String` additionally stores the capacity,
	 * which equals the length because the buffer is exactly as long as its content, and the
	 * offset, which is zero.
	 *
	 * @param content The characters of the value.
	 * @param is_string_class True for a `String`, false for a char slice.
	 * @param llvm_type The expected type.
	 * @param llvm_module The LLVM module into which the character global should be injected.
	 * @return The created llvm::Constant*.
	 */
	llvm::Constant* charBackedCtvToLLVMConstant(
		const base::StrID content,
		const bool        is_string_class,
		Ref<llvm::Type>   llvm_type,
		Ref<llvm::Module> llvm_module
	) {
		const auto string_constant = llvm::ConstantDataArray::getString(
			llvm_type->getContext(), content.strView(), /*AddNull=*/false
		);
		const auto string_global = new llvm::GlobalVariable(
			*llvm_module,
			string_constant->getType(),
			/*isConstant=*/true,
			llvm::GlobalValue::PrivateLinkage,
			string_constant
		);

		const auto struct_type = llvm::cast<llvm::StructType>(llvm_type.get());
		CORE_ASSERT(
			struct_type->getNumElements()
		        == (is_string_class ? STRING_FIELD_COUNT : CHAR_SLICE_FIELD_COUNT),
			"LLVM lowering: unexpected layout of a char backed compile time value."
		);

		const u64 length = content.strView().size();
		auto      field  = [&](const unsigned index, const u64 value) {
			return llvm::ConstantInt::get(struct_type->getElementType(index), value);
		};

		std::vector<llvm::Constant*> fields{ string_global, field(1, length) };
		if (is_string_class) {
			fields.push_back(field(2, length));
			fields.push_back(field(3, 0));
		}
		return llvm::ConstantStruct::get(struct_type, fields);
	}

	/**
	 * @brief Converts a CTV into its corresponding llvm::Constant representation.
	 * @param ctv The CTV to convert.
	 * @param llvm_type The expected type.
	 * @param llvm_module The LLVM module into which global constants should be injected.
	 * @return The created llvm::Constant*.
	 */
	llvm::Constant* ctvToLLVMConstant(
		const compiler::ctv::CompileTimeValue& ctv,
		Ref<llvm::Type>                        llvm_type,
		Ref<llvm::Module>                      llvm_module
	) {
		variant_match(ctv.getStorage()) {
			variant_case(compiler::numeric_value::NumericValue, numeric) {
				return numericValueToLLVMConstant(numeric, llvm_type);
			}
			variant_case(bool, val) {
				if (!llvm_type->isIntegerTy(1)) {
					CORE_PANIC(
						"LLVM lowering: Type mismatch. CTV is a boolean, but LLVM type is not"
					);
				}
				return llvm::ConstantInt::get(llvm_type.get(), val ? 1 : 0, false);
			}
			variant_case_novalue(compiler::tsh::ValueType<>) {
				// @TODO: #1709 This is a stub representation of meta types in LLVM for the code
				// using compile time operations on types to compile. This should never be used in
				// runtime.
				return llvm::ConstantInt::get(llvm_type.get(), 0, false);
			}
			variant_case(char, c) {
				return llvm::ConstantInt::get(llvm_type.get(), u64((unsigned char) c));
			}
			variant_case(compiler::ctv::CompileTimeValue::CharSliceValue, char_slice) {
				return charBackedCtvToLLVMConstant(
					char_slice.value, /*is_string_class=*/false, llvm_type, llvm_module
				);
			}
			variant_case(compiler::ctv::CompileTimeValue::StringClassValue, string_value) {
				return charBackedCtvToLLVMConstant(
					string_value.value, /*is_string_class=*/true, llvm_type, llvm_module
				);
			}
			variant_case_novalue(compiler::ctv::CompileTimeValue::TypeTuple) {
				return llvm::Constant::getNullValue(llvm_type.get());
			}
			variant_default {
				throw base::NotYetImplemented(
					base::strConcat(
						"Conversion from CTV to LLVM constant for this type. Index in CTV "
						"variant: ",
						ctv.getStorage().index()
					)
				);
			}
		}
		CORE_UNREACHABLE();
	}
}

namespace compiler::backend_llvm {

	void configureAssemblySyntax() {
		using AssemblySyntax     = global_state::BackendOptions::LLVMBackend::AssemblySyntax;
		const auto& llvm_backend = global_state::getBackendOptions()->llvm_backend;
		if (!llvm_backend || llvm_backend->asm_syntax != AssemblySyntax::Intel) return;

		constexpr auto OPTION_NAME = "x86-asm-syntax";
		auto*          option      = llvm::cl::getRegisteredOptions().lookup(OPTION_NAME);
		if (!option || option->addOccurrence(0, OPTION_NAME, "intel"))
			CORE_PANIC("LLVM error: unable to select Intel assembly syntax");
	}

	namespace {
		std::once_flag llvm_init_flag;

		/**
		 * @brief Initializes some llvm components.
		 * @note Thread-safe via std::call_once. LLVM's InitializeNativeTarget() family
		 *       uses non-thread-safe static bool guards internally, so concurrent calls
		 *       can register the same target twice, causing "Cannot choose between targets"
		 *       errors in lookupTarget().
		 */
		void init() {
			std::call_once(llvm_init_flag, []() {
				const bool v1 = llvm::InitializeNativeTarget();
				const bool v2 = llvm::InitializeNativeTargetAsmPrinter();

				CORE_ASSERT(not v1, "failed to initialize llvm (1)");
				CORE_ASSERT(not v2, "failed to initialize llvm (2)");
			});
		}

		void llvmDeinit() {
			// I'm not sure if this is a proper/stable
			// way to clean up llvm, but it works.
			// If it ever breaks, a quick-fix is just to comment it out
			// and let memory leak.
			// @note: There is also llvm_shutdown_obj helper object,
			// but we don't use it here in favor of deinit module.
			//
			// Note from LLVM docs:
			// IMPORTANT: it's only safe to call llvm_shutdown() in single thread, without any other
			// threads executing LLVM APIs. llvm_shutdown() should be the last use of LLVM APIs.
			llvm::llvm_shutdown();
		}

		RUN_BEFORE_MAIN(init::registerForDeinit(llvmDeinit));

		/**
		 * @brief Returns reference to the llvm context.
		 * @note as per https://llvm.org/doxygen/classllvm_1_1LLVMContext.html#details
		 * single context can't be used my multiple threads.
		 * @note as of 9.11.2024 I did not find the reason, to have more than one context per
		 * thread, hence this function.
		 *
		 * @return llvm::LLVMContext&
		 */
		llvm::LLVMContext& getLLVMContext() {
			thread_local llvm::LLVMContext context;
			return context;
		}

		// @TODO: #3905 check whether this function is still needed, delete it if not
		[[maybe_unused]] auto voidType(llvm::LLVMContext& context) {
			return llvm::Type::getVoidTy(context);
		}

		// @TODO: #3905 check whether this function is still needed, delete it if not
		[[maybe_unused]] auto i64Type(llvm::LLVMContext& context) {
			return llvm::Type::getInt64Ty(context);
		}

		// @TODO: #3905 check whether this function is still needed, delete it if not
		[[maybe_unused]] auto i32Type(llvm::LLVMContext& context) {
			return llvm::Type::getInt32Ty(context);
		}

		/**
		 * @note bools in LLVM are just i1 (i8 when stored in memory)
		 */
		// @TODO: #3905 check whether this function is still needed, delete it if not
		[[maybe_unused]] auto i1Type(llvm::LLVMContext& context) {
			return llvm::Type::getInt1Ty(context);
		}

		llvm::IntegerType* variantTagType(
			llvm::LLVMContext& context, const tsl::VariantTypeLayout& layout
		) {
			return llvm::Type::getIntNTy(
				context, base::safeIntConv<unsigned>(layout.getTagSize().asInt())
			);
		}
	}

	/**
	 * @brief Converts a TypeLayout into its corresponding llvm::Type representation.
	 *
	 * Simple types usually have direct counterparts, such as integral and empty layouts. Composite
	 * types may require the creation of LLVM struct types, which are checked against the types
	 * already cached in the LLVM context.
	 *
	 * @param module The LLVM module to get the LLVM Context and Module DataLayout.
	 * @param layout The TypeLayout to convert.
	 * @return The created llvm::Type*.
	 */
	auto typeFromLayout(const Ref<llvm::Module> module, const CRef<tsl::TypeLayout> layout)
		-> llvm::Type* {
		auto& llvm_context = module->getContext();

		variant_match(layout->getVariant()) {
			variant_case_novalue(tsl::EmptyTypeLayout) {
				return llvm::Type::getVoidTy(llvm_context);
			}
			variant_case_novalue(tsl::IntegralTypeLayout) {
				return llvm::Type::getIntNTy(
					llvm_context, base::safeIntConv<unsigned>(static_cast<usize>(layout->getSize()))
				);
			}
			variant_case_novalue(tsl::FloatTypeLayout) {
				// see https://llvm.org/docs/LangRef.html#floating-point-types for docs on LLVM
				// floating point types
				switch (static_cast<usize>(layout->getSize())) {
				case 32:
					return llvm::Type::getFloatTy(llvm_context);
				case 64:
					return llvm::Type::getDoubleTy(llvm_context);
				default:
					CORE_PANIC("Float size different than 32 or 64 not implemented yet.");
				}
			}
			variant_case(tsl::ClassTypeLayout, class_layout) {
				const auto class_name = class_layout.getMangledName().strView();

				// Get the struct from the context, if it has been previously defined.
				if (llvm::StructType* struct_type
				    = llvm::StructType::getTypeByName(llvm_context, class_name);
				    struct_type) {
					return struct_type;
				}

				// Otherwise, define the struct in LLVM.
				// - First, create an opaque type.
				llvm::StructType* struct_type = llvm::StructType::create(llvm_context, class_name);
				// - Then, collect the member types.
				const usize              num_sub_layouts = class_layout.getNumSubLayouts();
				std::vector<llvm::Type*> member_types;
				member_types.reserve(num_sub_layouts);
				for (usize layout_idx = 0; layout_idx < num_sub_layouts; layout_idx++) {
					const CRef<tsl::TypeLayout> field_layout
					    = class_layout.getFieldLayoutOfLayoutIndex(layout_idx);
					member_types.push_back(typeFromLayout(module, field_layout));
				}
				// - Finally, set the body of the struct and return it.
				struct_type->setBody(member_types, /*is_packed=*/false);

				// Now, confirm that the LLVM struct layout matches the TSL type layout.
				// - First, get the LLVM struct layout.
				const llvm::DataLayout&   data_layout   = module->getDataLayout();
				const llvm::StructLayout& struct_layout = *data_layout.getStructLayout(struct_type);

				// - Then, check each field's offset.
				for (usize layout_idx = 0; layout_idx < num_sub_layouts; layout_idx++) {
					[[maybe_unused]] const Bytes expected_offset
					    = class_layout
					          .getOffsetOfFieldSymbol(
								  class_layout.getFieldSymbolOfLayoutIndex(layout_idx)
							  )
					          .value();
					[[maybe_unused]] const auto actual_offset = Bytes(
						struct_layout.getElementOffset(base::safeIntConv<unsigned>(layout_idx))
					);
					CORE_ASSERT(
						expected_offset == actual_offset,
						base::strConcat(
							"LLVM struct layout mismatch for class '",
							class_name,
							"' at field index ",
							base::toString(layout_idx),
							": expected offset ",
							base::toString(expected_offset),
							", got ",
							base::toString(actual_offset)
						)
					);
				}
				// - Finally, check the size, which is also the stride of an array of the class.
				CORE_ASSERT(
					Bytes(struct_layout.getSizeInBytes())
				        == base::bits2bytesRoundUp(class_layout.getSize()),
					base::strConcat("LLVM struct size mismatch for class '", class_name, "'")
				);

				// Finally, return the struct type.
				return struct_type;
			}
			variant_case(tsl::PointerTypeLayout, pointer_layout) {
				return llvm::PointerType::getUnqual(llvm_context);
			}
			variant_case_novalue(tsl::FunctionalTypeLayout) {
				return llvm::PointerType::getUnqual(llvm_context);
			}
			variant_case(tsl::StaticArrayTypeLayout, static_array_layout) {
				llvm::Type* element_type
				    = typeFromLayout(module, static_array_layout.getElementLayout());
				return llvm::ArrayType::get(element_type, static_array_layout.getElementCount());
			}
			variant_case(tsl::MetaTypeLayout, meta_layout) {
				// @TODO: #1709 This is a stub representation of meta types in LLVM for the code
				// using compile time operations on types to compile. This should never be used in
				// runtime.
				return llvm::Type::getIntNTy(
					llvm_context, base::safeIntConv<unsigned>(static_cast<usize>(layout->getSize()))
				);
			}
			variant_case(tsl::VariantTypeLayout, variant_layout) {
				// Variants lower to a literal struct (structurally uniqued by LLVM), mirroring the
				// TSL layout: { tag, [pad x i8], [payload x i8], [0 x iA] }.
				// A class struct gets its TSL alignment from its typed members. Here the payload
				// is untyped bytes, so without the empty array of `iA` (A = the TSL alignment)
				// the struct would only be as aligned as its tag. That array takes no space, but
				// it gives the struct the TSL alignment, so a variant inside a class lands at its
				// TSL field offset.
				const usize data_offset = variant_layout.getDataOffset().asInt();
				const usize tag_bytes   = base::bits2bytes(variant_layout.getTagSize()).asInt();
				const usize total_bytes = base::bits2bytes(layout->getSize()).asInt();
				const usize data_bytes  = total_bytes - data_offset;
				const usize alignment   = layout->getAlignment().asInt();

				llvm::Type* i8_type = llvm::Type::getInt8Ty(llvm_context);

				std::vector<llvm::Type*> members;
				members.push_back(variantTagType(llvm_context, variant_layout));
				if (data_offset > tag_bytes)
					members.push_back(llvm::ArrayType::get(i8_type, data_offset - tag_bytes));
				members.push_back(llvm::ArrayType::get(i8_type, data_bytes));
				members.push_back(
					llvm::ArrayType::get(
						llvm::Type::getIntNTy(
							llvm_context, base::safeIntConv<unsigned>(alignment * 8)
						),
						0
					)
				);

				return llvm::StructType::get(llvm_context, members, /*isPacked=*/false);
			}
			variant_default {
				CORE_PANIC(
					base::strConcat("Type not handled yet: ", layout->toStringIdentification())
				);
			}
		}
		CORE_UNREACHABLE();
	}

	auto alignmentFromLayout(const Ref<llvm::Module> module, const CRef<tsl::TypeLayout> layout)
		-> llvm::Align {
		const auto tsl_alignment = llvm::Align(layout->getAlignment().asInt());
		const auto abi_alignment
		    = module->getDataLayout().getABITypeAlign(typeFromLayout(module, layout));
		return std::max(tsl_alignment, abi_alignment);
	}

	namespace {
		/// Arrays of at least this many bytes get `LARGE_ARRAY_ALIGNMENT` when they own their
		/// storage.
		constexpr u64 LARGE_ARRAY_MIN_SIZE = 16;
		/// The alignment of a large array's own storage: the width of an SSE / NEON vector.
		constexpr u64 LARGE_ARRAY_ALIGNMENT = 16;

		/**
		 * @brief The alignment of storage that holds a value of the given layout on its own (a
		 * local variable or a global): `alignmentFromLayout`, raised to 16 bytes for arrays of 16
		 * bytes or more.
		 *
		 * The data layout aligns an array only as much as its element, so an `i64` array may start
		 * at an 8-byte boundary. Then every 16-byte vector load of a vectorized loop is misaligned,
		 * and one in four splits a cache line, which makes summing an `i64[100000]` ~20% slower.
		 * clang aligns such arrays to 16 bytes for the same reason. Places derived from the storage
		 * keep assuming only `alignmentFromLayout`, because an array inside a class is not raised.
		 */
		auto storageAlignmentFromLayout(
			const Ref<llvm::Module> module, const CRef<tsl::TypeLayout> layout
		) -> llvm::Align {
			const auto  alignment   = alignmentFromLayout(module, layout);
			auto*       llvm_type   = typeFromLayout(module, layout);
			const auto& data_layout = module->getDataLayout();
			if (llvm_type->isArrayTy()
			    && data_layout.getTypeAllocSize(llvm_type) >= LARGE_ARRAY_MIN_SIZE) {
				return std::max(alignment, llvm::Align(LARGE_ARRAY_ALIGNMENT));
			}
			return alignment;
		}

		/**
		 * @brief This only inserts a global variable declaration if it doesn't exist.
		 * It does not set any initializer or linkage.
		 */
		Ref<llvm::Constant> getOrInsertGlobalVariable(
			const Ref<llvm::Module> module, const lir::LIRGlobal& lir_global
		) {
			const auto mangled_name = lir_global.mangled_name.strView();

			if (const auto global = module->getGlobalVariable(mangled_name)) return global;

			const auto global_type = typeFromLayout(module, lir_global.layout);

			return module->getOrInsertGlobal(mangled_name, global_type);
		}

		/**
		 * Adds a global variable to the module based on the LIRGlobal description.
		 * Sets the initial value to null (this function does not handle constructors and proper
		 * initialization),
		 */
		Ref<llvm::GlobalVariable> addGlobalVariable(
			const Ref<llvm::Module> module, const lir::LIRGlobalData& lir_global
		) {
			getOrInsertGlobalVariable(module, lir_global.global);

			const Ref<llvm::GlobalVariable> global
			    = module->getNamedGlobal(lir_global.global.mangled_name.strView());

			CORE_ASSERT(global->isDeclaration(), "Global is not the declaration");

			global->setLinkage(
				lir_global.global.link_once ? llvm::GlobalValue::LinkOnceODRLinkage
				                            : llvm::GlobalValue::ExternalLinkage
			);
			global->setConstant(lir_global.global.type == lir::LIRGlobalType::Constant);
			global->setAlignment(storageAlignmentFromLayout(module, lir_global.global.layout));

			// We set null initialization for all globals by default to keep potential uninitialized
			// memory issues easier to track.
			global->setInitializer(llvm::Constant::getNullValue(global->getValueType()));

			return global;
		}
	}

	/**
	 * @brief This struct should be treated as a function,
	 * that takes LLVMContext, LIRFunction and LLVM Module,
	 * and generates LLVM function in given module based
	 * on provided LIRFunction.
	 */
	struct LIRFunction2LLVM final {
		Ref<llvm::Module>   module;
		llvm::LLVMContext&  context;
		query::Context&     ctx;
		CRef<lir::Function> lir_function;

		MRef<llvm::BasicBlock> local_variables;

		LIRFunction2LLVM(
			query::Context&           ctx,
			const CRef<lir::Function> lir_function,
			const Ref<llvm::Module>   module
		):
			  module(module),
			  context(module->getContext()),
			  ctx(ctx),
			  lir_function(lir_function) {}

	private:
		/**
		 * @brief Starts temporary lifetimes before initialization.
		 * The caller must explicitly call end() before leaving the lowering scope.
		 */
		class TemporaryLifetimes final {
			LIRFunction2LLVM&              lowering;
			llvm::IRBuilder<>&             builder;
			std::vector<llvm::AllocaInst*> allocations;

			auto start(llvm::AllocaInst* allocation) -> llvm::AllocaInst* {
				allocations.push_back(allocation);
				builder.CreateLifetimeStart(allocation);
				return allocation;
			}

		public:
			TemporaryLifetimes(LIRFunction2LLVM& lowering, llvm::IRBuilder<>& builder):
				  lowering(lowering),
				  builder(builder) {}

			TemporaryLifetimes(const TemporaryLifetimes&)            = delete;
			TemporaryLifetimes& operator=(const TemporaryLifetimes&) = delete;

			~TemporaryLifetimes() {
				CORE_ASSERT_NOEXCEPT(
					allocations.empty(), "Temporary lifetimes must be ended explicitly"
				);
			}

			auto createEntryAlloca(llvm::Type* type, const llvm::Twine& name) -> llvm::AllocaInst* {
				return start(lowering.createEntryAlloca(type, name));
			}

			auto createAllocaForLayout(const CRef<tsl::TypeLayout> layout, const llvm::Twine& name)
				-> llvm::AllocaInst* {
				return start(lowering.createAllocaForLayout(layout, name));
			}

			void end() {
				for (auto* allocation: allocations | std::views::reverse)
					builder.CreateLifetimeEnd(allocation);
				allocations.clear();
			}
		};

		/**
		 * @brief Creates a stack allocation at the beginning of the function's entry block.
		 */
		auto createEntryAlloca(llvm::Type* type, const llvm::Twine& name) -> llvm::AllocaInst* {
			llvm::IRBuilder<> entry_builder(&*local_variables, local_variables->begin());
			return entry_builder.CreateAlloca(type, nullptr, name);
		}

		/**
		 * @brief Creates entry-block storage aligned as `storageAlignmentFromLayout` requires.
		 */
		auto createAllocaForLayout(const CRef<tsl::TypeLayout> layout, const llvm::Twine& name)
			-> llvm::AllocaInst* {
			auto* alloca = createEntryAlloca(typeFromLayout(module, layout), name);
			alloca->setAlignment(storageAlignmentFromLayout(module, layout));
			return alloca;
		}

		/**
		 * Maps LIR blocks to LLVM blocks.
		 * @note: Not all LLVM blocks will be here
		 */
		base::Map<lir::BlockRef, Ref<llvm::BasicBlock>> block_mapping;

		void generateMainBlocks(llvm::Function* fun) {
			auto block_ids = lir_function->getBlockIDs();
			// llvm prints in reverse... eh:
			for (auto block: lir_function->block_order) {
				llvm::BasicBlock* llvm_block = llvm::BasicBlock::Create(
					context, base::strConcat("lir_block_", block_ids[block]), fun
				);
				block_mapping.put(block, llvm_block);
			}
		}

		base::Map<lir::LIRLocalRef, u64> lir_local_ids;

		std::string llvmLocalName(const lir::LIRLocalRef lir_local) {
			// @TODO.. this might have to change in the future
			if (lir_local->helios_id)
				return base::strConcat("helios_", lir_local_ids[lir_local]);
			else
				return base::strConcat("tmp_", lir_local_ids[lir_local]);
		}

		/**
		 * @brief Maps lir locals to LLVM registers storing
		 * pointers to them.
		 */
		base::Map<lir::LIRLocalRef, Ref<llvm::Value>> local_register_map;

		bool              default_return_indirect = false;
		std::vector<bool> default_parameter_is_indirect;
		llvm::Value*      default_sret_pointer = nullptr;

		/**
		 * Fills local_register_map and block_mapping.
		 * @note It creates a IR Block that initialized all of local-values registers,
		 * and fill the ones representing function parameters with appropriate values.
		 */
		void generateMainBlocksAndLocals(llvm::Function* fun) {
			// allocate all local variables:

			// set local id map:
			lir_local_ids = lir_function->getLocalVariableIDs();

			// first block:
			llvm::BasicBlock* locals_block
			    = llvm::BasicBlock::Create(context, "local_variables", fun);
			local_variables = locals_block;

			llvm::IRBuilder<> locals_builder(locals_block);

			const bool is_default_abi = v_matches(lir_function->abi.value, lir::LIRAbi::DefaultAbi);
			if (is_default_abi && default_return_indirect) default_sret_pointer = fun->getArg(0);

			for (auto& var: lir_function->local_list) {
				CORE_ASSERT(
					var.layout->getSize() > Bits(0),
					"local variable with size 0 is not allowed in LLVM"
				);

				// The return temporary is the destination of the expression returned by the
				// function. Mapping it directly to the hidden sret pointer lets calls and
				// assignments construct a large result directly in caller-provided storage.
				if (is_default_abi && default_return_indirect
				    && var.special_kind == lir::LIRLocalSpecialKind::ReturnValue) {
					local_register_map.put(&var, default_sret_pointer);
					continue;
				}

				if_opt_some(var.parameter_index, parameter_index) {
					const auto source_index = base::safeIntConv<usize>(parameter_index);
					if (is_default_abi && default_parameter_is_indirect.at(source_index)) {
						const auto llvm_index = base::safeIntConv<unsigned>(
							parameter_index + (default_return_indirect ? 1 : 0)
						);
						local_register_map.put(&var, fun->getArg(llvm_index));
						continue;
					}
				}

				auto reg = createAllocaForLayout(var.layout, llvmLocalName(&var));

				// If local is a parameter we initialize it from
				// llvm parameter:
				if_opt_some(var.parameter_index, parameter_index) {
					const auto llvm_index = base::safeIntConv<unsigned>(
						parameter_index + (is_default_abi && default_return_indirect ? 1 : 0)
					);
					locals_builder.CreateStore(fun->getArg(llvm_index), reg);
				}
				local_register_map.put(&var, reg);
			}

			generateMainBlocks(fun);

			// here we assume that first block in block order is the entry block
			// it might be wrong, but it's good enough for now
			locals_builder.CreateBr(block_mapping[lir_function->block_order.at(0)].get());
		}

		/**
		 * @brief Maps LIRPlace to an LLVM pointer Value.
		 *
		 * This function may generate new LLVM instructions if necessary. For example,
		 * it may need to generate a GEP instruction to access a field of a struct or a load
		 * if LIRPlace has to be dereferenced.
		 *
		 * The overview of what this does is:
		 * - For a given LIRValue take a pointer to it.
		 * - Iterate through the projection chain which can store `FieldProjection`,
		 * `DerefProjection`, and `IndexProjection`.
		 * and add subsequent arguments to the currently built GEP instruction.
		 * - If a `DerefProjection` is encountered, we have to emit the GEP built up to this point,
		 * perform a load on the address it returned and start building a new GEP.
		 *
		 * @param place The LIRPlace to convert into an LLVM pointer Value.
		 * @param builder The LLVM IRBuilder to use for generating the pointer, if necessary.
		 * @return Pointer to the place described by `lir_place`.
		 */
		auto gepPointerFromLIRPlace(const lir::LIRPlace& place, llvm::IRBuilder<>& builder)
			-> llvm::Value* {
			// First, get the pointer and type of the base value.
			auto current_ptr = [&] -> llvm::Value* {
				variant_match(place.base) {
					variant_case(lir::LIRLocalRef, lir_local) {
						return local_register_map[lir_local].get();
					}
					variant_case(lir::LIRGlobal, lir_global) {
						return getOrInsertGlobalVariable(module, lir_global).get();
					}
				}
				CORE_UNREACHABLE();
			}();

			// Then, perform appropriate pointer modification based on the projection chain.
			// If the projection chain is empty, we can return the base pointer directly.
			if (not place.hasProjections()) return current_ptr;

			// Otherwise, we need to get the layout indices of the accessed fields.
			llvm::Type*               current_type = typeFromLayout(module, place.getBaseLayout());
			CRef<tsl::TypeLayout>     current_layout = place.getBaseLayout();
			std::vector<llvm::Value*> gep_indices;

			auto llvm_i32 = [&](u64 val) {
				return llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), val);
			};

			// A GEP constructor invoked when encountering a deref projection or when we went
			// through all projections. Creates a GEP from all projection indices up to this point
			// so `load` can be performed on the calculated address.
			auto flush_gep = [&]() {
				// Skip if GEP has no arguments.
				if (gep_indices.empty()) return;
				// Create a GEP if needed.
				current_ptr  = builder.CreateGEP(current_type, current_ptr, gep_indices);
				current_type = typeFromLayout(module, current_layout);
				gep_indices.clear();
			};

			// In LLVM, the first index of a GEP on a pointer navigates "through" the pointer
			// (treating it as an array). To access a structure's field, the first index
			// must be 0. This helper ensures such a base index exists for projections that need them.
			auto ensure_structural_base = [&]() {
				if (gep_indices.empty()) gep_indices.push_back(llvm_i32(0));
			};

			for (const auto& projection: place.projection_chain) {
				variant_match(projection.storage) {
					variant_case(lir::LIRPlace::FieldProjection, field) {
						ensure_structural_base();

						const auto& current_class_layout
						    = std::get<tsl::ClassTypeLayout>(current_layout->getVariant());
						const auto layout_idx
						    = current_class_layout.getLayoutIndexOfFieldSymbol(field.field_id)
						          .value();

						gep_indices.push_back(
							llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), layout_idx)
						);
						current_layout
						    = current_class_layout.getFieldLayoutOfLayoutIndex(layout_idx);
					}
					variant_case(lir::LIRPlace::IndexProjection, index) {
						// First load the index value.
						llvm::Value* index_value = loadLIRValue(*index.index, builder);
						variant_match(current_layout->getVariant()) {
							variant_case(tsl::StaticArrayTypeLayout, static_array_layout) {
								ensure_structural_base();
								// Then add it as the next argument to the GEP.
								gep_indices.push_back(index_value);
								// Lastly, update the current layout.
								current_layout = static_array_layout.getElementLayout();
							}
							variant_case(tsl::PointerTypeLayout, pointer_layout) {
								// Finish any struct/array GEP first
								flush_gep();

								// Load the pointer value (because current_ptr points to storage)
								current_ptr = builder.CreateLoad(builder.getPtrTy(), current_ptr);

								// Add an index for pointer arithmetic
								gep_indices.push_back(index_value);


								// Update layout/type
								current_layout = pointer_layout.getPointee(ctx);
								current_type   = typeFromLayout(module, current_layout);
							}
							variant_default { CORE_PANIC("Indexing into a non-array layout"); }
						}
					}
					variant_case_novalue(lir::LIRPlace::DerefProjection) {
						// If deref was encountered, we have to create a GEP which includes all the
						// projections built up to this point and perform a load.
						flush_gep();

						current_ptr = builder.CreateLoad(builder.getPtrTy(), current_ptr);

						const auto& current_pointer_layout
						    = std::get<tsl::PointerTypeLayout>(current_layout->getVariant());
						current_layout = current_pointer_layout.getPointee(ctx);
						current_type   = typeFromLayout(module, current_layout);
					}
				}
			}

			// After no more projections exist, we create a GEP instruction with all projections up
			// to this point. `current_ptr` stores a value which is the result of GEP.
			flush_gep();
			return current_ptr;
		}

		/**
		 * @brief Maps LIRValue to an LLVM Value.
		 *
		 * This function may generate new LLVM instructions if necessary. For example,
		 * when loading the value of a local variable (which we store behind a pointer
		 * to the stack), we need to generate a load instruction.
		 * Moreover, this load instruction has to be generated with each use, because
		 * the value of the variable may change between uses.
		 *
		 * @note In llvm a lot of things can be treated as values, and
		 * it's based on inheritance.
		 * @param lir_location The LIRValue to convert into an LLVM Value.
		 * @param builder The LLVM IRBuilder to use for loading the value, if necessary.
		 * @return The loaded LLVM Value.
		 */
		auto loadLIRValue(const lir::LIRValue& lir_location, llvm::IRBuilder<>& builder)
			-> llvm::Value* {
			variant_match(lir_location.getVariant()) {
				variant_case(lir::LIRConstant, constant) {
					const auto llvm_type = typeFromLayout(module, constant.layout);
					return ctvToLLVMConstant(constant.value, llvm_type, module);
				}
				variant_case(lir::LIRPlace, place) {
					// We store local values behind pointers to stack-allocated memory.
					// We need to load them (or their fields) before using them.
					// Similarly, we need to use global values or their fields before use.
					const auto   llvm_type    = typeFromLayout(module, place.layout);
					llvm::Value* accessed_ptr = gepPointerFromLIRPlace(place, builder);
					return builder.CreateLoad(llvm_type, accessed_ptr);
				}
				variant_case(lir::BlockRef, lir_block) { return block_mapping[lir_block].get(); }
				variant_case(lir::FunctionLiteral, func) {
					return getOrInsertFunctionPrototypeFromLiteral(module, func).getCallee();
				}
				variant_default { CORE_PANIC("unknown lir location type"); }
			}
			CORE_UNREACHABLE();
		}

		/**
		 * @brief Caller-provided storage together with its guaranteed alignment.
		 */
		struct TemporaryStorage {
			Ref<llvm::Value> ptr;
			llvm::Align      alignment;
		};

		/**
		 * @brief Gets a LLVM pointer to the given LIRValue.
		 *
		 * This is used when a pointer to data is required (e.g., `builtin_list_push(list*, void*,
		 * uint64_t)`, requires a pointer to the inserted value for the implementation to work for
		 * generic list).
		 *
		 * - For `LIRPlace`, it returns the calculated address via `gepPointerFromLIRPlace`.
		 * - For `LIRConstant`, it loads the constant value into a created temporary and returns the
		 * address of the temporary.
		 * - Panics for other LIRValue variants (like BlockRef or FunctionLiteral).
		 *
		 * @param lir_location The LIRValue to obtain a pointer for.
		 * @param builder The LLVM IRBuilder to use for generating instructions.
		 * @param temporary Either lifetime scope for any storage allocated by this function
		 * (existing places and caller-provided storage are not registered in this scope)
		 * or storage in which a non-place value should be materialized.
		 * @return `llvm::Value*` with the pointer to the data.
		 */
		auto loadLIRValueToPointer(
			const lir::LIRValue&                                    lir_location,
			llvm::IRBuilder<>&                                      builder,
			std::variant<Ref<TemporaryLifetimes>, TemporaryStorage> temporary
		) -> llvm::Value* {
			auto resolve_temporary
			    = [&](const CRef<tsl::TypeLayout> layout,
			          const llvm::Twine&          name) -> std::pair<llvm::Value*, llvm::Align> {
				variant_match(temporary) {
					variant_case(Ref<TemporaryLifetimes>, temporaries) {
						auto* allocation = temporaries->createAllocaForLayout(layout, name);
						return { allocation, allocation->getAlign() };
					}
					variant_case(TemporaryStorage, storage) {
						return { storage.ptr.get(), storage.alignment };
					}
				}
				CORE_UNREACHABLE();
			};
			variant_match(lir_location.getVariant()) {
				variant_case(lir::LIRPlace, place) {
					return gepPointerFromLIRPlace(place, builder);
				}
				variant_case(lir::LIRConstant, constant) {
					llvm::Value* val = loadLIRValue(lir_location, builder);
					const auto [tmp, target_alignment]
					    = resolve_temporary(constant.layout, "tmp_const_ptr");
					const auto& data_layout      = module->getDataLayout();
					const auto  source_alignment = data_layout.getABITypeAlign(val->getType());
					if (val->getType()->isAggregateType()) {
						auto* llvm_constant = llvm::cast<llvm::Constant>(val);
						auto* storage       = new llvm::GlobalVariable(
							*module,
							val->getType(),
							true,
							llvm::GlobalValue::PrivateLinkage,
							llvm_constant,
							"aggregate_constant"
						);
						storage->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);

						storage->setAlignment(source_alignment);
						builder.CreateMemCpy(
							tmp,
							target_alignment,
							storage,
							source_alignment,
							data_layout.getTypeAllocSize(val->getType())
						);
					} else {
						builder.CreateAlignedStore(val, tmp, target_alignment);
					}
					return tmp;
				}
				variant_case(lir::FunctionLiteral, func) {
					llvm::Value* val            = loadLIRValue(lir_location, builder);
					const auto [tmp, alignment] = resolve_temporary(func.layout, "tmp_func_ptr");
					builder.CreateAlignedStore(val, tmp, alignment);
					return tmp;
				}
				variant_default { CORE_PANIC("Cannot get pointer to BlockRef"); }
			}
			CORE_UNREACHABLE();
		}

		auto layoutOfLIRValue(const lir::LIRValue& value) -> CRef<tsl::TypeLayout> {
			variant_match(value.getVariant()) {
				variant_case(lir::LIRPlace, place) { return place.layout; }
				variant_case(lir::LIRConstant, constant) { return constant.layout; }
				variant_case(lir::FunctionLiteral, func) { return func.layout; }
				variant_default { CORE_PANIC("Cannot get the layout of this LIR value"); }
			}
			CORE_UNREACHABLE();
		}

		void copyLIRValueToPointer(
			const lir::LIRValue&        source,
			llvm::Value*                destination_ptr,
			const CRef<tsl::TypeLayout> destination_layout,
			llvm::IRBuilder<>&          builder
		) {
			const auto& data_layout           = module->getDataLayout();
			const auto& source_layout         = layoutOfLIRValue(source);
			llvm::Type* source_type           = typeFromLayout(module, source_layout);
			llvm::Type* destination_type      = typeFromLayout(module, destination_layout);
			const auto  source_alignment      = alignmentFromLayout(module, source_layout);
			const auto  destination_alignment = alignmentFromLayout(module, destination_layout);
			CORE_ASSERT(
				data_layout.getTypeAllocSize(source_type)
			        == data_layout.getTypeAllocSize(destination_type),
				"LIR value copy size mismatch"
			);

			llvm::Value* source_ptr = loadLIRValueToPointer(
				source,
				builder,
				TemporaryStorage{ .ptr = destination_ptr, .alignment = destination_alignment }
			);
			if (source_ptr == destination_ptr) return;

			// A scalar is copied with a typed load + store. LLVM turns a 1-byte `memmove` into an
			// `i8` load + store, but only bit 0 of a stored `i1` is defined, so SROA may not
			// replace that `i8` load with the stored `i1`. The bool then stays on the stack and
			// keeps conditions like the bounds check of `List.at` alive inside hot loops. clang
			// does not hit this, because a C++ `bool` is an `i8` in memory.
			if (source_type == destination_type and not destination_type->isAggregateType()) {
				llvm::Value* value
				    = builder.CreateAlignedLoad(source_type, source_ptr, source_alignment);
				builder.CreateAlignedStore(value, destination_ptr, destination_alignment);
				return;
			}

			builder.CreateMemMove(
				destination_ptr,
				destination_alignment,
				source_ptr,
				source_alignment,
				data_layout.getTypeAllocSize(destination_type)
			);
		}

		/**
		 * @brief Gets a LLVM pointer to the copy of a given LIRValue.
		 *
		 * - For `LIRPlace`, place is copied from its existing storage.
		 * - For `LIRConstant`, constant is materialized
		 * directly in the new allocation.
		 * - Panics for other LIRValue variants (like BlockRef or FunctionLiteral).
		 *
		 * @param source The LIRValue to obtain a pointer for.
		 * @param builder The LLVM IRBuilder to use for generating instructions.
		 * @param temporaries Lifetime scope in which the copy is initialized and used.
		 * @return The new stack allocation containing the copy.
		 */
		llvm::AllocaInst* loadLIRValueToPointerCopy(
			const lir::LIRValue& source, llvm::IRBuilder<>& builder, TemporaryLifetimes& temporaries
		) {
			const auto& layout = layoutOfLIRValue(source);
			auto*       tmp    = temporaries.createAllocaForLayout(layout, "tmp_copy");
			copyLIRValueToPointer(source, tmp, layout, builder);
			return tmp;
		}

		void storeOutput(
			const lir::LIRPlace& output, const Ref<llvm::Value> value, llvm::IRBuilder<>& builder
		) {
			// We store local values behind pointers to stack-allocated memory.
			// We need to load them (or their fields) before using them.
			// Similarly, we need to use global values or their fields before use.
			llvm::Value* accessed_ptr = gepPointerFromLIRPlace(output, builder);
			builder.CreateStore(value.get(), accessed_ptr);
		}

		llvm::Value* castOperation(
			llvm::Value* argument, llvm::IRBuilder<>& builder, const lir::CastParameters& cast_params
		) const {
			const auto  target_layout = cast_params.target_layout;
			const auto  source_layout = cast_params.source_layout;
			const auto& source_type   = cast_params.source_type;
			const auto& target_type   = cast_params.target_type;

			const auto llvm_dst_ty = typeFromLayout(module, target_layout);

			const auto src_bits
			    = base::safeIntConv<unsigned>(static_cast<usize>(source_layout->getSize()));
			const auto dst_bits
			    = base::safeIntConv<unsigned>(static_cast<usize>(target_layout->getSize()));

			auto is_signed = [](const tsh::ValueType<>& type) -> bool {
				if (type.getType().getKind() == tsh::Kind::Integral) {
					return (
						tsh::IntegralAbstractType(type.getType()).getSignedness()
					    == tsh::IntegralAbstractType::Signedness::Signed
					);
				}
				// Char, bool, etc. are treated as unsigned
				return false;
			};

			variant_match(source_layout->getVariant()) {
				variant_case_novalue(tsl::IntegralTypeLayout) {
					// signedness comes from the symbol-level type information
					const bool src_signed = is_signed(source_type);

					variant_match(target_layout->getVariant()) {
						variant_case_novalue(tsl::IntegralTypeLayout) {
							// ================== Int -> Int ==================
							return builder.CreateIntCast(argument, llvm_dst_ty, src_signed);
						}
						variant_case_novalue(tsl::FloatTypeLayout) {
							// ================== Int -> Float ==================
							return src_signed ? builder.CreateSIToFP(argument, llvm_dst_ty)
							                  : builder.CreateUIToFP(argument, llvm_dst_ty);
						}
						variant_case_novalue(tsl::PointerTypeLayout) {
							// ================== Int -> Pointer ==================
							constexpr auto PTR_BITS
							    = static_cast<unsigned>(static_cast<usize>(tsl::POINTER_SIZE));
							const auto ptr_int_ty
							    = llvm::Type::getIntNTy(builder.getContext(), PTR_BITS);
							llvm::Value* int_for_ptr
							    = builder.CreateIntCast(argument, ptr_int_ty, src_signed);
							return builder.CreateIntToPtr(int_for_ptr, llvm_dst_ty);
						}
						variant_default {
							CORE_PANIC("Unsupported cast from integral-layout to target layout");
						}
					}
				}

				variant_case_novalue(tsl::FloatTypeLayout) {
					variant_match(target_layout->getVariant()) {
						variant_case_novalue(tsl::FloatTypeLayout) {
							// ================== Float -> Float ==================

							if (dst_bits > src_bits)
								return builder.CreateFPExt(argument, llvm_dst_ty);
							else if (dst_bits < src_bits)
								return builder.CreateFPTrunc(argument, llvm_dst_ty);
							else
								return argument;
						}
						variant_case_novalue(tsl::IntegralTypeLayout) {
							// ================== Float -> Int ==================


							// Here is a problem when the float is NaN or out of range of the int
							// then the behavior is undefined.
							const bool to_signed = is_signed(target_type);

							// Some other solution to consider in the future;
							// bool use_saturating_float_casts = true;

							// if (not use_saturating_float_casts) {
							// 	return to_signed ? builder.CreateFPToSI(argument, llvm_dst_ty)
							// 	                 : builder.CreateFPToUI(argument, llvm_dst_ty);
							// }

							// Use LLVM saturating fptosi/fptoui intrinsics when available.
							std::string instr = to_signed ? "fptosi" : "fptoui";

							// scalar
							llvm::FunctionType* func_type = llvm::FunctionType::get(
								llvm_dst_ty, { argument->getType() }, false
							);

							// name =  llvm.{fptosi, fptoui}.sat.i{int_width}.f{float_width}
							const std::string name = base::strConcat(
								"llvm.",
								instr,
								".sat.i",
								std::to_string(dst_bits),
								".f",
								std::to_string(src_bits)
							);

							const llvm::FunctionCallee fdecl
							    = module->getOrInsertFunction(name, func_type);
							return builder.CreateCall(fdecl, { argument });
						}
						variant_default {
							CORE_PANIC("Unsupported cast from float-layout to target layout");
						}
					}
				}

				variant_case_novalue(tsl::PointerTypeLayout) {
					variant_match(target_layout->getVariant()) {
						variant_case_novalue(tsl::IntegralTypeLayout) {
							// ================== Pointer -> Int  ==================
							constexpr auto PTR_BITS
							    = static_cast<unsigned>(static_cast<usize>(tsl::POINTER_SIZE));
							const auto ptr_int_ty
							    = llvm::Type::getIntNTy(builder.getContext(), PTR_BITS);
							const auto int_from_ptr = builder.CreatePtrToInt(argument, ptr_int_ty);
							return builder.CreateIntCast(int_from_ptr, llvm_dst_ty, false);
						}
						variant_case_novalue(tsl::PointerTypeLayout) {
							// =================== Pointer -> Pointer ==================
							return builder.CreateBitCast(argument, llvm_dst_ty);
						}
						variant_case_novalue(tsl::FloatTypeLayout) {
							// ================== Pointer -> Float ==================
							constexpr auto PTR_BITS
							    = static_cast<unsigned>(static_cast<usize>(tsl::POINTER_SIZE));
							const auto ptr_int_ty
							    = llvm::Type::getIntNTy(builder.getContext(), PTR_BITS);
							const auto int_from_ptr = builder.CreatePtrToInt(argument, ptr_int_ty);
							return builder.CreateUIToFP(int_from_ptr, llvm_dst_ty);
						}
						variant_default {
							CORE_PANIC("Unsupported cast from pointer-layout to target layout");
						}
					}
				}
				// For other layouts (variant, class, tuple, etc.) fallback to symbol-kind
				// based panic
				variant_default { CORE_PANIC("Unsupported cast source layout in LLVM lowering"); }
			}
			CORE_UNREACHABLE();
		}

		llvm::Value* lowerCallCAbiInstruction(
			const lir::Instruction&  lir_instruction,
			llvm::IRBuilder<>&       builder,
			const lir::LIRAbi::CAbi& c_abi
		) {
			namespace cc = abi::calling_conv;

			const auto function_literal
			    = lir_instruction.arguments.at(0).get<lir::FunctionLiteral>();

			auto&                   ctx         = builder.getContext();
			const llvm::DataLayout& data_layout = module->getDataLayout();
			TemporaryLifetimes      temporaries(*this, builder);

			// Call-site parameter attributes, keyed by the LLVM argument index (which is not the
			// same as the source parameter index because an sret pointer may be prepended).
			std::vector<std::pair<u32, llvm::Attribute>> attributes;
			std::vector<llvm::Value*>                    args;

			// Reinterpret the bytes behind `src_value` as `desired_type`:
			// Accept the `src_value` and `src_type` and get the value of a `desired_type`
			// that is mem-copied under the hood.
			auto copy_value_to_type = [&](llvm::Value* src_val,
			                              llvm::Type*  src_type,
			                              llvm::Type*  desired_type) -> llvm::Value* {
				// Coercion storage is only needed until the reinterpreted value is loaded.
				TemporaryLifetimes coercion_temporaries(*this, builder);
				auto*              alloca_src
				    = coercion_temporaries.createEntryAlloca(src_type, "tmp_coerce_src");
				builder.CreateStore(src_val, alloca_src);
				auto* dst = coercion_temporaries.createEntryAlloca(desired_type, "tmp_reinterpret");

				const auto copy_size = std::min(
					data_layout.getTypeAllocSize(src_type),
					data_layout.getTypeAllocSize(desired_type)
				);
				const auto src_align = data_layout.getABITypeAlign(src_type);
				const auto dst_align = data_layout.getABITypeAlign(desired_type);
				builder.CreateMemCpy(dst, dst_align, alloca_src, src_align, copy_size);
				auto* result = builder.CreateLoad(desired_type, dst);
				coercion_temporaries.end();
				return result;
			};

			auto& return_info_opt = c_abi.function_info.return_info;

			// The LLVM type of the original (un-coerced) return value.
			llvm::Type* return_original_type = nullptr;
			if (return_info_opt)
				return_original_type = abiTypeToLLVMType(ctx, *return_info_opt->original_type);
			else
				return_original_type = llvm::Type::getVoidTy(ctx);

			// Destination for the returned value when it is returned indirectly (sret).
			llvm::Value* sret_destination = nullptr;

			if (return_info_opt && return_info_opt->passed_as_param) {
				CORE_ASSERT(
					return_info_opt->info.getKind<cc::ArgInfo::ByPointer>().has_value(),
					"When passing as param expected calling conv info is ByPointer"
				);
				// When the result is used, let the callee construct it directly in the LIR output.
				// A discarded result still needs valid storage for the ABI's hidden pointer.
				if (lir_instruction.output.has_value()) {
					// The callee writes through this pointer, so the output place must be exactly
					// as large as the type the ABI declares for the hidden parameter.
					[[maybe_unused]] llvm::Type* output_type
					    = typeFromLayout(module, lir_instruction.output.value().layout);
					CORE_ASSERT(
						data_layout.getTypeAllocSize(output_type)
					        == data_layout.getTypeAllocSize(return_original_type),
						"sret destination size mismatch"
					);
					sret_destination
					    = gepPointerFromLIRPlace(lir_instruction.output.value(), builder);
				} else {
					sret_destination
					    = temporaries.createEntryAlloca(return_original_type, "discarded_sret");
				}
				attributes.emplace_back(
					u32(args.size()),
					llvm::Attribute::getWithStructRetType(ctx, return_original_type)
				);
				args.push_back(sret_destination);
			}

			for (usize i{ 0 }; i < function_literal.parameter_layouts->size(); i++) {
				auto& lir_arg  = lir_instruction.arguments.at(i + 1);
				auto& abi_info = c_abi.function_info.param_info.at(i);

				llvm::Type* original_type = abiTypeToLLVMType(ctx, *abi_info.original_type);

				variant_match(abi_info.info.kind) {
					variant_case(cc::ArgInfo::ByValue, data) {
						llvm::Type* coerce_type = abiTypeToLLVMType(ctx, data.coerce_to_type);

						if (data.sign_ext)
							attributes.emplace_back(
								u32(args.size()), llvm::Attribute::get(ctx, llvm::Attribute::SExt)
							);
						if (data.zero_ext)
							attributes.emplace_back(
								u32(args.size()), llvm::Attribute::get(ctx, llvm::Attribute::ZExt)
							);

						if (coerce_type == original_type) {
							// No coercion needed – pass the value directly.
							args.push_back(loadLIRValue(lir_arg, builder));
						} else {
							// Coerce by reinterpreting the bytes: store the original value into a
							// temporary, then load it back with the coerced type.
							auto value = loadLIRValue(lir_arg, builder);
							args.push_back(copy_value_to_type(value, original_type, coerce_type));
						}
					}
					variant_case(cc::ArgInfo::ByPointer, data) {
						// Pass a pointer to the argument's storage.
						llvm::Value* ptr = nullptr;
						if (data.by_val) {
							ptr = loadLIRValueToPointer(lir_arg, builder, Ref(&temporaries));
							attributes.emplace_back(
								u32(args.size()),
								llvm::Attribute::getWithByValType(ctx, original_type)
							);
						} else {
							// If not passing by_val, but passing only by pointer,
							// to ensure that the called function can't write to the
							// original places we load it to the copy.
							ptr = loadLIRValueToPointerCopy(lir_arg, builder, temporaries);
						}
						args.push_back(ptr);
					}
				}
			}

			auto callee = getOrInsertFunctionPrototypeFromLiteral(module, function_literal);

			llvm::CallInst* call_instruction = builder.CreateCall(callee, args);

			// Apply the collected call-site parameter attributes.
			for (const auto& [idx, attr]: attributes) call_instruction->addParamAttr(idx, attr);
			// Argument copies and discarded sret storage are no longer used.
			temporaries.end();

			// Nothing more to do if the call produces no result.
			if (not lir_instruction.output.has_value()) return call_instruction;

			// Reconstruct and return the original-typed return value (the caller stores it).
			llvm::Value* result_value = nullptr;

			if (return_info_opt && return_info_opt->passed_as_param) {
				// The result is already in `lir_instruction.output`.
				return nullptr;
			} else if (return_info_opt) {
				variant_match(return_info_opt->info.kind) {
					variant_case(cc::ArgInfo::ByValue, data) {
						if (data.sign_ext)
							call_instruction->addRetAttr(
								llvm::Attribute::get(ctx, llvm::Attribute::SExt)
							);
						if (data.zero_ext)
							call_instruction->addRetAttr(
								llvm::Attribute::get(ctx, llvm::Attribute::ZExt)
							);

						llvm::Type* coerce_type = abiTypeToLLVMType(ctx, data.coerce_to_type);
						if (coerce_type == return_original_type) {
							result_value = call_instruction;
						} else {
							result_value = copy_value_to_type(
								call_instruction, coerce_type, return_original_type
							);
						}
					}
					variant_case(cc::ArgInfo::ByPointer, data) {
						// This ABI is probably not used anywhere, as it means the callee allocates
						// a pointer and return the pointer.
						result_value = builder.CreateLoad(return_original_type, call_instruction);
					}
				}
			}

			return result_value;
		}

		/**
		 * @brief Lowers a `Call` instruction to an `llvm::CallInst`.
		 *
		 * Loads the argument values, resolves the callee prototype, performs the C ABI argument
		 * marshalling and emits the call with
		 * its matching call-site attributes or replaces call with a builtin.
		 * Storing the result (if any) is left to the caller.
		 *
		 * @param lir_instruction The `Call` instruction (first argument is the callee).
		 * @param builder The IRBuilder positioned at the call site.
		 * @return The call value for a direct result, or null when an indirect result was written
		 * directly to the LIR output through `sret`.
		 */
		llvm::Value* lowerCallInstruction(
			const lir::Instruction& lir_instruction, llvm::IRBuilder<>& builder
		) {
			const auto function_literal
			    = lir_instruction.arguments.at(0).get<lir::FunctionLiteral>();

			if (auto c_abi = std::get_if<lir::LIRAbi::CAbi>(&function_literal.abi.value))
				return lowerCallCAbiInstruction(lir_instruction, builder, *c_abi);

			// Here and below is the Default abi handling
			CORE_ASSERT(
				v_matches(function_literal.abi.value, lir::LIRAbi::DefaultAbi),
				"Non default abi lowering."
			);

			return lowerDefaultAbiCall(
				lir_instruction,
				builder,
				*function_literal.parameter_layouts,
				function_literal.return_type_layout,
				[&](const LoweredDefaultAbiSignature&) {
					return getOrInsertFunctionPrototypeFromLiteral(module, function_literal);
				}
			);
		}

		/**
		 * @brief Lowers a LIR `IndirectCall` instruction, a call through a function pointer stored
		 * in the first argument, using the default ABI.
		 * @return The call value for a direct result, or null when an indirect result was written
		 * directly to the LIR output through `sret`.
		 */
		llvm::Value* lowerIndirectCallInstruction(
			const lir::Instruction& lir_instruction, llvm::IRBuilder<>& builder
		) {
			const auto& call_params
			    = std::get<lir::IndirectCallParameters>(lir_instruction.extra_params);

			return lowerDefaultAbiCall(
				lir_instruction,
				builder,
				*call_params.parameter_layouts,
				call_params.return_type_layout,
				[&](const LoweredDefaultAbiSignature& signature) {
					return llvm::FunctionCallee(
						signature.type, loadLIRValue(lir_instruction.arguments.at(0), builder)
					);
				}
			);
		}

		/**
		 * @brief Lowers a call with the default ABI. The first argument of @p lir_instruction is
		 * the callee, the rest are the arguments matching @p parameter_layouts.
		 * @param get_callee Produces the called function for the lowered signature, it is invoked
		 * after the arguments are lowered.
		 * @return The call value for a direct result, or null when an indirect result was written
		 * directly to the LIR output through `sret`.
		 */
		template<std::invocable<const LoweredDefaultAbiSignature&> CalleeGetter>
		llvm::Value* lowerDefaultAbiCall(
			const lir::Instruction&                   lir_instruction,
			llvm::IRBuilder<>&                        builder,
			const std::vector<CRef<tsl::TypeLayout>>& parameter_layouts,
			CRef<tsl::TypeLayout>                     return_type_layout,
			CalleeGetter                              get_callee
		) {
			auto signature
			    = lowerDefaultAbiSignature(module, parameter_layouts, return_type_layout);

			TemporaryLifetimes temporaries(*this, builder);

			std::vector<llvm::Value*> args;
			args.reserve(parameter_layouts.size() + (signature.return_indirect ? 1 : 0));

			if (signature.return_indirect) {
				if (lir_instruction.output.has_value()) {
					// The callee writes through this pointer, so the output place must be exactly
					// as large as the return type it constructs.
					[[maybe_unused]] const auto& data_layout = module->getDataLayout();
					[[maybe_unused]] llvm::Type* output_type
					    = typeFromLayout(module, lir_instruction.output.value().layout);
					[[maybe_unused]] llvm::Type* return_type
					    = typeFromLayout(module, return_type_layout);
					CORE_ASSERT(
						data_layout.getTypeAllocSize(output_type)
					        == data_layout.getTypeAllocSize(return_type),
						"sret destination size mismatch"
					);
					args.push_back(gepPointerFromLIRPlace(lir_instruction.output.value(), builder));
				} else {
					args.push_back(
						temporaries.createAllocaForLayout(return_type_layout, "discarded_sret")
					);
				}
			}

			for (usize i = 0; i < parameter_layouts.size(); ++i) {
				const auto& argument = lir_instruction.arguments.at(i + 1);
				if (signature.parameter_is_indirect.at(i))
					args.push_back(loadLIRValueToPointerCopy(argument, builder, temporaries));
				else
					args.push_back(loadLIRValue(argument, builder));
			}

			llvm::FunctionCallee callee = get_callee(signature);

			llvm::CallInst* call_instruction = builder.CreateCall(callee, args);
			for (const auto& [idx, attr]: signature.attributes)
				call_instruction->addParamAttr(idx, attr);
			temporaries.end();

			if (signature.return_indirect) return nullptr;

			if (not lir_instruction.output.has_value()) {
				CORE_ASSERT(
					callee.getFunctionType()->getReturnType()->isVoidTy(),
					"call to non void function without output "
					"– this may be valid, feel free "
					"to remove assertion if the compiler internals change."
				);
			}

			return call_instruction;
		}

#define LIR_2_LLVM_BINARY_OPERATION_CASE(op)                                       \
	{                                                                              \
		const auto lhs   = loadLIRValue(lir_instruction.arguments.at(0), builder); \
		const auto rhs   = loadLIRValue(lir_instruction.arguments.at(1), builder); \
		const auto value = builder.Create##op(lhs, rhs);                           \
		storeOutput(lir_instruction.output.value(), value, builder);               \
		break;                                                                     \
	}
#define LIR_2_LLVM_UNARY_OPERATION_CASE(op)                                           \
	{                                                                                 \
		const auto argument = loadLIRValue(lir_instruction.arguments.at(0), builder); \
		const auto value    = builder.Create##op(argument);                           \
		storeOutput(lir_instruction.output.value(), value, builder);                  \
		break;                                                                        \
	}

		/**
		 * @brief Lowers LIRInstruction to LLVM instructions and appends them
		 * to the end of the block given by @p builder.
		 */
		void lirInstruction2LLVM(
			const lir::Instruction& lir_instruction, llvm::IRBuilder<>& builder
		) {
			using enum lir::Operation;
			switch (lir_instruction.operation) {
			case ReturnVoid: {
				builder.CreateRetVoid();
				break;
			}
			case ReturnValue: {
				if (default_return_indirect) {
					const auto& source = lir_instruction.arguments.at(0);
					copyLIRValueToPointer(
						source, default_sret_pointer, lir_function->return_type_layout, builder
					);
					builder.CreateRetVoid();
				} else {
					builder.CreateRet(loadLIRValue(lir_instruction.arguments.at(0), builder));
				}
				break;
			}
			case Unreachable: {
				builder.CreateUnreachable();
				break;
			}
			case Jump: {
				builder.CreateBr(
					block_mapping[lir_instruction.arguments.at(0).get<lir::BlockRef>()].get()
				);
				break;
			}
			case Branch: {
				// here for lir locals we need more stuff:
				const auto cond = loadLIRValue(lir_instruction.arguments.at(0), builder);
				const auto true_block
				    = block_mapping[lir_instruction.arguments.at(1).get<lir::BlockRef>()];
				const auto false_block
				    = block_mapping[lir_instruction.arguments.at(2).get<lir::BlockRef>()];
				builder.CreateCondBr(cond, true_block.get(), false_block.get());
				break;
			}
			case Assign: {
				const auto& source = lir_instruction.arguments.at(0);
				const auto& output = lir_instruction.output.value();

				llvm::Value* output_ptr = gepPointerFromLIRPlace(output, builder);

				copyLIRValueToPointer(source, output_ptr, output.layout, builder);

				break;
			}
			case AddressOf: {
				const auto& src_place
				    = std::get<lir::LIRPlace>(lir_instruction.arguments.at(0).getVariant());
				llvm::Value* address = gepPointerFromLIRPlace(src_place, builder);
				storeOutput(lir_instruction.output.value(), address, builder);
				break;
			}
			case ZeroInitialize: {
				const auto&  output = lir_instruction.output.value();
				llvm::Value* ptr    = gepPointerFromLIRPlace(output, builder);
				llvm::Type*  type   = typeFromLayout(module, output.layout);

				if (type->isAggregateType()) {
					const llvm::DataLayout& data_layout = module->getDataLayout();
					builder.CreateMemSet(
						ptr,
						builder.getInt8(0),
						data_layout.getTypeAllocSize(type).getFixedValue(),
						alignmentFromLayout(module, output.layout)
					);
				} else {
					builder.CreateStore(llvm::Constant::getNullValue(type), ptr);
				}
				break;
			}
			case VariantConstruct: {
				const auto& params = std::get<lir::VariantParameters>(lir_instruction.extra_params);
				const auto& variant_layout
				    = std::get<tsl::VariantTypeLayout>(params.variant_layout->getVariant());

				llvm::Value* variant_ptr
				    = gepPointerFromLIRPlace(lir_instruction.output.value(), builder);

				// The tag lives at offset 0 and uses the width specified by the variant layout.
				llvm::IntegerType* tag_type = variantTagType(builder.getContext(), variant_layout);
				builder.CreateStore(
					llvm::ConstantInt::get(tag_type, params.alternative_index + 1), variant_ptr
				);

				// An alternative whose payload carries no information (e.g. `()`) has no value to
				// store, so the tag alone identifies it.
				if (not lir_instruction.arguments.empty()) {
					llvm::Value* data_ptr = builder.CreateConstInBoundsGEP1_64(
						builder.getInt8Ty(),
						variant_ptr,
						variant_layout.getDataOffset().asInt(),
						"variant_data"
					);

					const auto& payload_source = lir_instruction.arguments.at(0);
					copyLIRValueToPointer(
						payload_source, data_ptr, params.alternative_layout, builder
					);
				}
				break;
			}
			case VariantTryProject: {
				const auto& params = std::get<lir::VariantParameters>(lir_instruction.extra_params);
				const auto& variant_layout
				    = std::get<tsl::VariantTypeLayout>(params.variant_layout->getVariant());

				// The argument is a reference to the variant, so the pointer is the value held
				// in the place rather than the place's own address.
				llvm::Value* variant_ptr = loadLIRValue(lir_instruction.arguments.at(0), builder);

				llvm::IntegerType* tag_type = variantTagType(builder.getContext(), variant_layout);
				llvm::Value*       tag = builder.CreateLoad(tag_type, variant_ptr, "variant_tag");
				llvm::Value*       tag_matches = builder.CreateICmpEQ(
					tag,
					llvm::ConstantInt::get(tag_type, params.alternative_index + 1),
					"tag_matches"
				);
				llvm::Value* data_ptr = builder.CreateConstInBoundsGEP1_64(
					builder.getInt8Ty(),
					variant_ptr,
					variant_layout.getDataOffset().asInt(),
					"variant_data"
				);
				llvm::Value* result = builder.CreateSelect(
					tag_matches,
					data_ptr,
					llvm::ConstantPointerNull::get(builder.getPtrTy()),
					"variant_proj"
				);
				storeOutput(lir_instruction.output.value(), result, builder);
				break;
			}
			case BranchIfNull: {
				const auto pointer = loadLIRValue(lir_instruction.arguments.at(0), builder);
				const auto null_block
				    = block_mapping[lir_instruction.arguments.at(1).get<lir::BlockRef>()];
				const auto not_null_block
				    = block_mapping[lir_instruction.arguments.at(2).get<lir::BlockRef>()];

				llvm::Value* is_null = builder.CreateICmpEQ(
					pointer, llvm::ConstantPointerNull::get(builder.getPtrTy()), "is_null"
				);
				builder.CreateCondBr(is_null, null_block.get(), not_null_block.get());
				break;
			}
			/// Integer arithmetic ///
			case IntegerAdd:
				LIR_2_LLVM_BINARY_OPERATION_CASE(Add)
			case IntegerSub:
				LIR_2_LLVM_BINARY_OPERATION_CASE(Sub)
			case IntegerMul:
				LIR_2_LLVM_BINARY_OPERATION_CASE(Mul)
			case IntegerUDiv:
				LIR_2_LLVM_BINARY_OPERATION_CASE(UDiv)
			case IntegerSDiv:
				LIR_2_LLVM_BINARY_OPERATION_CASE(SDiv)
			case IntegerUMod:
				LIR_2_LLVM_BINARY_OPERATION_CASE(URem)
			case IntegerSMod:
				LIR_2_LLVM_BINARY_OPERATION_CASE(SRem)
			case IntegerNeg:
				LIR_2_LLVM_UNARY_OPERATION_CASE(Neg)

			/// Floatin point arithmetic ///
			case FloatAdd:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FAdd)
			case FloatSub:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FSub)
			case FloatMul:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FMul)
			case FloatDiv:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FDiv)
			case FloatNeg:
				LIR_2_LLVM_UNARY_OPERATION_CASE(FNeg)

			/// Integer comparisons ///
			case IntegerULt:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpULT)
			case IntegerSLt:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpSLT)
			case IntegerULteq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpULE)
			case IntegerSLteq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpSLE)
			case IntegerUGt:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpUGT)
			case IntegerSGt:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpSGT)
			case IntegerUGteq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpUGE)
			case IntegerSGteq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpSGE)
			case IntegerEq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpEQ)
			case IntegerNeq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(ICmpNE)

			/// Floating point comparisons ///
			// @note: All comparisons but `!=` use Oxx ("ordered"): they are false if any operand
			// is NaN. `!=` uses UNE ("unordered"): it is true if any operand is NaN, so `a != b`
			// is always `not (a == b)`, as in IEEE 754 and the DVM.
			case FloatLt:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FCmpOLT)
			case FloatGt:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FCmpOGT)
			case FloatLteq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FCmpOLE)
			case FloatGteq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FCmpOGE)
			case FloatEq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FCmpOEQ)
			case FloatNeq:
				LIR_2_LLVM_BINARY_OPERATION_CASE(FCmpUNE)

			/// Logic ///
			case BooleanAnd:
				LIR_2_LLVM_BINARY_OPERATION_CASE(LogicalAnd)
			case BooleanOr:
				LIR_2_LLVM_BINARY_OPERATION_CASE(LogicalOr)
			case BooleanNot:
				LIR_2_LLVM_UNARY_OPERATION_CASE(Not)
			/// Integer bitwise operations ///
			case IntegerBitAnd:
				LIR_2_LLVM_BINARY_OPERATION_CASE(And)
			case IntegerBitOr:
				LIR_2_LLVM_BINARY_OPERATION_CASE(Or)
			case IntegerBitXor:
				LIR_2_LLVM_BINARY_OPERATION_CASE(Xor)
			case IntegerShl:
				LIR_2_LLVM_BINARY_OPERATION_CASE(Shl)
			case IntegerUShr:
				LIR_2_LLVM_BINARY_OPERATION_CASE(LShr)
			case IntegerSShr:
				LIR_2_LLVM_BINARY_OPERATION_CASE(AShr)
			case IntegerBitNot:
				LIR_2_LLVM_UNARY_OPERATION_CASE(Not)
			case Cast: {
				const auto argument = loadLIRValue(lir_instruction.arguments.at(0), builder);
				const auto output   = lir_instruction.output.value();

				// get cast parameters:
				const auto cast_params
				    = std::get_if<lir::CastParameters>(&lir_instruction.extra_params);

				CORE_ASSERT(cast_params != nullptr, "Cast instruction without parameters");

				const auto value = castOperation(argument, builder, *cast_params);

				storeOutput(output, value, builder);
				break;
			}
			case Call: {
				CORE_ASSERT(lir_instruction.arguments.size() > 0, "call instruction without callee");

				llvm::Value* call_value = lowerCallInstruction(lir_instruction, builder);

				if (lir_instruction.output.has_value() && call_value != nullptr)
					storeOutput(lir_instruction.output.value(), call_value, builder);

				break;
			}
			case IndirectCall: {
				CORE_ASSERT(lir_instruction.arguments.size() > 0, "call instruction without callee");

				llvm::Value* call_value = lowerIndirectCallInstruction(lir_instruction, builder);

				if (lir_instruction.output.has_value() && call_value != nullptr)
					storeOutput(lir_instruction.output.value(), call_value, builder);

				break;
			}
			case Nop:
				// No instruction to generate, just skip.
				break;
			default:
				CORE_DEV_LOG(
					Backend,
					"Unknown LIR operation in LLVM backend, skipping: ",
					base::enumToStr(lir_instruction.operation),
					"\n"
				);
			}
		}

	public:
		/**
		 * @brief lowers LIRFunction to LLVM Function and adds
		 * it to the llvm module.
		 *
		 * @return llvm::Function*
		 */
		llvm::Function* createFunction() {
			if (v_matches(lir_function->abi.value, lir::LIRAbi::DefaultAbi)) {
				auto signature = lowerDefaultAbiSignature(
					module, lir_function->parameter_layouts, lir_function->return_type_layout
				);
				default_return_indirect       = signature.return_indirect;
				default_parameter_is_indirect = std::move(signature.parameter_is_indirect);
			}

			const Ref fun = llvm::cast<llvm::Function>(
				getOrInsertFunctionPrototypeFromLIRFunction(module, *lir_function).getCallee()
			);
			CORE_ASSERT(fun->isDeclaration(), "function is not a declaration");

			generateMainBlocksAndLocals(fun.get());

			for (auto& block: lir_function->block_order) {
				auto            llvm_block = block_mapping[block];
				llvm::IRBuilder builder(llvm_block.get());
				for (const auto& instruction: block->instructions)
					lirInstruction2LLVM(instruction, builder);
				lirInstruction2LLVM(block->terminator, builder);
			}

			return fun.get();
		}
	};

	Box<ModuleImpl> initModuleImpl(const base::StrID module_id) {
		init();
		llvm::LLVMContext& context = getLLVMContext();

		Box<llvm::Module> llvm_module = makeBox<llvm::Module>(module_id.str(), context);
		return makeBox<ModuleImpl>(std::move(llvm_module));
	}

	Box<ModuleImpl> parseIRCodeToModuleImpl(const std::string_view llvm_ir_code) {
		init();
		const auto memory_buffer = llvm::MemoryBuffer::getMemBuffer(llvm::StringRef(llvm_ir_code));
		if (!memory_buffer) CORE_PANIC("failed to create memory buffer");
		llvm::SMDiagnostic error;
		auto               m = llvm::parseIR(*memory_buffer.get(), error, getLLVMContext());
		if (!m) {
			std::string              error_message;
			llvm::raw_string_ostream error_stream(error_message);
			error.print("LLVM IR parsing error", error_stream);
			CORE_PANIC(error_message);
		}

		auto llvm_module = Box<llvm::Module>::fromPointer(m.release());
		return makeBox<ModuleImpl>(std::move(llvm_module));
	}

	Box<ModuleImpl> parseLLVMBCToModuleImpl(const std::span<unsigned char> llvm_bc_data) {
		init();
		// Wrap the array in a MemoryBuffer
		auto buffer = llvm::MemoryBuffer::getMemBuffer(
			llvm::StringRef(reinterpret_cast<const char*>(llvm_bc_data.data()), llvm_bc_data.size()),
			/*BufferName=*/"",
			/*RequiresNullTerminator=*/false  // Maybe unnecessary, but BC files may not end with null
		);

		// Parse the bitcode.
		llvm::Expected<std::unique_ptr<llvm::Module>> mod_or_err
		    = llvm::parseBitcodeFile(buffer->getMemBufferRef(), getLLVMContext());

		if (!mod_or_err)
			CORE_PANIC("Error parsing bitcode: ", llvm::toString(mod_or_err.takeError()));

		// If bitcode was parsed successfully, wrap the module in ModuleImpl and return it.
		auto result
		    = makeBox<ModuleImpl>(Box<llvm::Module>::fromPointer(std::move(*mod_or_err).release()));
		return result;
	}

	namespace {
		llvm::Function* addFunctionToModuleInternal(
			query::Context& ctx, const Ref<ModuleImpl> module, const CRef<lir::Function> lir_function
		) {
			LIRFunction2LLVM lir2llvm{ ctx, lir_function, module->module.refMut() };
			return lir2llvm.createFunction();
		}
	}

	namespace {
		struct GuardedBody final {
			llvm::BasicBlock* entry;
			llvm::BasicBlock* body;
			llvm::BasicBlock* exit;
		};

		GuardedBody splitAfterEntryBlock(
			const llvm::Module& module, const lir::Function& lir_function
		) {
			auto* fun = module.getFunction(lir_function.mangled_name.strView());
			CORE_ASSERT(fun != nullptr && not fun->isDeclaration(), "Function is not defined");

			// Stack allocations block, at the end jumps to the entry logic block.
			auto& entry = fun->getEntryBlock();
			auto* body  = entry.splitBasicBlock(entry.getTerminator(), "guarded_body");
			auto* exit  = llvm::BasicBlock::Create(fun->getContext(), "guard_exit", fun);
			llvm::IRBuilder<>(exit).CreateRetVoid();

			entry.getTerminator()->eraseFromParent();
			return { .entry = &entry, .body = body, .exit = exit };
		}
	}

	void addFunctionToModuleImpl(
		query::Context& ctx, const Ref<ModuleImpl> module, const CRef<lir::Function> lir_function
	) {
		if (lir_function->ignore_on_llvm) return;
		addFunctionToModuleInternal(ctx, module, lir_function);
	}

	void addFunctionToModuleCtorsImpl(
		query::Context& ctx, const Ref<ModuleImpl> module, const CRef<lir::Function> lir_function
	) {
		const auto fun = addFunctionToModuleInternal(ctx, module, lir_function);
		// 65535 is the default priority for global constructors in LLVM.
		// There is also a 4-parameter Constant* Data = nullptr, which is the pointer to the
		// global variable associated with the constructor. However, the problem is that the
		// order of functions with the same priority is not defined. Therefore, we generally
		// create one global constructor that calls the constructor of each variable in the
		// module.
		llvm::appendToGlobalCtors(*module->module.refMut(), fun, 65'535);
	}

	void addFunctionToModuleDtorsImpl(
		query::Context& ctx, const Ref<ModuleImpl> module, const CRef<lir::Function> lir_function
	) {
		const auto fun = addFunctionToModuleInternal(ctx, module, lir_function);
		llvm::appendToGlobalDtors(*module->module.refMut(), fun, 65'535);
	}

	void addGlobalDeclarationToModuleImpl(
		const Ref<ModuleImpl> module, const lir::LIRGlobalData& lir_global
	) {
		addGlobalVariable(module->module.refMut(), lir_global);
	}

	void guardReplicatedGlobalCtorDtorImpl(
		const Ref<ModuleImpl> module, const lir::LIRGlobalData& lir_global
	) {
		CORE_ASSERT(lir_global.global.link_once, "Only replicated globals need a guard");

		auto&      llvm_module  = *module->module.refMut();
		auto*      counter_type = llvm::Type::getInt32Ty(llvm_module.getContext());
		const auto counter_name
		    = base::strConcat(lir_global.global.mangled_name.strView(), "$init_count");
		llvm_module.getOrInsertGlobal(counter_name, counter_type);
		auto* counter = llvm_module.getNamedGlobal(counter_name);
		counter->setLinkage(llvm::GlobalValue::LinkOnceODRLinkage);
		counter->setInitializer(llvm::ConstantInt::get(counter_type, 0));

		const auto ctor_dtor_pair = lir_global.getCtorDtorPair();
		if_opt_some(ctor_dtor_pair.global_ctor, ctor) {
			const auto        guard = splitAfterEntryBlock(llvm_module, *ctor);
			llvm::IRBuilder<> builder(guard.entry);

			auto* count = builder.CreateLoad(counter_type, counter);
			builder.CreateStore(builder.CreateAdd(count, builder.getInt32(1)), counter);
			builder.CreateCondBr(builder.CreateIsNull(count), guard.body, guard.exit);
		}
		if_opt_some(ctor_dtor_pair.global_dtor, dtor) {
			const auto        guard = splitAfterEntryBlock(llvm_module, *dtor);
			llvm::IRBuilder<> builder(guard.entry);

			auto* count
			    = builder.CreateSub(builder.CreateLoad(counter_type, counter), builder.getInt32(1));
			builder.CreateStore(count, counter);
			builder.CreateCondBr(builder.CreateIsNull(count), guard.body, guard.exit);
		}
	}

	void setGlobalConstantInitializerImpl(
		Ref<ModuleImpl> module, base::StrID mangled_name, const ctv::CompileTimeValue& constant_value
	) {
		const Ref<llvm::GlobalVariable> global
		    = module->module->getNamedGlobal(mangled_name.strView());

		global->setInitializer(
			ctvToLLVMConstant(constant_value, global->getValueType(), module->module.refMut())
		);
	}
}
