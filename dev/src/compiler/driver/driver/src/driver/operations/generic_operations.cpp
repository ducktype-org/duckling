// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file generic_operations.cpp
 * \parallel Must be thread-safe. Concurrent builds of the same module/package can collide on paths.
 */

#include "generic_operations.hpp"

#include <concurrent/base/collections/hash_map.hpp>
#include <debug_info/debug_info_io.hpp>
#include <driver/debug_info/debug_info.hpp>
#include <driver/module_flags/module_flags.hpp>
#include <driver/options.hpp>
#include <driver/repl_utils/repl_dvm_helpers.hpp>
#include <driver/repl_utils/repl_statement_helpers.hpp>
#include <driver/repl_utils/script_helpers.hpp>
#include <driver/task/task.hpp>
#include <driver_private/backend_operations/compile_dvm.hpp>
#include <driver_private/backend_operations/compile_llvm.hpp>
#include <driver_private/dbc_linking.hpp>
#include <driver_private/debug_artifacts.hpp>
#include <driver_private/operations.hpp>
#include <driver_private/standard_library/standard_library.hpp>
#include <frontend/module_tree/functors.hpp>
#include <frontend/module_tree/module_id.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/module_tree/queries.hpp>
#include <frontend/pst_parser/repl_utils/statement_sources.hpp>
#include <global_state/artifacts_location.hpp>
#include <global_state/global_logger.hpp>
#include <global_state/packages.hpp>
#include <global_state/script_context.hpp>
#include <helios/hout/hout.hpp>
#include <helios/queries/queries.hpp>
#include <helios/repl_utils/script_helpers.hpp>
#include <linker/link.hpp>
#include <time_stats/time_stats.hpp>

#include <base/collections/hashmap.hpp>
#include <base/collections/maps.hpp>
#include <base/collections/optional.hpp>
#include <base/config/build_type.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/defer.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/types/ok_bad.hpp>

#include <artifacts/artifacts.hpp>
#include <filesystem/atomic_file.hpp>
#include <filesystem/file.hpp>
#include <hashing/component_hash.hpp>
#include <logger/file_failures.hpp>
#include <logger/logger.hpp>
#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/entry/with_context_do.hpp>
#include <query_framework/standard_query/query_artifacts_macros.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <string_id/string_id.hpp>

