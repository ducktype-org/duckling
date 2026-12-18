// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../access/access_pst.hpp"
#include "../access/source_position_locked.hpp"
#include "../cloning/cloning_decl.hpp"
#include "../elements/common/element_kind.hpp"
#include "../elements/common/elements_list.hpp"
#include "../pst_config.hpp"
#include "../pst_id.hpp"
#include "../state/lang_state_unmethods.hpp"
#include "additional_root_data.hpp"
#include "lang_element_construction_data.hpp"
#include "unlock_grouping.hpp"

#include <concurrent/base/collections/hash_map.hpp>

#include <base/extend_cpp/variant_match.hpp>
#include <base/pointers/box.hpp>
#include <base/pointers/ref.hpp>

#include <hashing/component_hash.hpp>
#include <lexer/token.hpp>
#include <token_parser_core/automatic.hpp>
#include <token_parser_core/base_element.hpp>

#include <ranges>
#include <variant>

namespace dia {
	class StablePosition;
}

namespace pst {

	template<typename State>
	class PSTAutomatic;
	class PstVisitor;

	/**
	 * @brief Base Element for all of the PST elements.
	 */
	class LangElement: public tpc::Element {
		/*********************************************************
		 * Subtype definitions and friend declarations
		 ********************************************************/

	private:
		THIS_CLASS(LangElement);

	public:
		/**
		 * @brief Needed for access to element path methods.
		 */
		template<std::derived_from<LangElement>>
		friend class PST;

		/**
		 * @brief Needed for access to element path methods.
		 */
		friend class Stmt;

		template<typename X>
		friend class PSTAutomatic;
		friend class FreeAutomatic;
		friend class CloningUtils;

		struct NamedChild final {
			std::string               name;
			AccessLocked<LangElement> element;
		};

		using SubToken   = base::CRef<lexer::Token>;
		using Child      = AccessLocked<LangElement>;
		using SubElement = std::variant<SubToken, Child, NamedChild>;

	protected:
		struct InternalNamedChild final {
			std::string      name;
			Ref<LangElement> element;
		};

		using InternalChild      = Ref<LangElement>;
		using InternalSubElement = std::variant<SubToken, InternalChild, InternalNamedChild>;

		/**************************\
		|   STATIC ELEMENT DATA    |
		\**************************/

	protected:
		/**
		 * @brief Map from stable hash to lang element for all created elements.
		 * @note Used to view dependent tokens of node in the query graph and for HELIOS PST origin.
		 */
		static concurrent::ConHashMap<query::QueryStableHash, AccessLocked<LangElement>> pst_hash_map;

		/************************\
		|   LANG ELEMENT DATA    |
		\************************/

	protected:
		dia::SourcePosition source_position;
		HashType            context_hash;

		/**
		 * All of the children elements meant for generic analysis of the tree.
		 */
		std::vector<InternalSubElement> sub_elements;

		/**
		 * Parent element in PST if element is not root.
		 */
		base::Optional<AccessLocked<LangElement>> parent;

		/**
		 * The Path that uniquely identifies the
		 * element and allows to conserve some
		 * information between compilations. Has
		 * no value if it's incalculable.
		 */
		base::Optional<hashing::ComponentHash> element_path_hash;

		/**
		 * The Hash that encodes the element path and data and allows to conserve some
		 * information between compilations. Has no value if it's incalculable.
		 * @note For roots of unlock groups it is signed with the whole group, see UnlockMode.
		 */
		base::Optional<HashType> hash;

		// @TODO: #2404 We should have a RootElement that stores this information instead of storing
		// it in each element, but for now it is easier to keep it here.
		base::Optional<AdditionalRootData> additional_root_data;

		/**
		 * @brief Kind of the element.
		 * @note This is mostly for HELIOS to decide how to create scopes.
		 */
		ElementKind element_kind = ElementKind::KindNotSet;

		/**
		 * @brief The place of this element in its unlock group, set by calcUnlockGroups right
		 * after parsing. Until then every element is a GroupRoot, so nothing is given unlocked by
		 * mistake.
		 */
		UnlockMode unlock_mode = UnlockMode::GroupRoot;

		/**
		 * @brief Root of the unlock group of this element. Set for input PSTs.
		 */
		MCRef<LangElement> unlock_group_root = nullptr;

