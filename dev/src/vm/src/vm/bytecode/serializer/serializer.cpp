// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "serializer.hpp"

#include <base/preproc/for_each.hpp>

#include <lang_definitions/key_spec_op.hpp>

#include <vm/bytecode/bytecode.hpp>
#include <vm/bytecode/const_value.hpp>
#include <vm/bytecode/const_value_visitor.hpp>
#include <vm/bytecode/instructions.hpp>
#include <vm/bytecode/opcode_args.hpp>
#include <vm/bytecode/type_of_data.hpp>

#include <algorithm>
#include <bit>
#include <format>
#include <functional>
#include <ranges>
#include <sstream>
#include <string>
#include <vector>

namespace vm::code {
	namespace {
		std::string toString(opargs::Immediate arg) { return std::to_string(arg.value); }

#define LOCAL_TO_STRING(Tp) \
	std::string toString(vm::opargs::Tp arg) { return arg.var_name.str(); }

		FOR_EACH(LOCAL_TO_STRING, VM_OPARG_PLACE_TYPES);
#undef LOCAL_TO_STRING

		std::string toString(opargs::Type arg) { return arg.type_name.str(); }

		std::string toString(opargs::Field arg) {
			return base::strConcat(arg.type_name, ".", arg.field_name);
		}

		std::string toString(opargs::FunctionName arg) { return arg.function_name.str(); }

		std::string toString(opargs::BuiltinFunctionName arg) { return arg.function_name.str(); }

		std::string toString(opargs::ExtCFunctionName arg) { return arg.function_name.str(); }

		std::string toString(opargs::FFIFunctionName arg) { return arg.function_name.str(); }

		std::string toString(opargs::MethodName arg) { return arg.method_name.str(); }

		std::string toString(opargs::Label arg) { return arg.label_name.str(); }
	}

	std::string argumentToString(const opargs::OpCodeArg& arg) {
		return VISIT(arg, a, return toString(a));
	}

	std::string argumentToString(opargs::OpCodeArgCRef arg) {
		return VISIT(arg, a, return toString(*a));
	}

	namespace {
		constexpr std::string_view INDENT = "    ";

		/**
		 * @brief Writes `{ a, b, c }`, or `{}` for an empty range. `write_element` prints one
		 * element.
		 */
		template<typename Range, typename WriteElement>
		void writeBracedList(const Range& range, std::ostream& out, WriteElement write_element) {
			if (std::ranges::empty(range)) {
				out << "{}";
				return;
			}
			out << "{ ";
			bool first = true;
			for (const auto& element: range) {
				if (!first) out << ", ";
				write_element(element);
				first = false;
			}
			out << " }";
		}

		void writeIdentifierList(const std::vector<base::StrID>& identifiers, std::ostream& out) {
			writeBracedList(identifiers, out, [&out](base::StrID id) { out << id.strView(); });
		}

		void writeKeyword(lang_def::Keyword keyword, std::ostream& out) {
			out << lang_def::keywordToStr(keyword).strView();
		}

		void displayComment(const std::string_view comment_content, std::ostream& out) {
			out << '#' << ' ' << comment_content;
		}

		/**
		 * @brief Writes one instruction as `name arg0, arg1;` (or `name;` without arguments).
		 * When the instruction has arguments, the name is padded on the right to
		 * `name_width`, so the arguments of consecutive instructions start in the same column.
		 */
		void displayInstruction(Instruction instruction, std::ostream& out, usize name_width = 0) {
			instr_match(instruction) {
				instr_case(instructions::Comment, comment) {
					displayComment(comment.comment.strView(), out);
				}
				instr_default {
					auto args = instruction.args();
					if (args.empty()) {
						out << instruction.name().strView() << ';';
						return;
					}
					const std::string_view name = instruction.name().strView();
					out << name << std::string(name_width - std::min(name_width, name.size()), ' ')
					    << ' ';
					bool first = true;
					for (auto arg: args) {
						if (!first) out << ", ";
						out << argumentToString(arg);
						first = false;
					}
					out << ';';
				}
			}
		}

