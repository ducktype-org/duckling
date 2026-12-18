// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/collections/optional.hpp>
#include <base/comptime/template_string.hpp>
#include <base/pointers/box.hpp>
#include <base/pointers/ref.hpp>

#include <query_framework/context/context_fd.hpp>
#include <query_framework/utils/query_hash.hpp>
#include <token_parser_core/debug_print.hpp>

#include <utility>
#include <variant>

namespace pst {
	class LangElement;

	/**
	 * @brief Wrapper for a reference to pst that allows access, it should never be passed between
	 * different queries.
	 */
	template</*std::derived_from<LangElement>*/ typename Element>
	class Access final {
	private:
		template</*std::derived_from<LangElement>*/ typename E>
		friend class AccessLocked;
		template</*std::derived_from<LangElement>*/ typename E>
		friend class Access;
		template</*std::derived_from<LangElement>*/ typename E>
		friend class AccessMaybeLocked;
		friend Element;

		CRef<Element> ref;

		Access(CRef<Element> ref): ref(ref) {}

		Access(const Element& ref): ref(&ref) {}

	public:
		Access()               = delete;
		Access(const Access&)  = default;
		Access(Access&& other) = default;

		template<typename E>
		Access& operator=(Access<E>&& oth) noexcept {
			ref = std::move(oth).ref;
			return *this;
		}

		template<typename T>
		Access(Access<T>&& other): ref(std::move(other).ref) {}

		template<typename E>
		Access(const Access<E>& other) noexcept: ref(other.ref) {}

		/**
		 * @brief This should be fine for now, casting might end up as null which would be
		 * potentially bad for knowing about accesses
		 */
		template<typename T>
		base::Optional<Access<T>> dynamicCast() const {
			if (auto ptr = dynamic_cast<const T*>(&*ref))
				return { { ptr } };
			else
				return {};
		}

		EXPOSE_REF_INTERFACE(ref)
	};

	namespace internal {
		/**
		 * @brief Notification to context About the access to an element.
		 * @note It relies on the element's stable hash, which is essential for incremental
		 * compilation.
		 */
		void notifyContext(query::Context& ctx, query::QueryStableHash stable_hash);
		/**
		 * @brief Notification to context about unlocking the element. Depending on the element's
		 * UnlockMode it registers a PST access side input or does nothing.
		 */
		void notifyUnlock(query::Context& ctx, const LangElement& element);
		/**
		 * @brief Some smart throw about bad access(unsafe access of non-null) based on context.
		 */
		void notifyBadAccess(query::Context&);
		/**
		 * @brief Whether unlocking the element is covered by unlocking its parent: the element
		 * belongs to the unlock group of its parent (Transparent), or unlocking it is a no-op
		 * (Generated). See UnlockMode.
		 */
		bool isCoveredByParentUnlock(const LangElement& element);
	}

	/**
	 * @brief Wrapper for an optional reference to pst that doesn't allow for normal access without
	 * passing context.
	 *
	 * @note The access is still allowed with illegalAccess but it should only be used outside of
	 * the normal query framework unless for debuging access.
	 */
	template</*std::derived_from<LangElement>*/ typename Element>
	class AccessLocked final {
	private:
		MCRef<Element> ref;

		template</*std::derived_from<LangElement>*/ typename E>
		friend class AccessInternalAnonymous;
		template</*std::derived_from<LangElement>*/ typename E, base::TemplateStringLiteral name>
		friend class AccessInternal;
		template</*std::derived_from<LangElement>*/ typename E>
		friend class AccessLocked;
		template</*std::derived_from<LangElement>*/ typename E>
		friend class AccessMaybeLocked;
		friend class LangElement;
		template</*std::derived_from<LangElement>*/ typename T>
		friend struct GenericPSTQueryKey;

		AccessLocked(MCRef<Element> ref): ref(ref) {}

	public:
		AccessLocked()                    = delete;
		AccessLocked(const AccessLocked&) = default;
		AccessLocked(AccessLocked&&)      = default;

		template<typename E>
		AccessLocked(const Access<E> oth) noexcept: ref(oth.ref) {}