		/**
		 * @brief Marks an element of a generated PST (macro expansion, baked template).
		 *
		 * Generated PSTs never exist in source files, so they can't be inputs of incremental
		 * compilation and are not in unlock groups. Their content is fully determined by the query
		 * that generated them (all elements are signed with the hash of the whole generated tree),
		 * so unlocking them is a no-op. The dependency is carried by the generating query (and by
		 * query keys built from the signed hashes).
		 *
		 * @note Empty for now. It could hold the clone origin (see ClonedElementData), since only
		 * generated elements use it.
		 */
		struct Generated final {};

		base::Optional<Generated> generated;

		/**
		 * @brief Data of an element created by cloning another one.
		 */
		struct ClonedElementData final {
			/**
			 * @brief The element this one was cloned from. Used to find the input (source file)
			 * element a generated element originates from, see getInputOrigin.
			 */
			CRef<LangElement> origin;
		};

		base::Optional<ClonedElementData> cloned;

		/****************************************
		 * Normal Constructors
		 ****************************************/

	public:
		explicit LangElement(LangElementConstructionData state):
			  source_position(internal::getPosition(state)),
			  context_hash(internal::getContextHash(state)),
			  id(PstID::next()) {}

		LangElement(const LangElement&) = delete;
		LangElement(LangElement&&)      = delete;

		/*****************************************
		 * Position methods
		 *****************************************/

	public:
		/**
		 * @brief Position covering the whole element.
		 */
		[[nodiscard]]
		SourcePositionLocked getSourcePosition() const;

		/**
		 * @brief The stable position of an element.
		 */
		[[nodiscard]]
		dia::StablePosition getStablePosition() const;

		/**
		 * @brief Given a StablePosition of an element, returns the source position of the element.
		 */
		static dia::SourcePosition getActiveSourcePosition(
			query::Context& ctx, const dia::StablePosition& pos
		);

		/**
		 * @brief Given a StablePosition of an element, returns the source position of the element,
		 * bypasses the query graph.
		 */
		static dia::SourcePosition getActiveSourcePositionIllegalAccess(
			const dia::StablePosition& pos
		);

		/******************************************
		 * Cloning infrastructure
		 ******************************************/

	protected:
		/**
		 * @brief Cloning constructor. Should only be used by the cloning mechanism of the parser.
		 * @TODO: #2938 Change position handling
		 * @TODO: #2938 Consider what should happen with context hash
		 * @TODO: #2938 Consider what should happen with token ownership
		 */
		explicit LangElement(pst::CloneDummy, const LangElement& other):
			  source_position(other.source_position),
			  context_hash(),
			  element_kind(other.element_kind),
			  unlock_mode(other.unlock_mode),
			  generated(other.generated),
			  cloned(ClonedElementData{ .origin = &other }),
			  id(PstID::next()) {}

		/**
		 * @brief Virtual function cloneElement that calls all of the parts of cloning that need to
		 * be done.
		 *
		 * The implementation should only be defined in final elements.
		 */
		virtual CLONE_SIGNATURE() = 0;

		/**
		 * @brief A non-virtual function that is performed on each inheritance level of elements to
		 * clone the children elements.
		 */
		void cloneSubElements(const LangElement&) { return; }

	public:
		/**
		 * @brief Returns a clone of the PST subtree starting in the current element.
		 */
		[[nodiscard]]
		MBox<LangElement> clone() const;

		/*****************************************
		 * Children views
		 ****************************************/

	public:
		/**
		 * @brief View all sub-elements.
		 */
		[[nodiscard]]
		auto viewSubElements() const {
			using namespace std::views;

			constexpr auto GET_LOCKED = [](const InternalSubElement& t) -> SubElement {
				if (base::holds<InternalChild>(t)) {
					return Child(std::get<InternalChild>(t));
				} else if (base::holds<InternalNamedChild>(t)) {
					auto& [name, inter] = std::get<InternalNamedChild>(t);
					return NamedChild{ .name = name, .element = { inter } };
				} else {
					return SubToken(std::get<SubToken>(t));
				}
			};

			return std::ranges::ref_view(sub_elements) | transform(GET_LOCKED);
		}