		/**
		 * @brief Writes `{ param, ... } -> { result, ... }`, the signature form shared by
		 * `function` and `ffi function` declarations.
		 */
		void serializeSignature(const FuncSignature& signature, std::ostream& out) {
			auto write_identifier
			    = [&out](const Identifier& identifier) { out << identifier.str.strView(); };
			writeBracedList(signature.parameters, out, write_identifier);
			out << " -> ";
			writeBracedList(signature.result_types, out, write_identifier);
		}
	}

	class FunctionSerializer final {
		std::ostream&   out;
		const Function& function;

		/**
		 * @brief Width of the longest name among the instructions that take arguments, so their
		 * arguments line up in one column.
		 */
		[[nodiscard]] usize instructionNameWidth() const {
			usize width = 0;
			for (const auto& instruction: function.body)
				if (!instruction.args().empty())
					width = std::max(width, instruction.name().strView().size());
			return width;
		}

	public:
		FunctionSerializer(std::ostream& out, const Function& function):
			  out(out),
			  function(function) {}

		void display() const {
			writeKeyword(lang_def::Keyword::BCFunction, out);
			out << ' ' << function.name.str.strView() << ' ';
			serializeSignature(function.signature, out);
			out << " {\n";

			const usize name_width = instructionNameWidth();
			for (const auto& instruction: function.body) {
				out << INDENT;
				displayInstruction(instruction, out, name_width);
				out << '\n';
			}
			out << '}';
		}
	};

	namespace {
		struct TypeKindVisitor final {
			lang_def::Keyword operator()(const PrimitiveType&) const {
				return lang_def::Keyword::BCPrimitive;
			}

			lang_def::Keyword operator()(const PointerType&) const {
				return lang_def::Keyword::BCPointer;
			}

			lang_def::Keyword operator()(const CPointerType&) const {
				return lang_def::Keyword::BCCPointer;
			}

			lang_def::Keyword operator()(const FixedSizeTableType&) const {
				return lang_def::Keyword::BCFixedSizeTable;
			}

			lang_def::Keyword operator()(const DynamicTableType&) const {
				return lang_def::Keyword::BCDynamicTable;
			}

			lang_def::Keyword operator()(const DataType&) const {
				return lang_def::Keyword::BCData;
			}

			lang_def::Keyword operator()(const VariantType&) const {
				return lang_def::Keyword::BCVariant;
			}

			lang_def::Keyword operator()(const FunctionType&) const {
				return lang_def::Keyword::BCFunType;
			}

			lang_def::Keyword operator()(const OpaqueType&) const {
				return lang_def::Keyword::BCOpaque;
			}

			lang_def::Keyword operator()(const ClassType&) const {
				return lang_def::Keyword::BCClass;
			}

			lang_def::Keyword operator()(const InterfaceType&) const {
				return lang_def::Keyword::BCInterface;
			}
		};

		/**
		 * @brief The `type <kind>:` header of a type declaration, e.g. `type primitive:`.
		 */
		std::string typeHeader(const TypeOfData& type) {
			const lang_def::Keyword kind = std::visit(TypeKindVisitor{}, type);
			return base::strConcat(
				lang_def::keywordToStr(lang_def::Keyword::BCType),
				" ",
				lang_def::keywordToStr(kind),
				":"
			);
		}

		/**
		 * @brief Whether the type is written as a multi-line `{ ... }` block.
		 */
		bool isBlockType(const TypeOfData& type) {
			return std::holds_alternative<DataType>(type) || std::holds_alternative<ClassType>(type)
			    || std::holds_alternative<InterfaceType>(type);
		}
	}

	class TypeSerializer final {
		std::ostream&     out;
		const TypeOfData& type;
		usize             header_width;

		struct TypeSerializerVisitor final {
			std::ostream& out;