#include <vm/api/vm.hpp>
#include <vm/bytecode/serializer/serializer.hpp>
#include <vm/bytecode/validator/errors.hpp>
#include <vm/bytecode/validator/valid_program.hpp>
#include <vm/core/vmvalue/ivmvalue.hpp>
#include <vm/loader/loader.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace compiler::driver {
	base::Bit256 KeyOf_CompileModule::queryUnstablePerfectHash() const {
		hashing::ComponentHash::HashAlg hasher;
		hashing::addToHash(hasher, module_id.queryUnstablePerfectHash());
		hashing::addToHash(hasher, std::to_underlying(backend_type));
		hashing::addToHash(hasher, build_debug_info);
		return hasher.finalize();
	}

	base::Bit256 KeyOf_CompileModule::queryStablePerfectHash() const {
		auto component_hash = compiler::frontend::ModuleTree::getPathComponentHash(module_id);
		auto partial        = component_hash.partial;
		hashing::addToHash(partial, std::to_underlying(backend_type));
		hashing::addToHash(partial, build_debug_info);
		return partial.finalize();
	}

	namespace {
		/**
		 * @brief Reports a debug dump (`.ll`, `.opt.ll`, `.s`, `.dbc`) that could not be written.
		 * A dump is only for the user to read, so the build goes on without it.
		 */
		void reportDebugDumpFailure(const std::expected<void, std::string>& written) {
			logger::reportIfFailed(logger::FileFailure::Warning, "write a debug dump", written);
		}

		/**
		 * @brief Compiles `llvm_module` into the object file `object`, with the debug dumps the
		 * `--dump-ir` options ask for, named after `dump_stem`: the LLVM IR (`.ll`), the
		 * assembly (`.s`) and the LLVM IR after optimization (`.opt.ll`).
		 *
		 * The object file is put in place only once it is complete (see
		 * `artifacts::FileArtifact::beginWrite`).
		 *
		 * @return Nothing on success, or a message describing why the object file could not be
		 * written. A dump that cannot be written is only a warning.
		 */
		std::expected<void, std::string> compileLLVMModuleToObject(
			backend_llvm::Module&          llvm_module,
			const artifacts::FileArtifact& object,
			base::StrID                    dump_stem
		) {
			const auto dump_artifact = [&](std::string_view extension) {
				return getDebugArtifact(
					base::StrID(base::strConcat(dump_stem.strView(), extension))
				);
			};

			if (driver::dump_ir_options.dump_llvm) {
				reportDebugDumpFailure(
					dump_artifact(".ll").and_then([&](const artifacts::FileArtifact& dump) {
						return dump.write(llvm_module.dumpLLVMToString());
					})
				);
			}

			if (driver::dump_ir_options.dump_asm) {
				// A copy, since compiling the module to assembly might modify it.
				auto llvm_module_copy = llvm_module.clone();
				reportDebugDumpFailure(dump_artifact(".s").and_then(
					[&](const artifacts::FileArtifact& dump) -> std::expected<void, std::string> {
						auto assembly = dump.beginWrite();
						auto compiled = llvm_module_copy.compile(
							assembly.tempPath().getPath(),
							backend_llvm::CompilationOutputType::Assembly
						);
						if (!compiled.has_value()) {
							logger::reportIfFailed(
								logger::FileFailure::Warning,
								"remove a temporary file",
								std::move(assembly).discard()
							);
							return compiled;
						}
						return std::move(assembly).commit();
					}
				));
			}

			base::Optional<fs::AtomicFile> optimized_dump;
			if (driver::dump_ir_options.dump_llvm_opt) {
				const auto dump = dump_artifact(".opt.ll");
				if (dump.has_value())
					optimized_dump.emplace(dump->beginWrite());
				else
					reportDebugDumpFailure(std::unexpected(dump.error()));
			}

			// Puts the `.opt.ll` dump in place, or gives it up. The compilation reports a dump it
			// could not write itself, and then there is nothing to put in place.
			const auto finish_optimized_dump = [&](bool keep) {
				if_opt_some(optimized_dump, dump) {
					if (keep && dump.tempPath().entryKind() == fs::EntryKind::File)
						reportDebugDumpFailure(std::move(dump).commit());
					else
						logger::reportIfFailed(
							logger::FileFailure::Warning,
							"remove a temporary file",
							std::move(dump).discard()
						);
				}
			};

			auto output = object.beginWrite();
			{
				// compileLIRModuleToLLVM time is added on its own, but tracking time of the actual
				// compilation to object file is done here.
				time_stats::TrackCategoryTime _(time_stats::TimeCategories::BackendCompilation);
				auto                          compiled = llvm_module.compile(
					output.tempPath().getPath(),
					backend_llvm::CompilationOutputType::Object,
					optimized_dump.map([](const fs::AtomicFile& dump) {
						return dump.tempPath().getPath();
					})
				);
				if (!compiled.has_value()) {
					logger::reportIfFailed(
						logger::FileFailure::Warning,
						"remove a temporary file",
						std::move(output).discard()
					);
					finish_optimized_dump(false);
					return compiled;
				}
			}
			finish_optimized_dump(true);
			return std::move(output).commit();
		}

		/**
		 * @brief Handles the `--print-ir=dbc` and `--dump-ir=dbc` debug options for a module
		 * compiled to DVM bytecode. The dump is written to the `duck_debug_artifacts` directory.
		 */
		void checkDBCDebugPrint(const vm::code::CodeCollection& code, base::StrID stem) {
			if (driver::print_ir_options.print_dbc) vm::code::serializeCode(code, std::cout);
			if (driver::dump_ir_options.dump_dbc) {
				DebugDump dump(base::StrID(base::strConcat(stem.strView(), ".dbc")));
				vm::code::serializeCode(code, dump);
			}
		}
	}

	struct IMPLEMENT_QUERY(CompileModule, query::QResult<CompileModuleResult>) {
		QUERY_ARTIFACTS_MACROS
		QUERY_AUTO_CACHE_CREF

		// Every real backend type; the set allPossibleArtifactNames() enumerates when building the
		// deletable artifact names. Keep in sync with typeExtension() when adding a backend.
		static constexpr std::array ALL_BACKEND_TYPES{ BackendType::LLVM, BackendType::DVM };

		/**
		 * @brief Progress counter for the `[current/total]` prefix of the compilation user logs.
		 *
		 * One counter covers exactly the jobs of one compilePackages() call: reset() sets the total
		 * to the number of (module, backend) jobs about to be compiled and starts a new batch, so
		 * the current number of a job stays within the total. Lock-free apart from the per-shard
		 * locks of the ConHashMap; reset() must not run while a batch is still logging.
		 */
		struct ModuleProgress final {
			/** @brief The numbers of one module, valid only for the batch they were given in. */
			struct Slot final {
				u64 batch = 0;
				// A module built by both backends is two jobs, so it gets one number per backend.
				std::array<u64, ALL_BACKEND_TYPES.size()> numbers{};
			};

			concurrent::ConHashMap<frontend::ModuleID, Slot> slots;
			std::atomic<u64>                                 batch       = 0;
			std::atomic<u64>                                 next_number = 1;
			std::atomic<u64>                                 total       = 0;

			/** @brief Restarts the numbering for a new batch of `job_count` jobs. */
			void reset(u64 job_count) {
				total.store(job_count, std::memory_order_relaxed);
				next_number.store(1, std::memory_order_relaxed);
				batch.fetch_add(1, std::memory_order_relaxed);
			}

			/**
			 * @brief Returns the `[current/total]` prefix for a job; a job keeps its number across
			 * several log lines. The total is `?` when the job is not part of the counted batch.
			 */
			std::string prefixFor(frontend::ModuleID module_id, BackendType backend) {
				const u64 current_batch = batch.load(std::memory_order_relaxed);
				u64       number        = 0;
				slots.maybePutAndUpdate(module_id, Slot{}, [&](Ref<Slot> slot) {
					// Numbers from an earlier batch are stale: the numbering restarted since.
					if (slot->batch != current_batch) *slot = Slot{ .batch = current_batch };
					auto& job_number = slot->numbers.at(static_cast<usize>(backend));
					if (job_number == 0)
						job_number = next_number.fetch_add(1, std::memory_order_relaxed);
					number = job_number;
				});
				const u64  batch_total = total.load(std::memory_order_relaxed);
				const bool known_total = batch_total != 0 && number <= batch_total;
				return "[" + std::to_string(number) + "/"
				     + (known_total ? std::to_string(batch_total) : std::string("?")) + "]";
			}
		};

		/** @brief The progress counter shared by every CompileModule of the current batch. */
		static ModuleProgress& moduleProgress() {
			static ModuleProgress progress;
			return progress;
		}

		/**
		 * Helper function to get full module name for logging purposes.
		 */
		static std::string getModuleFullName(frontend::ModuleID module_id) {
			std::string out;
			if (getModuleRef(module_id)->getParentModule().has_value()) {
				out += getModuleFullName(
					getModuleRef(module_id)->getParentModule().value().illegalAccess().getID()
				);
				out += "/";
			}
			out += getModuleRef(module_id)->getName().strView();
			return out;
		}

		/**
		 * Helper function to log module compilation info.
		 */
		static void moduleLog(const QKey& key, std::string_view info) {
			CORE_USER_LOG(
				moduleProgress().prefixFor(key.module_id, key.backend_type),
				" ",
				" Compiling ",
				getModuleFullName(key.module_id),
				" (",
				backendTypeToStr(key.backend_type),
				")",
				": ",
				info,
				"!\n"
			);
		}

		static auto typeExtension(BackendType backend) {
			switch (backend) {
			case BackendType::LLVM:
				return ".o";
			case BackendType::DVM:
				return ".dbc";
			default:
				CORE_PANIC("bad backend type");
			}
		}

		/**
		 * @brief Every on-disk artifact name a CompileModule can produce for a given stable hash.
		 *
		 * Single source of truth for artifact naming: getModuleOutputName() may only ever produce
		 * names contained here (enforced by assert), and deleteFromDisk() removes exactly this set.
		 * Adding a backend or artifact kind here keeps write, load and delete in sync automatically.
		 */
		static std::vector<std::string> allPossibleArtifactNames(query::QueryStableHash hash) {
			const auto               stem = hash.toStringHex();
			std::vector<std::string> names;
			names.reserve(ALL_BACKEND_TYPES.size() + 1);
			for (auto backend: ALL_BACKEND_TYPES) names.push_back(stem + typeExtension(backend));
			names.push_back(stem + std::string(DEBUG_INFO_STABLE_EXTENSION));
			return names;
		}

		struct ModuleOutputNames {
			std::string                 object_file;
			base::Optional<std::string> debug_info_file;
		};

		static ModuleOutputNames getModuleOutputName(const QKey& key) {
			ModuleOutputNames names;
			const auto        hash = key.queryStablePerfectHash();
			const auto        stem = hash.toStringHex();
			names.object_file      = stem + typeExtension(key.backend_type);
			if (key.build_debug_info && key.backend_type == BackendType::DVM)
				names.debug_info_file = stem + std::string(DEBUG_INFO_STABLE_EXTENSION);

			// Enforce that every name we write is one deleteFromDisk() knows how to remove: a written
			// artifact whose name is not in the single source of truth would silently leak on disk.
			IF_BUILD_TYPE_DEV({
				const auto possible = allPossibleArtifactNames(hash);
				CORE_ASSERT(
					std::ranges::find(possible, names.object_file) != possible.end(),
					"CompileModule object artifact name is not in the deletable set"
				);
				if (names.debug_info_file.has_value())
					CORE_ASSERT(
						std::ranges::find(possible, names.debug_info_file.value()) != possible.end(),
						"CompileModule debug-info artifact name is not in the deletable set"
					);
			});

			return names;
		}

		static auto provide(query::Context& ctx, QKey key) -> PResult {
			moduleLog(key, "Recompiling");

			auto lir_data_result = compileModuleToLIRModuleData(ctx, key.module_id);
			if (lir_data_result.hasFailed()) {
				moduleLog(key, "Compilation failed");
				return query::Failed();
			}
			auto lir_data = std::move(lir_data_result).valueOrPanic();

			auto output_names         = getModuleOutputName(key);
			auto code_output_or_error = getQueryFileArtifact(base::StrID(output_names.object_file));
			if (!code_output_or_error.has_value()) {
				logger::reportFileFailure(
					logger::FileFailure::Error,
					"prepare the object file",
					code_output_or_error.error()
				);
				return query::Failed();
			}
			auto code_output = std::move(code_output_or_error).value();

			base::Optional<debug_info::DebugInfo>   debug_info_output;
			base::Optional<artifacts::FileArtifact> debug_info_artifact;

			switch (key.backend_type) {
			case BackendType::LLVM: {
				auto llvm_module = compileLIRModuleToLLVM(ctx, &lir_data);
				auto compiled
				    = compileLLVMModuleToObject(llvm_module, code_output, lir_data.module_id_human);
				if (!compiled.has_value()) {
					logger::reportFileFailure(
						logger::FileFailure::Error, "write the object file", compiled.error()
					);
					return query::Failed();
				}
				break;
			}
			case BackendType::DVM: {
				if_opt_some(output_names.debug_info_file, di_file) {
					auto di_or_error = getQueryFileArtifact(base::StrID(di_file.c_str()));
					if (!di_or_error.has_value()) {
						logger::reportFileFailure(
							logger::FileFailure::Error,
							"prepare a debug-info file",
							di_or_error.error()
						);
						return query::Failed();
					}
					debug_info_artifact.emplace(std::move(di_or_error).value());
				}

				auto serialize_to_artifact
				    = [&](artifacts::FileArtifact& art, auto& source, auto serialize_fn) {
						  std::ostringstream serialized;
						  serialize_fn(source, serialized);
						  return logger::reportIfFailed(
							  logger::FileFailure::Error,
							  "write a bytecode file",
							  art.write(serialized.view())
						  );
					  };

				auto dvm_module_data = compileLIRModuleToDVM(&lir_data, ctx, key.build_debug_info);

				checkDBCDebugPrint(dvm_module_data.code, lir_data.module_id_human);

				if (!serialize_to_artifact(
						code_output, dvm_module_data.code, vm::code::serializeCode
					))
					return query::Failed();

				if (key.build_debug_info) {
					dvm_module_data.debug_info.value().module_path = code_output.path.string();

					if (!serialize_to_artifact(
							debug_info_artifact.value(),
							dvm_module_data.debug_info.value(),
							debug_info::saveToStream
						))
						return query::Failed();

					debug_info_output = std::move(dvm_module_data.debug_info);
				}

				break;
			}
			default:
				CORE_PANIC("bad backend type");
			}

			return CompileModuleResult{ .object_art = std::move(code_output),
			                            .debug_info = std::move(debug_info_output) };
		}

		/**
		 * Load precompiled artifact from disk without performing any compilation.
		 * Returns Optional empty if the underlying file does not exist anymore.
		 */
		static auto loadFromDisk(const QKey& key) -> base::Optional<PResult> {
			auto output_name = getModuleOutputName(key);

			auto collection_or_error = getQueryArtifactsCollection();
			if (!collection_or_error.has_value()) return {};
			const auto& collection = collection_or_error.value();
			// The lookup also marks the files as used, which keeps the unused-artifact cleanup
			// (see `saveArtifacts`) from removing them.
			auto output_maybe
			    = collection->fileArtifactAtMaybe(base::StrID(output_name.object_file.c_str()));

			if (!output_maybe.has_value()) {
				moduleLog(key, "artifact not found in artifacts collection");
				return {};
			}


			CompileModuleResult result{ .object_art = output_maybe.value(), .debug_info = {} };

			if_opt_some(output_name.debug_info_file, di_file) {
				auto debug_info_maybe
				    = collection->fileArtifactAtMaybe(base::StrID(di_file.c_str()));

				if (!debug_info_maybe.has_value()) {
					moduleLog(key, "debug info artifact not found in artifacts collection");
					return {};
				}

				std::ifstream input_file(debug_info_maybe.value().path.getPath(), std::ios::binary);
				if (!input_file.is_open()) {
					moduleLog(key, "Failed to open debug info artifact file");
					return {};
				}

				auto debug_info_or_error = debug_info::loadFromStream(input_file);
				if (!debug_info_or_error.has_value()) {
					CORE_USER_LOG(
						"Failed to parse debug-info artifact: ", debug_info_or_error.error(), "\n"
					);
					return {};
				}
				result.debug_info.emplace(std::move(debug_info_or_error.value()));
			}

			moduleLog(key, "Cached, loading artifact from disk");
			return result;
		}

		/**
		 * Deletes all on-disk artifacts of a module identified by its stable key hash.
		 * The full key is not available here (invalidation and orphan cleanup only know the hash),
		 * so every possible artifact name is attempted. deleteFileArtifact() is a no-op for files
		 * that do not exist, so speculative deletes are safe.
		 */
		static auto deleteFromDisk(query::QueryStableHash hash) -> bool {
			auto collection_or_error = getQueryArtifactsCollection();
			if (!collection_or_error.has_value()) return false;
			const auto& collection = collection_or_error.value();

			CORE_DEV_LOG(
				Artifacts, "Deleting module artifacts from disk for hash: ", hash.toStringHex(), "\n"
			);

			bool deleted = false;
			for (const auto& name: allPossibleArtifactNames(hash))
				deleted |= collection->deleteFileArtifact(base::StrID(name.c_str()));
			return deleted;
		}
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(CompileModule);

	namespace {
		/**
		 * @brief Where a statement of a script starts in the script file, 1-based. Each statement
		 * is compiled from its own virtual file, so positions in it are relative to the statement.
		 */
		struct ScriptStatementStart final {
			u64 line;
			u64 column;
		};

		/// Keyed by the path of the statement's virtual file.
		using ScriptStatementStarts = base::Map<std::string, ScriptStatementStart>;

		/**
		 * @brief Moves a position in the virtual file of a script statement to the same place in
		 * the script file. Positions in any other file are returned unchanged.
		 */
		debug_info::FilePosition toScriptFilePosition(
			debug_info::FilePosition     position,
			const ScriptStatementStarts& statement_starts,
			const std::string&           script_path
		) {
			if_opt_some(statement_starts.atMaybe(position.file_path), start) {
				// Only the statement's first line is shifted right, the others start a line.
				const auto shift = [&](u64& line, u64& column) {
					if (line == 1) column += start->column - 1;
					line += start->line - 1;
				};
				shift(position.start_line, position.start_column);
				shift(position.end_line, position.end_column);
				position.file_path = script_path;
			}
			return position;
		}

		/**
		 * @brief Compiles the script of the global script context to one LIR unit, one statement
		 * at a time.
		 * @param statement_starts When given, receives where each statement starts in the script.
		 */
		std::expected<LIRUnitWithBackendName, std::string> compileScriptToLIRModuleData(
			query::Context& ctx, ScriptStatementStarts* statement_starts = nullptr
		) {
			auto&      script_context = global_state::getScriptContext();
			const auto content        = script_context.script_file.getContent();
			if (!content.has_value())
				return std::unexpected("Cannot read the script: " + content.error());
			auto script_source = content->view().stdString();
			auto split_result  = pst::splitScriptIntoStatements(script_source);
			if (!split_result.has_value())
				return std::unexpected(std::string("Script parsing failed: Parse error"));

			CORE_DEV_LOG(
				REPL, "compile_script: split into ", split_result->size(), " statement(s)\n"
			);

			LIRUnitWithBackendName merged{
				.module_id       = repl::getScriptModuleID(script_context.script_file),
				.module_id_human = repl::getScriptModuleID(script_context.script_file),
				.lir_unit        = lir::LIRUnit{},
			};

			// Track wrapper symbols to build the synthetic main that runs them in order.
			// We preserve the original statement order to match script semantics.
			std::vector<helios::SymID> wrapper_symbols;
			std::ostringstream         aggregate_mir_dump;
			std::ostringstream         aggregate_hir_dump;

			// The aggregated dumps are written once, when the script is done or fails.
			auto flush_dumps = [&] {
				if (driver::dump_ir_options.dump_hir && !aggregate_hir_dump.view().empty()) {
					DebugDump output_file(
						base::StrID(base::strConcat(merged.module_id_human.strView(), ".hir"))
					);
					output_file << aggregate_hir_dump.view();
				}
				if (driver::dump_ir_options.dump_mir && !aggregate_mir_dump.view().empty()) {
					DebugDump output_file(
						base::StrID(base::strConcat(merged.module_id_human.strView(), ".mir"))
					);
					output_file << aggregate_mir_dump.view();
				}
				if (driver::dump_ir_options.dump_lir
				    && (!merged.lir_unit.lir_functions.empty()
				        || !merged.lir_unit.lir_globals.empty())) {
					DebugDump output_file(
						base::StrID(base::strConcat(merged.module_id_human.strView(), ".lir"))
					);
					merged.debugPrint(ctx, output_file);
				}
			};
			auto fail
			    = [&](std::string message) -> std::expected<LIRUnitWithBackendName, std::string> {
				flush_dumps();
				return std::unexpected(std::move(message));
			};
			// @TODO: #4280 build the script node and its chain the same way as
			// ScriptModuleTreeBuilder::createFromScriptFile() and the REPL do.
			base::Optional<frontend::ModuleID> parent_module_id;
			u64                                statement_counter = 0;
			auto                               session_id        = repl::ReplSessionID::next();

			if (split_result->empty()) {
				// Empty input should still produce a valid synthetic script main wrapper with
				// no statement calls.
				auto empty_script_module
				    = repl::createSyntheticChainedStatementModule("", {}, 0, "script_", session_id);
				parent_module_id = empty_script_module->getModuleID();
			}

			usize search_from = 0;
			for (const auto& statement_source: *split_result) {
				auto module_ref = repl::createSyntheticChainedStatementModule(
					statement_source, parent_module_id, statement_counter, "script_", session_id
				);
				auto module_id   = module_ref->getModuleID();
				parent_module_id = module_id;

				// The statements are verbatim pieces of the script, in order.
				const auto statement_at = script_source.find(statement_source, search_from);
				if (statement_starts != nullptr && statement_at != std::string::npos) {
					search_from = statement_at + statement_source.size();

					const auto before     = std::string_view(script_source).substr(0, statement_at);
					const auto line_break = before.rfind('\n');
					const auto line_begin
					    = line_break == std::string_view::npos ? 0 : line_break + 1;
					const auto statement_file
					    = frontend::getFileRef(
							  module_ref->getMainSourceFile().illegalAccess().getID()
						)
					          ->getFileIllegalAccess();
					statement_starts->put(
						statement_file.getFilePath().string(),
						ScriptStatementStart{
							.line   = 1 + static_cast<u64>(std::ranges::count(before, '\n')),
							.column = 1 + statement_at - line_begin,
						}
					);
				}

				CORE_DEV_LOG(
					REPL,
					"compile_script: statement #",
					statement_counter + 1,
					", module #",
					module_id.queryUnstablePerfectHash().toStringHex(),
					"\n"
				);

				auto statement_info_result = repl::classifySingleStatement(ctx, module_id);
				if (!statement_info_result.has_value()) return fail(statement_info_result.error());
				auto statement_info = statement_info_result.value();
				auto module_name    = repl::getStatementModuleName(module_id, "script_module_");
				auto module_name_id = base::StrID(module_name.c_str());

				variant_match(statement_info) {
					variant_case_novalue(repl::DefinitionSingleStatementInfo) {
						CORE_DEV_LOG(REPL, "compile_script: classified as definition\n");
						auto hout_unit = repl::getDefinitionHOUTUnit(ctx, module_id);

						if (not hout_unit.has_value()) return fail(hout_unit.error());
						auto lir_result = compileHOUTUnitToLIRModuleData(
							ctx,
							*hout_unit.value(),
							module_name_id,
							module_name_id,
							false,
							&aggregate_mir_dump,
							&aggregate_hir_dump
						);
						if (lir_result.hasFailed())
							return fail("Failed to compile definition statement to LIR");
						repl::appendScriptLIRModuleData(merged, lir_result.valueOrPanic());
					}
					variant_case_novalue(
						repl::ExpressionSingleStatementInfo, repl::InstructionSingleStatementInfo
					) {
						CORE_DEV_LOG(REPL, "compile_script: classified as executable statement\n");
						auto wrapper_result = repl::buildStatementWrapper(
							ctx, statement_info_result.value(), statement_counter
						);
						if (!wrapper_result.has_value()) return fail(wrapper_result.error());

						wrapper_symbols.push_back(
							wrapper_result->wrapper_function.declaration->original_symbol
						);

						auto hout_unit_result
						    = repl::makeExecutableHOUTUnit(ctx, wrapper_result->wrapper_function);
						if (not hout_unit_result.has_value()) return fail(hout_unit_result.error());

						auto lir_result = compileHOUTUnitToLIRModuleData(
							ctx,
							std::move(hout_unit_result).value(),
							module_name_id,
							module_name_id,
							false,
							&aggregate_mir_dump,
							&aggregate_hir_dump
						);
						if (lir_result.hasFailed())
							return fail("Failed to compile executable statement to LIR");

						repl::appendScriptLIRModuleData(merged, lir_result.valueOrPanic());
					}
					variant_case(repl::VariableSingleStatementInfo, value) {
						CORE_DEV_LOG(REPL, "compile_script: classified as variable statement\n");

						auto wrapper_result
						    = repl::buildVariableWrapper(ctx, value, statement_counter);
						if (not wrapper_result.has_value()) return fail(wrapper_result.error());

						wrapper_symbols.push_back(wrapper_result->initializer_function);

						auto lir_result = compileHOUTUnitToLIRModuleData(
							ctx,
							wrapper_result->hout_unit,
							module_name_id,
							module_name_id,
							false,
							&aggregate_mir_dump,
							&aggregate_hir_dump
						);
						if (lir_result.hasFailed())
							return fail("Failed to compile variable statement to LIR");

						repl::appendScriptLIRModuleData(merged, lir_result.valueOrPanic());
					}
					variant_default { CORE_UNREACHABLE(); }
				}

				++statement_counter;
			}

			if (!parent_module_id.has_value())
				return fail("Script has no parent module for synthetic main");

			// We use the last (or empty one when script is empty) statement's module
			// (parent_module_id) because it sits at the end of the REPL-style chain and has a
			// main-file root scope that represents the full script context.
			auto main_scope = repl::queryScriptMainRootScope(ctx, parent_module_id.value());
			auto main_fun
			    = repl::buildScriptMainWrapper(ctx, merged.module_id, main_scope, wrapper_symbols);
			helios::HOUTUnit main_unit;
			main_unit.functions.emplace_back(&main_fun);
			auto main_lir = compileHOUTUnitToLIRModuleData(
				ctx,
				main_unit,
				merged.module_id,
				merged.module_id_human,
				false,
				&aggregate_mir_dump,
				&aggregate_hir_dump
			);
			if (main_lir.hasFailed()) return fail("Failed to compile script main to LIR");
			repl::appendScriptLIRModuleData(merged, main_lir.valueOrPanic());

			// @TODO: #2694 #2424 come back to this, and maybe remove or adapt this call
			// accordingly. Currently we need it, to deduplicate toString methods that are emmitted
			// in each hout unit, and then duplicated as a result of merging multiple LIR units into
			// one. We are not sure, whether this is the best way to handle this, but it is a simple
			// solution for now.
			merged.lir_unit.deduplicateSymbols();

			flush_dumps();
			return merged;
		}

		base::OkBad compileScriptToLLVMExecutable(const linker::LinkingOptions& linking_options) {
			auto& script_context = global_state::getScriptContext();

			base::Optional<std::string> error_message;
			query::utils::withContextDo([&](query::Context& ctx) {
				auto script_lir = compileScriptToLIRModuleData(ctx);
				if (!script_lir.has_value()) {
					error_message = script_lir.error();
					return;
				}

				// Single object file for the whole script.
				auto object_name     = base::strConcat(script_lir->module_id.strView(), ".o");
				auto object_or_error = global_state::getRootCollection()->fileArtifactAtOrNew(
					base::StrID(object_name.c_str())
				);
				if (!object_or_error.has_value()) {
					error_message = logger::fileFailureMessage(
						logger::FileFailure::Error,
						"prepare the object file",
						object_or_error.error()
					);
					return;
				}
				auto object_artifact = std::move(object_or_error).value();

				auto llvm_module = compileLIRModuleToLLVM(ctx, &script_lir.value());
				auto compiled
				    = compileLLVMModuleToObject(llvm_module, object_artifact, script_lir->module_id);
				if (!compiled.has_value()) {
					error_message = logger::fileFailureMessage(
						logger::FileFailure::Error, "write the object file", compiled.error()
					);
					return;
				}

				if (linking_options.no_link) return;

				auto output_name     = base::strConcat(script_context.script_file.stem(), ".exe");
				auto output_or_error = global_state::getRootCollection()->fileArtifactAtOrNew(
					base::StrID(output_name.c_str())
				);
				if (!output_or_error.has_value()) {
					error_message = logger::fileFailureMessage(
						logger::FileFailure::Error, "prepare the executable", output_or_error.error()
					);
					return;
				}
				auto output_artifact = std::move(output_or_error).value();

				std::vector<artifacts::FileArtifact> objects;
				objects.push_back(object_artifact);

				auto linking_result
				    = linker::linkExecutable(output_artifact, objects, linking_options);
				if (linking_result.isBad()) {
					error_message = "Linking failed";
					return;
				}

				CORE_USER_LOG("Script executable written to: ", output_artifact.path.string(), "\n");
			});

			if (error_message.has_value()) {
				CORE_USER_LOG(error_message.value(), "\n");
				return base::BAD;
			}
			return base::OK;
		}

		base::OkBad compileScriptToDVMBytecode(const DVMLinkingOptions& linking_options) {
			base::Optional<std::string> error_message;
			query::utils::withContextDo([&](query::Context& ctx) {
				auto script_lir = compileScriptToLIRModuleData(ctx);
				if (!script_lir.has_value()) {
					error_message = script_lir.error();
					return;
				}

				auto dvm_module = compileLIRModuleToDVM(&script_lir.value(), ctx, false);

				checkDBCDebugPrint(dvm_module.code, script_lir->module_id_human);

				auto script_obj_or_error = global_state::getRootCollection()->fileArtifactAtOrNew(
					base::StrID(base::strConcat(script_lir->module_id, ".o.dbc"))
				);
				if (!script_obj_or_error.has_value()) {
					error_message = logger::fileFailureMessage(
						logger::FileFailure::Error,
						"prepare the script bytecode",
						script_obj_or_error.error()
					);
					return;
				}
				auto               script_obj_artifact = std::move(script_obj_or_error).value();
				std::ostringstream serialized;
				vm::code::serializeCode(dvm_module.code, serialized);
				auto written = script_obj_artifact.write(serialized.view());
				if (!written.has_value()) {
					error_message = logger::fileFailureMessage(
						logger::FileFailure::Error, "write the script bytecode", written.error()
					);
					return;
				}

				if (linking_options.no_link) return;

				auto& script_context  = global_state::getScriptContext();
				auto  output_or_error = global_state::getRootCollection()->fileArtifactAtOrNew(
					base::StrID(base::strConcat(script_context.script_file.stem(), ".dbc"))
				);
				if (!output_or_error.has_value()) {
					error_message = logger::fileFailureMessage(
						logger::FileFailure::Error,
						"prepare the DVM package",
						output_or_error.error()
					);
					return;
				}
				auto output_file = std::move(output_or_error).value();

				std::vector<artifacts::FileArtifact> dvm_objs = { std::move(script_obj_artifact) };


				// Compiling a bare script has no build target, so there are no shared libraries
				// to declare for the runtime.
				if (linkDVMPackage(dvm_objs, {}, linking_options, output_file).isBad()) {
					error_message = "Linking of the DVM objects failed.";
					return;
				}

				CORE_USER_LOG("Script bytecode written to: ", output_file.path.strView(), "\n");
			});

			if (error_message.has_value()) {
				CORE_USER_LOG(error_message.value(), "\n");
				return base::BAD;
			}

			return base::OK;
		}
	}

	base::OkBad compileScript(
		BackendType                          backend_type,
		const options_types::StdLibOptions&  std_lib_opts,
		const options_types::LinkingOptions& linking_opts
	) {
		switch (backend_type) {
		case BackendType::LLVM:
			return compileScriptToLLVMExecutable(
				constructNativeLinkerOptions(linking_opts, std_lib_opts)
			);
		case BackendType::DVM:
			return compileScriptToDVMBytecode(
				constructDVMLinkingOptions(linking_opts, std_lib_opts, false)
			);
		default:
			CORE_PANIC("bad backend type");
		}
	}

	std::expected<RunOutput, std::string> runScriptOnDVM(bool load_stdlib) {
		base::Optional<std::string> error_message;
		base::Optional<RunOutput>   output;

		query::utils::withContextDo([&](query::Context& ctx) {
			ScriptStatementStarts statement_starts;
			auto                  script_lir = compileScriptToLIRModuleData(ctx, &statement_starts);
			if (!script_lir.has_value()) {
				error_message = script_lir.error();
				return;
			}

			// With debug info, so that a panic's stack trace can show the script's lines.
			auto dvm_module = compileLIRModuleToDVM(&script_lir.value(), ctx, true);

			checkDBCDebugPrint(dvm_module.code, script_lir->module_id_human);

			if (load_stdlib) {
				std::vector<fs::File> std_files;
				for (const auto& artifact: getStdLibDVMArtifacts()) {
					auto file = fs::File::open(artifact.path);
					if (!file.has_value()) {
						error_message = "Cannot open the std bytecode: " + file.error();
						return;
					}
					std_files.push_back(std::move(file).value());
				}
				auto parse_result = vm::loader::Loader{}.parseCodeCollectionFromFiles(std_files);
				if (!parse_result.has_value()) {
					error_message
					    = base::strConcat("Failed to load std bytecode: ", parse_result.error());
					return;
				}
				dvm_module.code.mergeFrom(std::move(parse_result).value());
				// @TODO: #2895 deal with this once weak/strong symbols are added
				deduplicateCodeCollection(dvm_module.code);
			}

			// The Duckling names and source lines of the functions, so that a panic's stack trace
			// can print them instead of the mangled names and bytecode positions. The standard
			// library's come from its debug info files.
			vm::api::FunctionSourceInfos function_source_info;
			for (const auto& lir_function: script_lir->lir_unit.lir_functions) {
				if_opt_some(lir_function->metadata.source_code_name, source_name) {
					function_source_info.put(lir_function->mangled_name).first->second.name
					    = source_name.str();
				}
			}
			if_opt_some(dvm_module.debug_info, script_debug_info) {
				const auto script_path
				    = global_state::getScriptContext().script_file.getFilePath().string();
				script_debug_info.resolvePositions(
					[&](const debug_info::PstHashPostion& position) -> debug_info::FilePosition {
						return toScriptFilePosition(
							resolveDebugInfoPosition(ctx, position), statement_starts, script_path
						);
					}
				);
				vm::api::addFunctionSourceInfo(function_source_info, script_debug_info);
			}
			if (load_stdlib) {
				for (const auto& art: getStdLibDebugInfoArtifacts()) {
					// The info only makes the stack trace nicer, so a broken file is not an error.
					(void) vm::api::addFunctionSourceInfoFromFile(function_source_info, art.path);
				}
			}

			auto run_result
			    = vm::api::spawn()
			          .and_then(
						  [&](
							  vm::api::ProcessInfo process
						  ) -> std::expected<RunOutput, vm::api::ApiError> {
							  const vm::PID pid = process.pid;

							  // Deinitialize the process and execute global destructors if the
							  // process finished cleanly or force kill it otherwise.
							  defer({
								  const auto res = vm::api::deinitOrKill(pid);
								  if (not res)
									  std::cerr << vm::api::errorToString(res.error()) << '\n';
								  else if (res->has_value())
									  std::cerr << res->value().toString();
							  });

							  return vm::api::loadCode(pid, dvm_module.code)
							      .and_then([&] {
									  return vm::api::setFunctionSourceInfo(
										  pid, std::move(function_source_info)
									  );
								  })
							      .and_then([&] {
									  return vm::api::attach(pid, std::cin, std::cout);
								  })
							      .and_then([&] { return vm::api::run(pid); })
							      .and_then([&] { return vm::api::join(pid); })
							      .transform([](vm::api::ExitValue exit_values) {
									  CORE_ASSERT(
										  v_matches(exit_values, std::vector<Ref<vm::IVMValue>>),
										  "Expected exit value to be vector"
									  );
									  const auto& exit_values_vec
					                      = std::get<std::vector<Ref<vm::IVMValue>>>(exit_values);
									  CORE_ASSERT(
										  exit_values_vec.size() == 1, "Expected single exit value"
									  );
									  return RunOutput{ .exit_code = base::safeIntConv<int>(
															exit_values_vec.at(0)->readBytes<i64>()
														) };
								  });
						  }
					  )
			          .transform_error(vm::api::errorToString);

			if (run_result.has_value())
				output = run_result.value();
			else
				error_message = run_result.error();
		});

		if (error_message.has_value()) return std::unexpected(error_message.value());
		return output.value();
	}

	namespace {
		struct ModuleToCompile {
			frontend::ModuleID package_root_module;
			frontend::ModuleID module_id;
			BackendType        backend;
			bool               build_debug_info;

			bool operator==(const ModuleToCompile&) const = default;
		};

		/**
		 * @brief Strict-weak ordering over all fields of ModuleToCompile for deterministic
		 * sort/dedup. Uses stable module hash so the order is reproducible across runs.
		 */
		bool lessModuleToCompile(const ModuleToCompile& a, const ModuleToCompile& b) {
			const auto& a_mod_hash = frontend::ModuleTree::getModuleHash(a.module_id);
			const auto& b_mod_hash = frontend::ModuleTree::getModuleHash(b.module_id);
			if (a_mod_hash != b_mod_hash) return a_mod_hash < b_mod_hash;
			if (a.backend != b.backend) return a.backend < b.backend;
			if (a.build_debug_info != b.build_debug_info)
				return a.build_debug_info < b.build_debug_info;
			const auto& a_root_hash = frontend::ModuleTree::getModuleHash(a.package_root_module);
			const auto& b_root_hash = frontend::ModuleTree::getModuleHash(b.package_root_module);
			return a_root_hash < b_root_hash;
		}
	}  // namespace

	base::OkBad compilePackages(const std::vector<PackageCompilationTask>& tasks) {
		base::OkBad result = base::OK;

		std::vector<ModuleToCompile> modules_to_compile;

		// Per-backend artifact maps: a single package may have both LLVM tasks
		// (lib/native) and a DVM task, in which case both backends compile the
		// same modules. Mixing .o (LLVM) and .dbc (DVM) artifacts in one vector
		// would feed the DVM linker .o files (and vice versa), so the maps are
		// keyed separately by backend.
		base::HashMap<frontend::ModuleID, std::vector<artifacts::FileArtifact>>
			llvm_objects_by_root_module;
		base::HashMap<frontend::ModuleID, std::vector<artifacts::FileArtifact>>
			dvm_objects_by_root_module;

		auto collect_modules = [&](this const auto&   self,
		                           frontend::ModuleID module_id,
		                           BackendType        backend,
		                           frontend::ModuleID package_root_module) -> void {
			// @TODO: #2354 This is temporary.
			const bool build_debug_info = backend == BackendType::DVM;

			modules_to_compile.push_back(
				{ package_root_module, module_id, backend, build_debug_info }
			);
			auto sub_modules = query::entryPoint<frontend::QuerySubmodules>(module_id);
			for (const auto& [id, sub_module]: *sub_modules)
				self(sub_module, backend, package_root_module);
		};

		for (const auto& task: tasks) {
			variant_match(task.build_target) {
				variant_case_novalue(BuildTargetDVMLibrary, BuildTargetDVMExecutable) {
					collect_modules(task.root_module, BackendType::DVM, task.root_module);
				}
				variant_default {
					collect_modules(task.root_module, BackendType::LLVM, task.root_module);
				}
			}
		}

		// Sort + dedup: a single (module_id, backend, build_debug_info, root_module) should be
		// compiled at most once even if multiple tasks reference it. The sort key is the
		// module's content hash, which is effectively random across modules — that gives us
		// deterministic output *and* spreads sibling modules across the worker queue (better
		// load balancing than feeding workers a depth-first traversal), so no separate shuffle
		// is needed.
		std::ranges::sort(modules_to_compile, lessModuleToCompile);
		modules_to_compile.erase(
			std::ranges::unique(modules_to_compile).begin(), modules_to_compile.end()
		);

		ImplementationOf_CompileModule::moduleProgress().reset(modules_to_compile.size());

		// Schedule compilation of every module up front so worker threads can run
		// them concurrently, then collect the results in a second pass.
		struct ScheduledModule final {
			ModuleToCompile        module;
			query::EntryTaskHandle handle;
		};

		std::vector<ScheduledModule> compile_handles;
		compile_handles.reserve(modules_to_compile.size());
		for (const auto& module: modules_to_compile) {
			compile_handles.push_back(
				{
					module,
					query::scheduleEntryPoint<CompileModule>(
						{ module.module_id, module.backend, module.build_debug_info }
					),
				}
			);
		}

		std::vector<ScheduledModule> debug_info_handles;

		for (auto& [module, handle]: compile_handles) {
			auto module_result = query::awaitEntryPoint<CompileModule>(handle);
			if (module_result->hasValue()) {
				auto& objects_by_root_module = module.backend == BackendType::DVM
				                                 ? dvm_objects_by_root_module
				                                 : llvm_objects_by_root_module;
				objects_by_root_module.maybePut(
					module.package_root_module, std::vector<artifacts::FileArtifact>()
				);
				objects_by_root_module.at(module.package_root_module)
					.emplace_back(module_result->valueOrPanic().object_art);

				// We schedule debug info here, to only schedule it for correctly compiled modules.
				if (module.build_debug_info) {
					debug_info_handles.push_back(
						{ module,
						  query::scheduleEntryPoint<DebugInfoForModule>({ module.module_id,
						                                                  module.backend }) }
					);
				}
			} else {
				result = base::BAD;
			}
		}

		base::HashMap<frontend::ModuleID, std::vector<artifacts::FileArtifact>>
			debug_info_artifacts_by_root_module;

		for (auto [module, handle]: debug_info_handles) {
			auto di_result = query::awaitEntryPoint<DebugInfoForModule>(handle);
			if (di_result.hasValue()) {
				debug_info_artifacts_by_root_module.maybePut(
					module.package_root_module, std::vector<artifacts::FileArtifact>()
				);
				debug_info_artifacts_by_root_module.at(module.package_root_module)
					.emplace_back(di_result.valueOrPanic());
			} else {
				CORE_USER_LOG("Debug info generation failed for a module.");
				result = base::BAD;
			}
		}

		if (result.isBad()) return result;

		for (const auto& task: tasks) {
			variant_match(task.build_target) {
				variant_case(BuildTargetLLVMExecutable, target_exe) {
					if (target_exe.linking_options.no_link) break;

					auto output_or_error = global_state::getRootCollection()->fileArtifactAtOrNew(
						target_exe.output_file_name
					);
					if (!output_or_error.has_value()) {
						logger::reportFileFailure(
							logger::FileFailure::Error,
							"prepare the executable",
							output_or_error.error()
						);
						result = base::BAD;
						break;
					}
					auto output_file = std::move(output_or_error).value();

					auto linking_result = linker::linkExecutable(
						output_file,
						llvm_objects_by_root_module.at(task.root_module),
						target_exe.linking_options
					);

					if (linking_result.isBad()) {
						CORE_USER_LOG(
							"Linking for package "
						    + compiler::frontend::getModuleRef(task.root_module)
						          ->getPackage()
						          .illegalAccess()
						          .getID()
						          .str()
						    + " failed!\n"
						);
						result = base::BAD;
					}
				}
				variant_case(BuildTargetLLVMStaticLibrary, target_lib) {
					if (target_lib.archiving_options.no_link) break;

					auto root_collection = global_state::getRootCollection();
					if_opt_some(target_lib.custom_art_collection, custom_art_collection) {
						root_collection = custom_art_collection;
					}
					// Note, if you change this convention, please also change the one in the
					// `getStdLibArtifacts`
					auto output_or_error
					    = root_collection->fileArtifactAtOrNew(target_lib.output_file_name);
					if (!output_or_error.has_value()) {
						logger::reportFileFailure(
							logger::FileFailure::Error,
							"prepare the archive",
							output_or_error.error()
						);
						result = base::BAD;
						break;
					}
					auto output_file = std::move(output_or_error).value();

					auto archive_result = archiver::createArchive(
						output_file,
						*llvm_objects_by_root_module.atMaybe(task.root_module).value(),
						target_lib.archiving_options
					);

					if (archive_result.isBad()) {
						CORE_USER_LOG(
							"Archiving for package "
						    + compiler::frontend::getModuleRef(task.root_module)
						          ->getPackage()
						          .illegalAccess()
						          .getID()
						          .str()
						    + " failed!\n"
						);
						result = base::BAD;
					}
				}
				variant_case_novalue(BuildTargetLLVM) {
					// Do nothing for plain object files
				}
				variant_case(BuildTargetDVMLibrary, target_dvm) {
					if (target_dvm.dvm_linking_options.no_link) break;

					auto root_collection = global_state::getRootCollection();
					if_opt_some(target_dvm.custom_art_collection, custom_art_collection) {
						root_collection = custom_art_collection;
					}
					auto output_or_error
					    = root_collection->fileArtifactAtOrNew(target_dvm.output_file_name);
					if (!output_or_error.has_value()) {
						logger::reportFileFailure(
							logger::FileFailure::Error,
							"prepare the DVM package",
							output_or_error.error()
						);
						result = base::BAD;
						break;
					}
					auto output_file = std::move(output_or_error).value();

					auto debug_info_opt
					    = debug_info_artifacts_by_root_module.atMaybe(task.root_module);

					if (linkDVMPackage(
							*dvm_objects_by_root_module.atMaybe(task.root_module).value(),
							debug_info_opt.has_value() ? *debug_info_opt.value()
							                           : std::vector<artifacts::FileArtifact>(),
							target_dvm.dvm_linking_options,
							output_file
						)
					        .isBad())
						result = base::BAD;
				}
				variant_case(BuildTargetDVMExecutable, target_dvm) {
					if (target_dvm.dvm_linking_options.no_link) break;

					// The standard library (and any other dependency) is linked in through
					// `dvm_linking_options.link_libraries`.
					const std::vector<artifacts::FileArtifact>& dbc_arts
					    = *dvm_objects_by_root_module.atMaybe(task.root_module).value();

					std::vector<artifacts::FileArtifact> debug_info_arts;

					if_opt_some(
						debug_info_artifacts_by_root_module.atMaybe(task.root_module), debug_arts
					) {
						for (const auto& art: *debug_arts) debug_info_arts.push_back(art);
					}

					auto output_or_error = global_state::getRootCollection()->fileArtifactAtOrNew(
						target_dvm.output_file_name
					);
					if (!output_or_error.has_value()) {
						logger::reportFileFailure(
							logger::FileFailure::Error,
							"prepare the DVM package",
							output_or_error.error()
						);
						result = base::BAD;
						break;
					}
					auto output_file = std::move(output_or_error).value();
					if (linkDVMPackage(
							dbc_arts, debug_info_arts, target_dvm.dvm_linking_options, output_file
						)
					        .isBad())
						result = base::BAD;
				}
			}
		}

		return result;
	}
}