		/**
		 * @brief View all child elements.
		 */
		[[nodiscard]]
		auto viewChildren() const {
			using namespace std::views;

			constexpr auto IS_CHILD = [](const SubElement& t) -> bool {
				return base::holds<Child>(t) || base::holds<NamedChild>(t);
			};
			constexpr auto STRIP_NAME = [](const SubElement& t) -> const Child {
				if (base::holds<NamedChild>(t))
					return std::get<NamedChild>(t).element;
				else
					return std::get<Child>(t);
			};

			return viewSubElements() | filter(IS_CHILD) | transform(STRIP_NAME);
		}

		/**
		 * @brief Unlocks all the descendants of this element, i.e. makes the calling query depend
		 * on the content of the whole PST sub-tree (this element itself is already unlocked, since
		 * the method is called through an Access).
		 *
		 * Use it in queries that read the whole sub-tree without unlocking its elements, for
		 * example by cloning it.
		 */
		void unlockWholeSubTree(query::Context& ctx) const;

		/**
		 * @brief View all child tokens.
		 */
		[[nodiscard]]
		auto viewTokens() const {
			using namespace std::views;

			// `viewSubElements()` yields temporaries, so the token is copied out, not referenced.
			constexpr auto GET_TOKEN
			    = [](const SubElement& t) -> SubToken { return std::get<SubToken>(t); };

			return viewSubElements() | filter(base::holds<SubToken, SubElement>)
			     | transform(GET_TOKEN);
		}

		/*************************************************
		 * Calculating element paths
		 ************************************************/

	public:
		[[nodiscard]]
		const hashing::ComponentHash& getElementPathHash() const {
			CORE_ASSERT(
				element_path_hash.has_value(),
				"element path not calculated for this " + elementType()
			);
			return element_path_hash.value();
		}

	protected:
		/**
		 * @brief Calculates the Element paths for children of this element, has to be overriden for
		 * elements that have unnamed children.
		 */
		virtual void calcElementPathHashRecursive();

		/**
		 * @brief Calculates Element paths for this Element and children.
		 */
		void calcElementPathHash(const hashing::ComponentHash& path) {
			// append element type to incoming ComponentHash path
			element_path_hash = hashing::ComponentHash(path, elementType());
			calcElementPathHashRecursive();
		}

		/**
		 * @brief Calculates Element paths for `access_ref` and children. A version that is visible
		 * from other elements (otherwise it would need each element would need to be a friend)
		 */
		template<typename Element>
		void calcChildPath(
			AccessInternalAnonymous<Element>& access_ref, const hashing::ComponentHash& path
		) const {
			if (auto ref = access_ref.internalMut()) ref->calcElementPathHash(path);
		}

		/**
		 * @brief Calculates Element paths for `access_ref` and children. A version that is visible
		 * from other elements (otherwise it would need each element would need to be a friend)
		 */
		template<typename Element, base::TemplateStringLiteral name>
		void calcNamedChildPath(
			AccessInternal<Element, name>& access_ref, const hashing::ComponentHash& path
		) const {
			if (auto ref = access_ref.internalMut())
				ref->calcElementPathHash(hashing::ComponentHash(path, std::string_view(name.value)));
		}

		/**
		 * @brief Calculates Element paths for `access_ref` and children. A version that is visible
		 * from other elements (otherwise it would need each element would need to be a friend)
		 */
		template<typename Element>
		void calcIndexedListChildPath(
			std::span<AccessInternalAnonymous<Element>> vec, const hashing::ComponentHash& path
		) const {
			for (usize i = 0; i < vec.size(); i++) {
				hashing::ComponentHash child_path(path, std::format("[{}]", i));
				calcChildPath(vec[i], child_path);
			}
		}

		/**
		 * @brief Calculates Element paths for a completely ordered list of statements.
		 */
		void calcOrderedListChildPath(
			std::vector<AccessInternalAnonymous<Stmt>>&, const hashing::ComponentHash&
		);

		/**********************************************
		 * Hashes and signing
		 *********************************************/

	public:
		[[nodiscard]]
		HashType getHash() const {
			CORE_ASSERT(hash.has_value(), "Hash not calculated for this: " + elementType());
			return hash.value();
		}

		/**
		 * @brief Get pst node the by stable hash. Throws on non-existent hash.
		 * @note should not be used in query, currently used by by `queryPositionDependencies`
		 * machinery for test/insight purposes.
		 */
		[[nodiscard]]
		static AccessLocked<LangElement> getByStableHash(query::QueryStableHash stable_hash);

	protected:
		/**
		 * @brief Calculates the hashes recursively for the element and all children.
		 */
		void calcHashRecursive();