			/**
			 * @brief Writes a `{ name: type, ... }` block, one field per line, each indented by
			 * `indent`, the closing brace by one level less. Writes `{}` when there are no fields.
			 */
			void writeFieldBlock(const std::vector<Field>& fields, std::string_view indent) const {
				if (fields.empty()) {
					out << "{}";
					return;
				}
				out << "{\n";
				for (const auto& field: fields)
					out << indent << INDENT << field.name.strView() << ": " << field.type.strView()
					    << ",\n";
				out << indent << '}';
			}

			/**
			 * @brief Writes the `key: value;` members of a class or interface body. Empty
			 * members are omitted.
			 */
			void writeClassMembers(
				const std::vector<base::StrID>& implements,
				const std::vector<Field>&       fields,
				const std::vector<Field>&       virtual_methods,
				const std::vector<Field>&       implementations
			) const {
				if (!implements.empty()) {
					out << INDENT;
					writeKeyword(lang_def::Keyword::BCImplements, out);
					out << ": ";
					writeIdentifierList(implements, out);
					out << ";\n";
				}
				auto field_member = [&](lang_def::Keyword keyword, const std::vector<Field>& list) {
					if (list.empty()) return;
					out << INDENT;
					writeKeyword(keyword, out);
					out << ": ";
					writeFieldBlock(list, INDENT);
					out << ";\n";
				};
				field_member(lang_def::Keyword::BCFields, fields);
				field_member(lang_def::Keyword::BCVirtualMethods, virtual_methods);
				field_member(lang_def::Keyword::BCMethodImplementations, implementations);
			}

			void operator()(const PrimitiveType& type) const {
				out << type.name.strView() << ' ' << type.size.asInt();
			}

			void operator()(const PointerType& type) const {
				out << type.name.strView() << ' ' << type.inner.strView();
			}

			void operator()(const CPointerType& type) const {
				out << type.name.strView();
				if (type.inner.has_value()) out << ' ' << type.inner->strView();
			}

			void operator()(const FixedSizeTableType& type) const {
				out << type.name.strView() << ' ' << type.inner.strView() << ' ' << type.table_size;
			}

			void operator()(const DynamicTableType& type) const {
				out << type.name.strView() << ' ' << type.inner.strView();
			}

			void operator()(const DataType& type) const {
				out << type.name.strView() << ' ';
				writeFieldBlock(type.fields, "");
				if (type.packed) {
					out << ' ';
					writeKeyword(lang_def::Keyword::BCPacked, out);
				}
				if (type.assert_size.has_value()) {
					out << ' ';
					writeKeyword(lang_def::Keyword::BCAssertSize, out);
					out << ' ' << *type.assert_size;
				}
			}

			void operator()(const VariantType& type) const {
				out << type.name.strView() << ' ';
				writeIdentifierList(type.variant_alternatives, out);
			}

			void operator()(const FunctionType& fun) const {
				// type fun: binop { i64, i64 } { i64 }
				out << fun.name.strView() << ' ';
				writeIdentifierList(fun.parameters, out);
				out << ' ';
				writeIdentifierList(fun.result, out);
			}

			void operator()(const OpaqueType& type) const {
				out << type.name.strView() << ' ' << type.size.asInt();
			}

			void operator()(const ClassType& clazz) const {
				std::ostringstream    body;
				TypeSerializerVisitor body_visitor{ body };
				if (clazz.extends.has_value()) {
					body << INDENT;
					writeKeyword(lang_def::Keyword::BCExtends, body);
					body << ": " << clazz.extends->strView() << ";\n";
				}
				if (clazz.is_abstract) {
					body << INDENT;
					writeKeyword(lang_def::Keyword::BCAbstract, body);
					body << ": ";
					writeKeyword(lang_def::Keyword::BCTrue, body);
					body << ";\n";
				}
				body_visitor.writeClassMembers(
					clazz.implements, clazz.fields, clazz.virtual_methods, clazz.implementations
				);
				writeBody(clazz.name, body.str());
			}

