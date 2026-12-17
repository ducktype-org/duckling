// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file rules.cpp
 * @brief Every rule of what coerces into what, and `QueryValueTypeCoercion`, which answers with
 * them.
 */

#include "../queries/types.hpp"
#include "../read_only_view.hpp"
#include "../types.hpp"
#include "best_coercion.hpp"
#include "passing.hpp"
#include "queries.hpp"
#include "reference_coercion.hpp"

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <algorithm>
#include <ranges>
#include <utility>
#include <vector>

namespace compiler::tsh::coercions {
	namespace {
		ValueTypeCoercion refused(
			const ValueType<>&                source,
			const ValueType<>&                target,
			CoercionFailure                   reason,
			std::vector<CoercionError::Cause> causes = {}
		) {
			return ValueTypeCoercion::refusedCoercion(
				source,
				CoercionError{
					.reason = std::move(reason),
					.source = source,
					.target = target,
					.causes = std::move(causes),
				}
			);
		}

		ValueTypeCoercion accepted(CoercionNode node) {
			const ValueType<> source = node.source;
			return ValueTypeCoercion::successfulCoercion(source, std::move(node));
		}

		base::CRef<ValueTypeCoercion> planPart(
			query::Context& ctx, const ValueType<>& source, const ValueType<>& target
		) {
			return ctx.query<QueryValueTypeCoercion>({ source, target });
		}

		/**
		 * A node about coercing @p source into @p target that has not done anything yet.
		 */
		CoercionNode startNode(const ValueType<>& source, const ValueType<>& target) {
			return CoercionNode{
				.source = source,
				.target = target,
				.steps  = {},
				.rank   = CoercionRank::identity(),
			};
		}

		/**
		 * @brief Inserts a `HandOver` step into @p node if the value needs it.
		 */
		void handOver(query::Context& ctx, CoercionNode& node) {
			const ValueType<> value = node.current();

			// @TODO: #1711  A function type does not know whether it is trivially copyable yet and
			// throws NYI. Remove this edge case.
			const bool copied_by_bytes
			    = value.getType().getKind() != Kind::Function && isCopiedByBytes(ctx, value);

			// Whether the copy may take a `ref mut` out of a read-only view depends on where the
			// value comes from, so it is decided for the `HandOver` which we have to insert.
			// A `ref` read through a read-only view was already made read-only, so only a direct
			// value may still carry one out of a read-only view.
			const bool may_copy_write_access
			    = value.getRefKind() == ReferenceKind::Direct and value.copyCarriesRefSliceMut(ctx);
			if (copied_by_bytes and not may_copy_write_access) return;

			node.append({ .kind = coercion_step::HandOver{}, .result = value });
		}

		/**
		 * @brief The value is taken and turned into a value of @p target by @p conversion.
		 */
		ValueTypeCoercion converted(
			query::Context&    ctx,
			const ValueType<>& source,
			const ValueType<>& target,
			CoercionStep::Kind conversion
		) {
			CoercionNode node = startNode(source, target);
			handOver(ctx, node);
			node.append({ .kind = std::move(conversion), .result = target });
			return accepted(std::move(node));
		}

		/**
		 * @brief A `void` is retyped into whatever the location is.
		 */
		ValueTypeCoercion retypeVoid(const ValueType<>& source, const ValueType<>& target) {
			CoercionNode node = startNode(source, target);

			// `void` into `void`/`imm void` is an identity and should rank with identity, not
			// `RetypeVoid` which is the worst rank.
			const bool is_identity = source.getType() == target.getType()
			                      && source.getRefKind() == target.getRefKind();

			if (not is_identity)
				node.append({ .kind = coercion_step::RetypeVoid{}, .result = target });
			return accepted(std::move(node));
		}