		/**
		 * @brief Calculates and sets the hash for this element, can be modified to change between
		 * stable and unstable hashes.
		 */
		void calcHash();

		/**
		 * @brief Puts the element in the global hash map, should be called at the end of hash
		 * calculation. Separated from `calcHash` to allow for different hash calculation strategies.
		 */
		void putInPSTHashHashMap();

		/**
		 * @brief Calls `putInPSTHashHashMap` recursively for this element and all children.
		 */
		void putInPSTHashHashMapRecursive();

		/**
		 * @brief Calculates the whole hash for the element including common parts like path and
		 * element type. Can be overriden for specific parent elements that add common information.
		 */
		[[nodiscard]]
		HashAlg calcStableHash() const;

		/**
		 * @brief Calculates the signature of the whole PST sub-tree. Assumes the hashes are already
		 * calculated.
		 * @param partial_hash partial hash to add the signature to
		 */
		void calcSignature(HashAlg& partial_hash) const;

		/**
		 * @brief Signs the hashes of the whole PST sub-tree with given signature.
		 */
		void signGenerated(const HashType& signature);

		/**
		 * @brief Marks the whole PST sub-tree as generated (see Generated).
		 */
		void markGeneratedRecursive();

		/**
		 * @brief Calculates the unlock groups of this sub-tree (see UnlockMode,
		 * unlock_grouping.hpp), with this element as the root of a group, and signs every element
		 * with its group. Assumes the hashes are already calculated.
		 */
		void calcUnlockGroups();


		/**
		 * @brief Decides the unlock mode of this element and adds it and its sub-tree to the
		 * unlock group with the given root, recursively starting new groups at group roots.
		 */
		void calcUnlockGroupsRecursive(
			CRef<LangElement>              group_root,
			HashAlg&                       group_hash,
			std::vector<Ref<LangElement>>& group_elements,
			UnlockGroupScope               scope
		);


		/**
		 * @brief Used to add additional data that is generic to multiple elements for example in
		 * Stmt.
		 */
		virtual HashAlg& addGenericDataToHash(HashAlg& partial_hash) const;

		/**
		 * @brief Adds the element specific information to the hash (Not generic ones such as number
		 * of attributes or path). Should be overriden for each element.
		 * @important Each implementation has to return the same reference it received (similar to
		 * `<<` operator).
		 */
		virtual HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const = 0;

		/*******************************************
		 * Element construction methods
		 ******************************************/

	protected:
		void addToken(const lexer::Token& token);
		void addToken(const Box<lexer::Token>& token);
		void addToken(CRef<lexer::Token> token);

		template<std::derived_from<LangElement> El>
		void addChild(MRef<El> el) {
			auto opt = el.toOpt();
			if (opt) addChild(opt.value());
		}

		void addChild(MRef<LangElement> child);

		template<typename T>
		void addChild(MBox<T>& child) {
			addChild(child.refMut());
		}

		template<std::derived_from<LangElement> El>
		void addNamedChild(const std::string& name, MRef<El> el) {
			auto opt = el.toOpt();
			if (opt) addNamedChild(name, opt.value());
		}

		void addNamedChild(const std::string& name, MRef<LangElement> child);

		template<typename T>
		void addNamedChild(const std::string& name, MBox<T>& child) {
			addNamedChild(name, child.refMut());
		}

		/**
		 * @brief Updates the position to include the end of the given position.
		 */
		void setLastToken(dia::SourcePosition pos);

		/**
		 * @brief Updates the position to include the beginning of the given position.
		 */
		void setFirstToken(dia::SourcePosition pos);

		void setParent(Ref<LangElement> parent) { this->parent = { parent }; }

		/**
		 * @brief Sets the additional root data for this element.
		 * @note This should only be used for root elements of the PST.
		 */
		void setAdditionalRootData(AdditionalRootData data);

		/****************************************
		 * Misc
		 ****************************************/

	public:
		[[nodiscard]]
		PstID getID() const {
			return id;
		}

		/**
		 * @brief Returns the element of an input (source file) PST that this element originates
		 * from: the element itself for input elements, the clone source for baked templates, the
		 * `expand` statement for macro expansions (recursively). Empty if it can't be determined.
		 *
		 * @note Not tracked by the query framework (like illegalAccess). Results that are cached on
		 * disk should refer to input elements only, since generated PSTs are not recreated when
		 * the result is loaded from disk.
		 */
		[[nodiscard]]
		MCRef<LangElement> getInputOrigin() const;