			void operator()(const InterfaceType& interface) const {
				std::ostringstream body;
				TypeSerializerVisitor{ body }.writeClassMembers(
					interface.implements, {}, interface.virtual_methods, interface.implementations
				);
				writeBody(interface.name, body.str());
			}

			/**
			 * @brief Writes `name { <body> }` for a class or interface, or `name {}` when the
			 * body is empty.
			 */
			void writeBody(base::StrID name, const std::string& body) const {
				out << name.strView() << ' ';
				if (body.empty())
					out << "{}";
				else
					out << "{\n" << body << '}';
			}
		};

	public:
		/**
		 * @param header_width The `type <kind>:` header is padded to this width, so the names
		 * of consecutive one-line declarations line up.
		 */
		TypeSerializer(std::ostream& out, const TypeOfData& type, usize header_width = 0):
			  out(out),
			  type(type),
			  header_width(header_width) {}

		void display() const {
			const std::string header = typeHeader(type);
			out << header << ' ';
			if (!isBlockType(type) && header.size() < header_width)
				out << std::string(header_width - header.size(), ' ');
			std::visit(TypeSerializerVisitor{ out }, type);
		}
	};

	class ConstValueSerializer final: public code::ConstVisitor {
		std::ostream& out;

		void visitConstantImmediate(const code::ConstantImmediate& val) final {
			static_assert(
				std::endian::native == std::endian::little,
				"Only little-endian platforms are supported"
			);
			// Output as hex literal: 0x followed by exactly (2*size) hex digits.
			// This makes the byte count inferable from the serialized form.
			out << "0x";
			// We save the number in the big endianness.
			for (size_t i = val.size.asInt(); i-- > 0;)
				out << std::format("{:02X}", std::to_integer<unsigned>(val.content.at(i)));
		}

		void visitConstantClass(const code::ConstantClass& val) final {
			writeKeyword(lang_def::Keyword::BCClass, out);
			out << ' ';
			writeBracedList(val.fields, out, [&](const auto& field) {
				out << field.first.strView() << ": ";
				field.second->acceptVisitor(*this);
			});
		}

		void visitConstantFixedSizeTable(const code::ConstantFixedSizeTable& val) final {
			writeKeyword(lang_def::Keyword::BCFixedSizeTable, out);
			if (val.elements.empty()) {
				out << " []";
				return;
			}
			out << " [ ";
			bool first = true;
			for (const auto& elem: val.elements) {
				if (!first) out << ", ";
				elem->acceptVisitor(*this);
				first = false;
			}
			out << " ]";
		}

	public:
		ConstValueSerializer(std::ostream& out): out(out) {}
	};

	void serializeConstValue(const ConstantValue& const_value, std::ostream& out) {
		writeKeyword(lang_def::Keyword::BCInitialValue, out);
		out << ": ";
		ConstValueSerializer serializer(out);
		const_value.data->acceptVisitor(serializer);
	}

	class GlobalDataSerializer final {
		std::ostream&     out;
		const GlobalData& global_data;

	public:
		GlobalDataSerializer(std::ostream& out, const GlobalData& global_data):
			  out(out),
			  global_data(global_data) {}

		void display() const {
			writeKeyword(lang_def::Keyword::BCGlobalData, out);
			out << ' ' << global_data.name.str.strView() << ' ' << global_data.type.str.strView()
			    << ' ';

			std::vector<std::string> members;
			auto add_member = [&members](lang_def::Keyword key, std::string_view value) {
				members.push_back(base::strConcat(lang_def::keywordToStr(key), ": ", value));
			};
			if (global_data.is_constant) {
				add_member(
					lang_def::Keyword::BCIsConstant,
					lang_def::keywordToStr(lang_def::Keyword::BCTrue).strView()
				);
			}
			if (global_data.initial_value.has_value()) {
				std::ostringstream initial_value;
				serializeConstValue(global_data.initial_value.value(), initial_value);
				members.push_back(initial_value.str());
			}
			if (global_data.ctor_name.has_value()) {
				const base::StrID ctor = global_data.ctor_name->str;
				add_member(lang_def::Keyword::BCGlobalConstructor, ctor.strView());
			}
			if (global_data.dtor_name.has_value()) {
				const base::StrID dtor = global_data.dtor_name->str;
				add_member(lang_def::Keyword::BCGlobalDestructor, dtor.strView());
			}

			if (members.empty()) {
				out << "{}";
				return;
			}
			out << "{\n";
			bool first = true;
			for (const auto& member: members) {
				if (!first) out << ",\n";
				out << INDENT << member;
				first = false;
			}
			out << "\n";
			out << '}';
		}
	};