		/**
		 * @brief The location keeps a reference kind.
		 *
		 * Nothing converts behind a reference. The only allowed change is a view access relax (`ref
		 * mut T` -> `ref T`).
		 */
		ValueTypeCoercion keepReference(
			query::Context& ctx, const ValueType<>& source, const ValueType<>& target
		) {
			// Refuse implicit `ref`/`box`.
			if (not referenceCoercionRule(source.getRefKind(), target.getRefKind()).isLegal())
				return refused(source, target, coercion_error::IncompatibleTypes{});
			// Refuse coercions with different underlying types.
			if (source.getType() != target.getType())
				return refused(source, target, coercion_error::IncompatibleTypes{});

			const auto source_access = source.getViewAccess();
			const auto target_access = target.getViewAccess();
			if (source_access == ViewAccess::ReadOnly and target_access == ViewAccess::ReadWrite)
				return refused(source, target, coercion_error::ViewAccessMismatch{});

			// A `box` is copied or moved, a `ref` is only rebound.
			CoercionNode node = startNode(source, target);
			handOver(ctx, node);
			if (source_access != target_access)
				node.append({ .kind = coercion_step::ViewAccessRelax{}, .result = target });
			return accepted(std::move(node));
		}

		/**
		 * @brief The value is packed as an alternative of a variant.
		 *
		 * Every variant alternative is asked about how well the value matches this alternative.
		 * Then either the best one is picked, ambiguity is reported or no alternative matched.
		 */
		ValueTypeCoercion packIntoVariant(
			query::Context& ctx, const ValueType<>& source, const ValueType<>& target
		) {
			const VariantAbstractType       variant{ target.getType() };
			const std::vector<ValueType<>>& alternatives = variant.getUnderlyingTypes();

			std::vector<Candidate>            candidates;
			std::vector<CoercionError::Cause> refusals;

			for (const auto& [index, alternative]:
			     std::views::zip(std::views::iota(0u), alternatives)) {
				const base::CRef<ValueTypeCoercion> into = planPart(ctx, source, alternative);

				if (into->isRefused()) {
					refusals.push_back(
						{
							.at    = { .in = CoercionPath::In::Alternative, .index = index },
							.error = into->getError(),
						}
					);
					continue;
				}

				candidates.push_back({ .id = index, .rank = into->getRank() });
			}

			const CandidateChoice choice = bestCoercion(candidates);

			variant_match(choice) {
				variant_case_novalue(candidate_choice::NoCandidate) {
					return refused(
						source, target, coercion_error::IncompatibleTypes{}, std::move(refusals)
					);
				}
				variant_case(candidate_choice::Tied, tied) {
					return refused(
						source,
						target,
						coercion_error::AmbiguousCoercion{ .candidates = tied.candidates }
					);
				}
				variant_case(candidate_choice::Chosen, chosen) {
					// The value is coerced into the alternative and then packed.
					CoercionNode node = planPart(ctx, source, alternatives[chosen.id])->getRoot();
					node.target       = target;
					node.append(
						{
							.kind   = coercion_step::VariantPack{ .alternative = chosen.id },
							.result = target,
						}
					);
					return accepted(std::move(node));
				}
			}

			CORE_UNREACHABLE();
		}

		/**
		 * @brief The source is a `ref/`box` while the target is not. The pointee must be first read
		 * out and then coerced.
		 */
		ValueTypeCoercion readThroughReference(
			query::Context& ctx, const ValueType<>& source, const ValueType<>& target
		) {
			// Check if we can coerce the derefed type.
			const bool read_only_ref = source.getRefKind() == ReferenceKind::Ref
			                       and source.getViewAccess() == ViewAccess::ReadOnly;
			// What is read through a read-only reference is seen as read-only so we have to degrade
			// the accesses.
			const ValueType<> pointee = read_only_ref
			                              ? withReadOnlyRefs(ctx, source.getPointeeValueType())
			                              : source.getPointeeValueType();
			const base::CRef<ValueTypeCoercion> rest = planPart(ctx, pointee, target);

			if (rest->isRefused()) {
				CoercionError error = rest->getError();
				error.source        = source;
				return ValueTypeCoercion::refusedCoercion(source, std::move(error));
			}

			// Now create the coercion plan.
			CoercionNode node = startNode(source, target);
			node.append({ .kind = coercion_step::Deref{}, .result = pointee });
			for (const CoercionStep& step: rest->getRoot().steps) node.append(step);
			return accepted(std::move(node));
		}