		/**
		 * @brief getInputOrigin for an element given by its stable hash. Returns the hash itself if
		 * the element is unknown or has no input origin.
		 */
		[[nodiscard]]
		static query::QueryStableHash getInputOriginHash(query::QueryStableHash stable_hash);

		/**
		 * @brief Whether the element belongs to a generated PST, see Generated.
		 */
		[[nodiscard]]
		bool isGenerated() const {
			return generated.has_value();
		}

		/**
		 * @brief Whether the hash is final: signed with the unlock group (input PSTs) or with the
		 * generated tree (generated PSTs).
		 */
		[[nodiscard]]
		bool isHashFinal() const {
			return isGenerated() || unlock_group_root != nullptr;
		}

		/**
		 * @brief The place of this element in its unlock group.
		 */
		[[nodiscard]]
		UnlockMode getUnlockMode() const {
			return unlock_mode;
		}

		/**
		 * @brief Hash of the root of the unlock group this element belongs to, i.e. the PST access
		 * side input key registered when the element is unlocked. Only for elements of input PSTs.
		 */
		[[nodiscard]]
		HashType getUnlockGroupHash() const;

		/**
		 * @brief All elements of the unlock group rooted at this element: this element and all its
		 * GroupSubElement descendants, not crossing other group roots.
		 * @note Not tracked by the query framework, used for insight (code dependencies).
		 */
		[[nodiscard]]
		std::vector<CRef<LangElement>> getUnlockGroupElements() const;

		/**
		 * @brief Whether this element is the root of an unlock group of an input PST, so its hash
		 * is a PST access side input key.
		 */
		[[nodiscard]]
		bool isUnlockGroupRoot() const {
			return unlock_group_root == CRef<LangElement>(this);
		}

		/**
		 * @return Whether an element is just a statement aggregate.
		 * As of 6.11.2026 there are 3 statement aggregates:
		 * * CodeBlock
		 * * CodeBlockOrStmt (Both of the versions)
		 * * TopLevel
		 */
		[[nodiscard]]
		virtual bool isStatementAggregate() const {
			return false;
		}

		/**
		 * @return if element is a statements
		 */
		[[nodiscard]]
		virtual bool isStatement() const {
			return false;
		}

		[[nodiscard]]
		base::Optional<AccessLocked<LangElement>> getParent() const;

		/**
		 * @brief Returns a string describing the element type.
		 *
		 * Mostly used for printing errors, visualization and calculating element paths and hashes.
		 */
		[[nodiscard]]
		std::string elementType() const override {
			return "Element";
		}

		/**
		 * @brief Returns the kind of the element.
		 * This is mostly to decide how HELIOS will create scopes for this element.
		 * We might change it to "ScopeKind" in the future.
		 * For now we keep logic of deciding on ScopeKinds in HELIOS
		 * for consistency.
		 */
		/**
		 * @brief Whether the element type sets its kind (not all of them do), so getElementKind
		 * can be called.
		 */
		[[nodiscard]]
		bool isElementKindSet() const {
			return element_kind != ElementKind::KindNotSet;
		}

		[[nodiscard]]
		ElementKind getElementKind() const {
			CORE_ASSERT(
				element_kind != ElementKind::KindNotSet,
				base::strConcat("Element kind not set. Element type: ", elementType())
			);
			return element_kind;
		}

		virtual void acceptVisitor(PstVisitor& visitor) const;

		[[nodiscard]]
		const AdditionalRootData& getAdditionalRootData() const {
			CORE_ASSERT(additional_root_data.has_value(), "Element has no additional root data");
			return additional_root_data.value();
		}

		/**
		 * @brief Returns whether the element has additional root data.
		 * @TODO: #3892 Remove this in favor of some kind of having more proper
		 * knowledge of PST origin (bake/expand/user/etc).
		 * This is currently used to hack-in the check for whether a template is baked or not, which
		 * is not a good solution.
		 */
		[[nodiscard]]
		bool hasAdditionalRootData() const {
			return additional_root_data.has_value();
		}

	protected:
		void dprintPrefix(std::ostream& out) const override {
			tpc::Element::dprintPrefix(out);
			out << R"("position": )";
			source_position.printToJson(out);
			out << ", ";
		}

	private:
		PstID id = PstID::next();
	};

}