	void serializeFunction(const Function& function, std::ostream& out) {
		FunctionSerializer(out, function).display();
		out << '\n';
	}

	void serializeType(const TypeOfData& type, std::ostream& out) {
		TypeSerializer(out, type).display();
		out << '\n';
	}

	void serializeGlobal(const GlobalData& global_data, std::ostream& out) {
		GlobalDataSerializer(out, global_data).display();
		out << '\n';
	}

	void serializeFFIFunction(const FFIFunction& function, std::ostream& out) {
		writeKeyword(lang_def::Keyword::BCFfi, out);
		out << ' ';
		writeKeyword(lang_def::Keyword::BCFunction, out);
		out << ' ' << function.name.str.strView() << ' ';
		serializeSignature(function.signature, out);
		out << ";\n";
	}

	void serializeObjectFile(const std::string& object_file, std::ostream& out) {
		writeKeyword(lang_def::Keyword::BCFfi, out);
		out << ' ';
		writeKeyword(lang_def::Keyword::BCObject, out);
		// The path is emitted verbatim: the lexer does not unescape string literals, so escaping
		// here would change the path the loader hands to `dlopen`.
		out << " \"" << object_file << "\";\n";
	}

	namespace {
		/**
		 * @brief Writes the type declarations. The names of one-line declarations line up in one
		 * column, and every multi-line block is set apart by blank lines.
		 */
		void serializeTypes(const std::vector<TypeOfData>& types, std::ostream& out) {
			usize header_width = 0;
			for (const auto& type: types)
				if (!isBlockType(type))
					header_width = std::max(header_width, typeHeader(type).size());

			bool previous_was_block = false;
			bool first              = true;
			for (const auto& type: types) {
				const bool is_block = isBlockType(type);
				if (!first && (is_block || previous_was_block)) out << '\n';
				TypeSerializer(out, type, header_width).display();
				out << '\n';
				previous_was_block = is_block;
				first              = false;
			}
		}
	}

	void serializeCode(const CodeCollection& code, std::ostream& out) {
		// Sections are separated by one blank line; empty sections are skipped entirely.
		bool any_section = false;
		auto section     = [&](bool is_empty, const std::function<void()>& write) {
			if (is_empty) return;
			if (any_section) out << '\n';
			write();
			any_section = true;
		};

		section(code.types.empty(), [&] { serializeTypes(code.types, out); });
		section(code.global_data.empty(), [&] {
			for (const auto& global_data: code.global_data) serializeGlobal(global_data, out);
		});
		section(code.object_files.empty() && code.ffi_functions.empty(), [&] {
			// Objects first: an `ffi function` is only resolvable through a declared shared object.
			for (const auto& object_file: code.object_files) serializeObjectFile(object_file, out);
			for (const auto& ffi_function: code.ffi_functions)
				serializeFFIFunction(ffi_function, out);
		});
		for (const auto& func: code.functions)
			section(false, [&] { serializeFunction(func, out); });
	}

	std::string instructionToString(const Instruction& instruction) {
		std::stringstream ss;
		displayInstruction(instruction, ss);
		return ss.str();
	}

	std::string typeToString(const TypeOfData& type) {
		std::stringstream ss;
		TypeSerializer(ss, type).display();
		return ss.str();
	}
}