		template<typename T>
		AccessLocked(const AccessLocked<T> other) noexcept: ref(other.ref) {}

		/**
		 * @brief Access that doesn't require passing context. It should only be used outside of
		 * queries unless for debuging purposes
		 */
		auto illegalAccess() const {
			return ref.toOpt().map([](CRef<Element> ref) -> Access<Element> { return { ref }; });
		}

		/**
		 * @brief This should be fine for now, casting might end up as null which would be
		 * potentially bad for knowing about accesses.
		 */
		template<typename T>
		AccessLocked<T> dynamicCast() const {
			return { { dynamic_cast<const T*>(&*ref) } };
		}

		/**
		 * @brief Unlock an access safely returning an optional. Notifies the query framework about
		 * the access.
		 */
		base::Optional<Access<Element>> unlockOpt(query::Context& ctx) const {
			if (ref.toOpt().has_value()) internal::notifyUnlock(ctx, *this->ref);
			return ref.toOpt().map([](CRef<Element> ref) -> Access<Element> { return { ref }; });
		}

		/**
		 * @brief Unlock an access unsafely. Notifies the query framework about the access and
		 * throws if the element was null.
		 */
		Access<Element> unlock(query::Context& ctx) const {
			if (!ref.toOpt()) internal::notifyBadAccess(ctx);
			internal::notifyUnlock(ctx, *this->ref);
			return { ref.toOpt().value() };
		}

		template<typename E>
		AccessLocked& operator=(const Access<E>& oth) noexcept {
			ref = oth.ref;
			return *this;
		}

		template<typename E>
		AccessLocked& operator=(AccessLocked<E>&& oth) noexcept {
			ref = std::move(oth).ref;
			return *this;
		}
	};

	/**
	 * @brief Access to a PST element that is either already unlocked (Access) or still locked
	 * (AccessLocked). Element getters return it (see `giveMaybeLocked`).
	 *
	 * A getter is called on an unlocked element, so the current query already depends on the
	 * unlock group of that element. A child in the same group (see UnlockMode) is given unlocked,
	 * and using it does not notify the query framework again. Other children are given locked.
	 *
	 * @important Like Access, an unlocked AccessMaybeLocked is only valid in the current query.
	 * Use `asLocked()` to store it or to pass it to another query, e.g. in a query key.
	 */
	template</*std::derived_from<LangElement>*/ typename Element>
	class AccessMaybeLocked final {
	private:
		std::variant<AccessLocked<Element>, Access<Element>> access;

		template</*std::derived_from<LangElement>*/ typename E>
		friend class AccessMaybeLocked;
		template</*std::derived_from<LangElement>*/ typename E>
		friend class AccessInternalAnonymous;
		template</*std::derived_from<LangElement>*/ typename E, base::TemplateStringLiteral name>
		friend class AccessInternal;

		/**
		 * @brief Access to a child of an unlocked element: unlocked if unlocking the child is
		 * covered by unlocking its parent.
		 */
		static AccessMaybeLocked ofChild(MCRef<Element> ref) {
			if (auto child = ref.toOpt(); child && internal::isCoveredByParentUnlock(*child.value()))
				return Access<Element>(child.value());
			return AccessLocked<Element>(ref);
		}

	public:
		AccessMaybeLocked()                         = delete;
		AccessMaybeLocked(const AccessMaybeLocked&) = default;
		AccessMaybeLocked(AccessMaybeLocked&&)      = default;

		template<typename E>
		AccessMaybeLocked(const AccessLocked<E>& locked) noexcept:
			  access(std::in_place_index<0>, locked) {}

		template<typename E>
		AccessMaybeLocked(const Access<E>& unlocked) noexcept:
			  access(std::in_place_index<1>, unlocked) {}

		template<typename E>
		AccessMaybeLocked(const AccessMaybeLocked<E>& other) noexcept:
			  access(std::visit(
				  [](const auto& acc) -> AccessMaybeLocked { return acc; }, other.access
			  ).access) {}