		/**
		 * @brief The source is implicitly taken by `ref`. The reference is then coerced into the
		 * target.
		 */
		ValueTypeCoercion takeByRef(
			query::Context&    ctx,
			const ValueType<>& source,
			const ValueType<>& target,
			const CoercionMode mode
		) {
			// We take an implicit reference to a value. We decide whether it's writable or not
			// based on the mode, so we pick a good rank for it. For more info, see the comment in
			// `ownership.cpp::coercionOf()`
			const ValueType<> referenced = source.toRef(
				mode == CoercionMode::ImplicitReadOnlyRefOf ? ViewAccess::ReadOnly
				                                            : ViewAccess::ReadWrite
			);
			const base::CRef<ValueTypeCoercion> rest = planPart(ctx, referenced, target);

			if (rest->isRefused()) {
				CoercionError error = rest->getError();
				error.source        = source;
				return ValueTypeCoercion::refusedCoercion(source, std::move(error));
			}

			CoercionNode node = startNode(source, target);
			node.append({ .kind = coercion_step::RefOf{}, .result = referenced });
			for (const CoercionStep& step: rest->getRoot().steps) node.append(step);
			return accepted(std::move(node));
		}

		/**
		 * @brief A composite that is rebuilt out of its parts, each coerced on its own.
		 */
		ValueTypeCoercion coerceElementwise(
			query::Context&                 ctx,
			const ValueType<>&              source,
			const ValueType<>&              target,
			const std::vector<ValueType<>>& source_parts,
			const std::vector<ValueType<>>& target_parts
		) {
			std::vector<CoercionNode>         parts;
			std::vector<CoercionError::Cause> refusals;
			parts.reserve(source_parts.size());

			for (const auto& [index, from, into]:
			     std::views::zip(std::views::iota(0u), source_parts, target_parts)) {
				const base::CRef<ValueTypeCoercion> part = planPart(ctx, from, into);

				if (part->isRefused()) {
					refusals.push_back(
						{
							.at    = { .in = CoercionPath::In::Component, .index = index },
							.error = part->getError(),
						}
					);
					continue;
				}

				parts.push_back(part->getRoot());
			}

			if (not refusals.empty())
				return refused(
					source, target, coercion_error::SubPartRefused{}, std::move(refusals)
				);

			CoercionNode node = startNode(source, target);

			// OPT: A composite none of whose parts changes at runtime, like `(ptr mut i32, box
			// i32)` into `(ptr i32, box i32)`, is only seen as the other type. It is handed over
			// and the access of its views relaxed as a whole, rather then rebuilt for nothing.
			const auto only_relaxes_view_access = [](const CoercionNode& part) {
				return std::ranges::all_of(part.steps, [](const CoercionStep& step) {
					return v_matches(
						step.kind, coercion_step::HandOver, coercion_step::ViewAccessRelax
					);
				});
			};

			if (std::ranges::all_of(parts, only_relaxes_view_access)) {
				handOver(ctx, node);
				node.append({ .kind = coercion_step::ViewAccessRelax{}, .result = target });
				return accepted(std::move(node));
			}

			node.append(
				{
					.kind   = coercion_step::Elementwise{ .parts = std::move(parts) },
					.result = target,
				}
			);
			return accepted(std::move(node));
		}

