// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "lang_parser_element.hpp"

#include <base/extend_cpp/variant_match.hpp>

#include <string_view>
#include <vector>

namespace pst {
	namespace {
		/**
		 * Unlock grouping: which input PST elements are roots of unlock groups (see UnlockMode).
		 *
		 * Parsing knows nothing about groups: every element is a GroupRoot after parsing. Right
		 * after parsing (and hashing), LangElement::calcUnlockGroups walks the tree, passing down
		 * the scope below, and sets the mode of every element with decideUnlockMode.
		 *
		 * By default the element type decides: statements, code blocks and expression holders are
		 * roots, other elements join the group of their parent. A function body is a single group:
		 * its outermost element is a root and everything inside joins it, until an element below
		 * starts a single group of its own again (e.g. a nested function body).
		 */
		enum class UnlockGroupScope : uint8_t {
			TreeRoot,          ///< The element is the root of the tree.
			ByElementType,     ///< The element type decides.
			SingleGroupStart,  ///< The element starts a single group (e.g. a function body).
			SingleGroup,       ///< Inside a single group: the element joins it.
		};

		/**
		 * @brief Element kinds that are group roots when the element type decides: statements,
		 * code blocks and expression holders.
		 */
		bool isGroupRootByType(const LangElement& element) {
			if (element.isStatement()) return true;
			switch (element.getElementKind()) {
			case ElementKind::CodeBlock:
			case ElementKind::CodeBlockOrStmt:
			case ElementKind::ExprHolder:
				return true;
			default:
				return false;
			}
		}

		/**
		 * @brief Elements whose body is a single group: functions, methods, constructors and
		 * destructors.
		 */
		bool hasSingleGroupBody(const LangElement& element) {
			switch (element.getElementKind()) {
			case ElementKind::Fun:
			case ElementKind::ClassMethod:
			case ElementKind::ClassSpecial:
				return true;
			default:
				return false;
			}
		}

		/**
		 * @brief The unlock mode of an input PST element in the given scope. The only place that
		 * decides it.
		 */
		UnlockMode decideUnlockMode(const LangElement& element, UnlockGroupScope scope) {
			switch (scope) {
			case UnlockGroupScope::TreeRoot:
			case UnlockGroupScope::SingleGroupStart:
				return UnlockMode::GroupRoot;
			case UnlockGroupScope::SingleGroup:
				return UnlockMode::GroupSubElement;
			case UnlockGroupScope::ByElementType:
				return isGroupRootByType(element) ? UnlockMode::GroupRoot
				                                  : UnlockMode::GroupSubElement;
			}
			CORE_UNREACHABLE();
		}

		/**
		 * @brief The scope of a child of the given element.
		 * @param child_name - name of the child field, empty for unnamed children.
		 */
		UnlockGroupScope childUnlockGroupScope(
			const LangElement& parent, UnlockGroupScope parent_scope, std::string_view child_name
		) {
			if (hasSingleGroupBody(parent) && child_name == "body")
				return UnlockGroupScope::SingleGroupStart;
			switch (parent_scope) {
			case UnlockGroupScope::SingleGroupStart:
			case UnlockGroupScope::SingleGroup:
				return UnlockGroupScope::SingleGroup;
			case UnlockGroupScope::TreeRoot:
			case UnlockGroupScope::ByElementType:
				return UnlockGroupScope::ByElementType;
			}
			CORE_UNREACHABLE();
		}
	}

	/**
	 * @brief Implementation of LangElement::calcUnlockGroups, a friend of LangElement.
	 */
	class UnlockGrouping final {
	public:
		/**
		 * @brief An unlock group that is being collected.
		 *
		 * The group hash is built by walking the group in tree order: a parent first, then its
		 * children in source order. Each element of the group adds:
		 * 1. its own hash (LangElement::calcHash). This hash covers the element itself (its path,
		 *    type and data), but not the hashes of its children;
		 * 2. what each of its children adds, one by one;
		 * 3. the "element_end" marker (the group root adds "unlock_group_end" instead).
		 *
		 * A child that is the root of another group (a child group) adds only the
		 * "group_root_child" marker at its place in this walk, nothing from inside it. So the
		 * group hash knows that a child group exists, which element it is a child of and which
		 * siblings come before it. It does not know what the child group contains.
		 */
		struct OpenGroup final {
			CRef<LangElement> root;  ///< The GroupRoot element of the group.
			HashAlg           hash;  ///< The group hash so far.
			/// The elements to sign once the group is complete: the root and its GroupSubElements.
			std::vector<Ref<LangElement>> elements;
		};