		// AccessLocked and Access are not assignable, so assignment re-creates the variant.
		AccessMaybeLocked& operator=(const AccessMaybeLocked& other) {
			if (const auto* unlocked = std::get_if<1>(&other.access))
				access.template emplace<1>(*unlocked);
			else
				access.template emplace<0>(std::get<0>(other.access));
			return *this;
		}

		AccessMaybeLocked& operator=(AccessMaybeLocked&& other) noexcept {
			return *this = std::as_const(other);
		}

		/**
		 * @brief Whether the element is already unlocked, so `unlock` does not notify the query
		 * framework.
		 */
		[[nodiscard]]
		bool isUnlocked() const {
			return access.index() == 1;
		}

		/**
		 * @brief Forgets that the element is unlocked, so it can be stored or passed to another
		 * query.
		 */
		[[nodiscard]]
		AccessLocked<Element> asLocked() const {
			return std::visit([](const auto& acc) -> AccessLocked<Element> { return acc; }, access);
		}

		template<typename E>
		operator AccessLocked<E>() const {
			return asLocked();
		}

		/**
		 * @brief Access that doesn't require passing context, see AccessLocked::illegalAccess.
		 */
		base::Optional<Access<Element>> illegalAccess() const {
			if (const auto* unlocked = std::get_if<1>(&access)) return *unlocked;
			return std::get<0>(access).illegalAccess();
		}

		/**
		 * @brief Same as AccessLocked::dynamicCast, keeps the access unlocked if it was.
		 */
		template<typename T>
		AccessMaybeLocked<T> dynamicCast() const {
			if (const auto* unlocked = std::get_if<1>(&access)) {
				if (auto cast = unlocked->template dynamicCast<T>()) return cast.value();
			}
			return asLocked().template dynamicCast<T>();
		}

		/**
		 * @brief Unlocks safely, see AccessLocked::unlockOpt. Notifies the query framework only if
		 * the element is still locked.
		 */
		base::Optional<Access<Element>> unlockOpt(query::Context& ctx) const {
			if (const auto* unlocked = std::get_if<1>(&access)) return *unlocked;
			return std::get<0>(access).unlockOpt(ctx);
		}

		/**
		 * @brief Unlocks unsafely, see AccessLocked::unlock. Notifies the query framework only if
		 * the element is still locked.
		 */
		Access<Element> unlock(query::Context& ctx) const {
			if (const auto* unlocked = std::get_if<1>(&access)) return *unlocked;
			return std::get<0>(access).unlock(ctx);
		}
	};

	/**
	 * @brief AccessMaybeLocked::asLocked for an optional access.
	 */
	template<typename Element>
	base::Optional<AccessLocked<Element>> asLocked(const base::Optional<AccessMaybeLocked<Element>>& access) {
		return access.map([](const AccessMaybeLocked<Element>& acc) { return acc.asLocked(); });
	}

	/**
	 * @brief Wrapper for an optional pst box. It should only be used inside of pst as a way to
	 * store elements.
	 */
	template</*std::derived_from<LangElement>*/ typename Element>
	class AccessInternalAnonymous final {
	private:
		MBox<Element> box;

		template<typename E>
		friend class AccessInternalAnonymous;

		template<typename State>
		friend class PSTAutomatic;
		friend class FreeAutomatic;
		friend class CloningUtils;

		template<std::derived_from<LangElement>>
		friend class PST;

		template<typename E>
		AccessInternalAnonymous& operator=(AccessInternalAnonymous<E>&& oth) noexcept {
			box = std::move(oth).box;
			return *this;
		}

		template<typename E>
		AccessInternalAnonymous& operator=(MBox<E>&& mbox) noexcept {
			box = std::move(mbox);
			return *this;
		}

		AccessInternalAnonymous(MBox<Element>&& box): box(std::move(box)) {}

	public:
		AccessInternalAnonymous()                               = default;
		AccessInternalAnonymous(const AccessInternalAnonymous&) = delete;
		AccessInternalAnonymous(AccessInternalAnonymous&&)      = default;

		AccessInternalAnonymous(std::nullptr_t): box(nullptr) {}

		/**
		 * @brief Create a locked access from internal access, meant to be used in getters in pst to
		 * return locked accesses.
		 */
		AccessLocked<Element> give() const { return { box.ref() }; }