		/// A tuple is rebuilt into a tuple of as many components, and a tuple of types is read as a
		/// tuple type.
		ValueTypeCoercion tupleRule(
			query::Context& ctx, const ValueType<>& source, const ValueType<>& target
		) {
			const TupleAbstractType         source_tuple{ source.getType() };
			const std::vector<ValueType<>>& components = source_tuple.getComponents();

			if (target.getType().getKind() == Kind::Meta) {
				// A tuple can be coerced into a type of all of it's components can be coerced into
				// a type. This includes `(ref type, type) -> type`.

				// OPT: A tuple of direct types, units and such tuples is a type as it is. We just
				// lift it.
				if (source_tuple.isTupleOfTypes())
					return converted(ctx, source, target, coercion_step::LiftToType{});

				// A more complex coercion like `(ref type, ())`. We coerce it into a tuple of types
				// first and then lift it. If this fails the error names the components that can't
				// be coerced to a type.
				const auto tuple_of_types = ValueType<>::direct(
					ctx.query<QueryTupleType>({ std::vector(components.size(), target) })
				);
				const base::CRef<ValueTypeCoercion> into_types
				    = planPart(ctx, source, tuple_of_types);

				if (into_types->isRefused()) {
					CoercionError error = into_types->getError();
					error.target        = target;
					return ValueTypeCoercion::refusedCoercion(source, std::move(error));
				}

				CoercionNode node = into_types->getRoot();
				node.target       = target;
				node.append({ .kind = coercion_step::LiftToType{}, .result = target });
				return accepted(std::move(node));
			}

			if (target.getType().getKind() != Kind::Tuple)
				return refused(source, target, coercion_error::IncompatibleTypes{});

			const TupleAbstractType         target_tuple{ target.getType() };
			const std::vector<ValueType<>>& targets = target_tuple.getComponents();
			if (targets.size() != components.size())
				return refused(source, target, coercion_error::IncompatibleTypes{});

			return coerceElementwise(ctx, source, target, components, targets);
		}

		/// A function converts to another one when the result and every parameter do.
		ValueTypeCoercion functionRule(const ValueType<>& source, const ValueType<>& target) {
			if (target.getType().getKind() != Kind::Function)
				return refused(source, target, coercion_error::IncompatibleTypes{});

			const FunctionAbstractType from = source.getType();
			const FunctionAbstractType to   = target.getType();

			if ((not from.isPure() && to.isPure()) || from.getFunctionKind() != to.getFunctionKind()
			    || from.getParameterTypes().size() != to.getParameterTypes().size())
				return refused(source, target, coercion_error::IncompatibleTypes{});

			return refused(source, target, coercion_error::NotImplemented{});
		}

		/// An integer widens and never drops the sign.
		bool integerWidens(const AbstractType source, const AbstractType target) {
			using enum IntegralAbstractType::Signedness;

			// @TODO: #3631 An integer is not checked against zero implicitly for now, because
			// overload resolution picks that check in confusing places, like `1u64 == 2i64`. A
			// cast still does it.
			if (target.getKind() != Kind::Integral) return false;

			const IntegralAbstractType from = source;
			const IntegralAbstractType to   = target;

			if (to.getSize() <= from.getSize()) return false;
			return not(from.getSignedness() == Signed && to.getSignedness() == Unsigned);
		}

		/**
		 * @brief A pointer-like type (`ptr`, `manyptr`, `slice`, etc.) may only have their
		 * ViewAccess relaxed (`ptr mut T` -> `ptr T`).
		 */
		ValueTypeCoercion relaxView(
			query::Context& ctx, const ValueType<>& source, const ValueType<>& target
		) {
			const AbstractType from = source.getType();
			const AbstractType into = target.getType();
			if (from.getKind() != into.getKind())
				return refused(source, target, coercion_error::IncompatibleTypes{});

			if (source.getPointeeValueType() != target.getPointeeValueType())
				return refused(source, target, coercion_error::IncompatibleTypes{});

			if (pointerViewAccess(from) == ViewAccess::ReadOnly
			    and pointerViewAccess(into) == ViewAccess::ReadWrite)
				return refused(source, target, coercion_error::ViewAccessMismatch{});
			return converted(ctx, source, target, coercion_step::ViewAccessRelax{});
		}