		/**
		 * @brief Decides the unlock mode of `element`, then adds `element` and its sub-tree to the
		 * unlock groups (see OpenGroup for what each one adds to a group hash).
		 *
		 * - If `element` is a GroupSubElement, it joins `group`: its hash and its children are
		 *   added to `group`.
		 * - If `element` is a GroupRoot, it starts a new group. `group` gets only the
		 *   "group_root_child" marker for it. The new group collects `element` and its children,
		 *   and it is signed (see signGroup) before this call returns.
		 *
		 * @param element - the element to add. Its children are added recursively.
		 * @param group - the open group of the parent of `element`.
		 * @param scope - the scope of `element`, which decides its unlock mode.
		 */
		static void addToGroup(LangElement& element, OpenGroup& group, UnlockGroupScope scope) {
			CORE_ASSERT(
				!element.isGenerated(), "Unlock groups are not calculated for generated PSTs"
			);
			element.unlock_mode = decideUnlockMode(element, scope);

			switch (element.unlock_mode) {
			case UnlockMode::GroupRoot: {
				// The parent group gets only a marker, never the hash of `element`. So adding or
				// removing a child group changes the parent group, but an edit inside the child
				// group does not.
				addToHash(group.hash, "group_root_child");
				OpenGroup own{ .root = &element, .hash = {}, .elements = { &element } };
				addToHash(own.hash, "unlock_group");
				addToHash(own.hash, element.hash->data);
				addChildren(element, own, scope);
				addToHash(own.hash, "unlock_group_end");
				signGroup(own);
				return;
			}
			case UnlockMode::GroupSubElement:
				group.elements.emplace_back(&element);
				addToHash(group.hash, element.hash->data);
				addChildren(element, group, scope);
				addToHash(group.hash, "element_end");
				return;
			}
			CORE_UNREACHABLE();
		}

	private:
		/**
		 * @brief Calls addToGroup on each child of `parent`, in source order.
		 * @param parent - the element whose children are added.
		 * @param group - the open group of `parent` (the one `parent` itself belongs to).
		 * @param parent_scope - the scope of `parent`, which decides the scope of its children.
		 */
		static void addChildren(
			LangElement& parent, OpenGroup& group, UnlockGroupScope parent_scope
		) {
			for (auto& sub_el: parent.sub_elements) {
				variant_match(sub_el) {
					variant_case(LangElement::InternalChild, el) {
						addToGroup(*el, group, childUnlockGroupScope(parent, parent_scope, {}));
					}
					variant_case(LangElement::InternalNamedChild, el) {
						addToGroup(
							*el.element, group, childUnlockGroupScope(parent, parent_scope, el.name)
						);
					}
					variant_case(LangElement::SubToken, el) {}
					variant_default { CORE_PANIC("Unhandled variant case"); }
				}
			}
		}

		/**
		 * @brief Mixes the hash of the finished `group` into the hash of each of its elements (see
		 * UnlockMode), and sets their group root.
		 *
		 * A child group is signed before its parent group. This does not change the parent group
		 * hash: the parent group never reads the hash of a child group root, only its marker.
		 *
		 * @param group - the complete group to sign.
		 */
		static void signGroup(OpenGroup& group) {
			const auto signature = group.hash.finalize();
			for (auto element: group.elements) {
				element->unlock_group_root = group.root;
				HashAlg signed_hash;
				addToHash(signed_hash, element->hash->data);
				addToHash(signed_hash, signature.data);
				element->hash = signed_hash.finalize();
			}
		}
	};

	void LangElement::calcUnlockGroups() {
		// The tree root is always a group root, so the outer group only collects its marker.
		UnlockGrouping::OpenGroup unused{ .root = this, .hash = {}, .elements = {} };
		UnlockGrouping::addToGroup(*this, unused, UnlockGroupScope::TreeRoot);
	}
}