		/**
		 * @brief Like give, but the result is already unlocked if the element belongs to the
		 * unlock group of its parent (see AccessMaybeLocked). Meant for getters, which are called
		 * on unlocked elements.
		 */
		AccessMaybeLocked<Element> giveMaybeLocked() const {
			return AccessMaybeLocked<Element>::ofChild(box.ref());
		}

		/**
		 * @brief For internal usage of an Element, the alternative is to make Element a friend of
		 * AccessInternal but it allows for easier access leaks.
		 */
		MCRef<Element> internal() const { return box.ref(); }

		/**
		 * @brief For internal usage of an Element, mutable version
		 */
		MRef<Element> internalMut() { return box.refMut(); }
	};

	/**
	 * @brief Wrapper for an optional pst box. It should only be used inside of pst as a way to
	 * store elements.
	 *
	 * @tparam name Child name used for automatization.
	 */
	template</*std::derived_from<LangElement>*/ typename Element, base::TemplateStringLiteral name>
	class AccessInternal final {
	private:
		MBox<Element> box;

		template<typename, base::TemplateStringLiteral>
		friend class AccessInternal;

		template<typename State>
		friend class PSTAutomatic;
		friend class FreeAutomatic;
		friend class CloningUtils;

		template<typename E>
		AccessInternal& operator=(AccessInternal<E, name>&& oth) noexcept {
			box = std::move(oth).box;
			return *this;
		}

		template<typename E>
		AccessInternal& operator=(MBox<E>&& mbox) noexcept {
			box = std::move(mbox);
			return *this;
		}

	public:
		AccessInternal()                      = default;
		AccessInternal(const AccessInternal&) = delete;
		AccessInternal(AccessInternal&&)      = default;

		AccessInternal(MBox<Element>&& box): box(std::move(box)) {}

		/**
		 * @brief Create a locked access from internal access, meant to be used in getters in pst to
		 * return locked accesses.
		 */
		AccessLocked<Element> give() const { return { box.ref() }; }

		/**
		 * @brief Like give, but the result is already unlocked if the element belongs to the
		 * unlock group of its parent (see AccessMaybeLocked). Meant for getters, which are called
		 * on unlocked elements.
		 */
		AccessMaybeLocked<Element> giveMaybeLocked() const {
			return AccessMaybeLocked<Element>::ofChild(box.ref());
		}

		/**
		 * @brief For internal usage of an Element, the alternative is to make Element a friend of
		 * AccessInternal but it allows for easier access leaks.
		 */
		MCRef<Element> internal() const { return box.ref(); }

		/**
		 * @brief For internal usage of an Element, mutable version
		 */
		MRef<Element> internalMut() const { return box.refMut(); }
	};

	/**
	 * @brief Special null aware dprint that simplifies pst dprint functions. Shouldn't be used
	 * outside of them.
	 */
	template<typename T>
	void nullAwareDprint(const AccessInternalAnonymous<T>& acc, std::ostream& out) {
		tpc::nullAwareDprint(acc.internal(), out);
	}

	template<typename T, base::TemplateStringLiteral name>
	void nullAwareDprint(const AccessInternal<T, name>& acc, std::ostream& out) {
		tpc::nullAwareDprint(acc.internal(), out);
	}
}

/**
 * @brief Macro that defines a named child field with the name the same as the field name.
 */
#define NAMED_CHILD(name, Type) AccessInternal<Type, #name> name
/**
 * @brief Macro that defines an optional named child field with the name the same as the field name.
 */
#define NAMED_CHILD_OPT(name, Type) base::Optional<AccessInternal<Type, #name>> name

#define VISITOR_ACCESS_METHOD_INTERFACE(type) void visit##type(pst::Access<type>)

/**
 * @brief Macro to create a visitor that uses accesses as arguments passed to visitors.
 */
#define MAKE_ACCESS_VISITOR(name, ...) \
	MAKE_VISITOR_CUSTOM_INTERFACE(name, VISITOR_ACCESS_METHOD_INTERFACE, __VA_ARGS__)