		/**
		 * @brief A classical value conversion.
		 */
		ValueTypeCoercion convertValue(
			query::Context& ctx, const ValueType<>& source, const ValueType<>& target
		) {
			if (source.getType() == target.getType()) {
				CoercionNode node = startNode(source, target);
				handOver(ctx, node);
				return accepted(std::move(node));
			}

			const AbstractType from = source.getType();
			const AbstractType into = target.getType();

			switch (from.getKind()) {
			case Kind::Unit:
				// A unit value is read as the unit type.
				if (into.getKind() == Kind::Meta)
					return converted(ctx, source, target, coercion_step::LiftToType{});
				break;

			case Kind::Byte:
			case Kind::Char:
				// A byte is checked against the null byte, a character against '\0'.
				if (into.getKind() == Kind::Bool)
					return converted(ctx, source, target, coercion_step::ZeroCheck{});
				break;

			case Kind::Bool:
				// A boolean is widened into an integer.
				if (into.getKind() == Kind::Integral)
					return converted(ctx, source, target, coercion_step::Numeric{});
				break;

			case Kind::Integral:
				// Only a promotion into a wider integer is implicit and only the one that keeps the
				// sign.
				if (integerWidens(from, into))
					return converted(ctx, source, target, coercion_step::Numeric{});
				break;

			case Kind::Float:
				// Only a promotion into a wider float is implicit.
				if (into.getKind() == Kind::Float
				    && FloatAbstractType{ into }.getSize() > FloatAbstractType{ from }.getSize())
					return converted(ctx, source, target, coercion_step::Numeric{});
				break;

			case Kind::RawPointer:
				if (into.getKind() == Kind::Bool)
					return converted(ctx, source, target, coercion_step::ZeroCheck{});

				if (into.getKind() == Kind::RawPointer
				    && RawPointerAbstractType{ from }.getAccess() == ViewAccess::ReadWrite)
					return converted(ctx, source, target, coercion_step::ViewAccessRelax{});
				break;

			case Kind::Tuple:
				return tupleRule(ctx, source, target);

			case Kind::Function:
				return functionRule(source, target);

			case Kind::Pointer:
			case Kind::ManyPointer:
			case Kind::CPointer:
			case Kind::Slice:
				return relaxView(ctx, source, target);

			case Kind::Void:
				CORE_PANIC("A void value should have been retyped earlier.");
			case Kind::Variant:
			case Kind::StaticArray:
			case Kind::Class:
			case Kind::TypeTemplate:
			case Kind::TemplateDeductionPlaceholder:
			case Kind::Namespace:
			case Kind::Module:
			case Kind::Import:
			case Kind::Meta:
				// These can convert to nothing at this level.
				break;

			case Kind::COUNT:
				CORE_UNREACHABLE();
			}

			// @TODO: #3656 The user conversions should be resolved here.
			return refused(source, target, coercion_error::IncompatibleTypes{});
		}

		/**
		 * @brief The main type coercion logic.
		 */
		ValueTypeCoercion planCoercion(
			query::Context&    ctx,
			const ValueType<>& source,
			const ValueType<>& target,
			const CoercionMode mode
		) {
			// First check if we're retyping a `void` type.
			if (source.getType().getKind() == Kind::Void) return retypeVoid(source, target);

			// Then check if the value is implicitly taken by `ref`, which only when the mode allows.
			if (referenceCoercionRule(source.getRefKind(), target.getRefKind(), mode).adjustment
			    == ReferenceAdjustment::RefOf)
				return takeByRef(ctx, source, target, mode);

			// Secondly, validate coercions which keep the "pointer like" behaviour.
			if (target.getRefKind() != ReferenceKind::Direct)
				return keepReference(ctx, source, target);

			// Thirdly, we packing a value into a variant.
			if (target.getType().getKind() == Kind::Variant && source.getType() != target.getType())
				return packIntoVariant(ctx, source, target);

			// Fourthly, the classical coercions.
			if (source.getRefKind() != ReferenceKind::Direct)
				// Now we know that target is Direct.
				return readThroughReference(ctx, source, target);

			return convertValue(ctx, source, target);
		}
	}

	struct IMPLEMENT_QUERY(QueryValueTypeCoercion, ValueTypeCoercion) {
		static auto provide(Context& ctx, const QKey& key) -> PResult {
			return planCoercion(ctx, key.source, key.target, key.mode);
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryValueTypeCoercion);
}
