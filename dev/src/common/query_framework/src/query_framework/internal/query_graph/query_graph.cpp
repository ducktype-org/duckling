// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "query_graph.hpp"

#include "node_id.hpp"

#include <base/collections/hashmap.hpp>
#include <base/config/build_type.hpp>
#include <base/pointers/box.hpp>
#include <base/pointers/ref.hpp>
#include <base/types/bit256.hpp>
#include <base/types/ints.hpp>  // IWYU pragma: export

#include <query_framework/internal/query_data/query_data.hpp>
#include <query_framework/internal/query_data/query_id.hpp>
#include <query_framework/module_flags/module_flags.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iomanip>
#include <ostream>
#include <queue>
#include <ranges>
#include <set>
#include <span>
#include <unordered_set>
#include <vector>

namespace query::internal {

	QueryGraph::QueryGraph():
		  node_deps(base::makeBox<concurrent::ConHashMap<NodeID, ChildrenData>>()),
		  node_reverse_deps(base::makeBox<concurrent::ConHashMap<NodeID, std::vector<NodeID>>>()) {}

	void QueryGraph::addDependency(NodeID from, NodeID to) {
		CORE_ASSERT(
			node_deps->contains(from), "Node not found in dep graph, call the given query first."
		);

		if (getTrackReverseGraph()) {
			CORE_ASSERT(
				query::enable_query_graph,
				"Reverse graph tracking should only be enabled when query graph is enabled"
			);
			node_reverse_deps->maybePutAndUpdate(
				to, std::vector<NodeID>{}, [from](Ref<std::vector<NodeID>> deps) {
					deps->emplace_back(from);
				}
			);
		}

		auto children_data = node_deps->atMaybe(from).value();
		auto children      = children_data->getHolder();
		children->push_back(to);
	}

	namespace {
		/**
		 * @brief Query id of every cycle center. It is registered before main, like the ids of the
		 * queries, so they do not depend on whether a cycle was found.
		 */
		const QueryID CYCLE_CENTER_QUERY_ID = registerQuery(QueryData(
			QueryKind::Dummy,
			"Query cycle center",
			{ .used_hashes = UsedHashes::UnstableHash, .preserve_in_graph = false },
			{}
		));

		/** @brief Key of the next cycle center, so every center is its own node. */
		std::atomic<u64> next_cycle_center_key = 0;

		/** @brief A new cycle center node, different from every other one. */
		NodeID nextCycleCenter() {
			const u64 key = next_cycle_center_key.fetch_add(1, std::memory_order_relaxed);
			return { CYCLE_CENTER_QUERY_ID, KeyHash{ .val = base::Bit256(key) } };
		}
	}

	bool QueryGraph::isCycleCenter(const NodeID& node) {
		return node.q_id == CYCLE_CENTER_QUERY_ID;
	}

	void QueryGraph::collapseCycle(std::span<const NodeID> cycle) {
		CORE_ASSERT(!cycle.empty(), "A query cycle has at least one node");

		const auto deps_of = [this](const NodeID& node) {
			auto children_data = node_deps->atMaybe(node);
			CORE_ASSERT(children_data.has_value(), "A node of a query cycle is not in the graph");
			return std::vector<NodeID>(*children_data.value()->getHolder());
		};

		// Another worker that detected the same cycle may have made it a star already.
		const std::vector<NodeID> first_deps = deps_of(cycle.front());
		if (first_deps.size() == 1 && isCycleCenter(first_deps.front())) {
			IF_BUILD_TYPE_DEV({
				for (const auto& member: cycle)
					CORE_ASSERT(
						deps_of(member) == first_deps,
						"A query cycle is neither a cycle nor a star: its nodes depend on "
						"different centers"
					);
			})
			return;
		}

		const std::unordered_set<NodeID> members(cycle.begin(), cycle.end());
		CORE_ASSERT(members.size() == cycle.size(), "A node is twice on a query cycle");

		// First only read: the current dependencies of every node of the cycle, and the
		// dependencies of the whole cycle that are not on it, without duplicates.
		std::vector<std::vector<NodeID>> old_deps_of_members;
		std::vector<NodeID>              external_deps;
		std::unordered_set<NodeID>       seen_external_deps;
		old_deps_of_members.reserve(cycle.size());

		for (usize i = 0; i < cycle.size(); ++i) {
			std::vector<NodeID> deps = deps_of(cycle[i]);
			CORE_ASSERT(
				std::ranges::contains(deps, cycle[(i + 1) % cycle.size()]),
				"A query cycle is neither a cycle nor a star: a node of it does not depend on the "
				"next one"
			);

			for (const auto& dep: deps)
				if (!members.contains(dep) && seen_external_deps.insert(dep).second)
					external_deps.push_back(dep);
			old_deps_of_members.push_back(std::move(deps));
		}

		// Then write: the center gets the external dependencies, every node of the cycle gets the
		// center.
		const NodeID center       = nextCycleCenter();
		const auto   center_entry = node_deps->maybePut(center, std::vector<NodeID>(external_deps));
		CORE_ASSERT(center_entry != nullptr, "A query cycle center is already in the graph");

		for (const auto& member: cycle)
			*node_deps->atMaybe(member).value()->getHolder() = std::vector<NodeID>{ center };

		if (!getTrackReverseGraph()) return;

		// The reverse graph follows the same edges: the old edges of the cycle are removed and the
		// new ones added.
		for (usize i = 0; i < cycle.size(); ++i) {
			const NodeID& member = cycle[i];
			for (const auto& dep: old_deps_of_members[i]) {
				node_reverse_deps->maybeCallOn(dep, [&member](Ref<std::vector<NodeID>> parents) {
					std::erase(*parents, member);
				});
			}
		}

		const auto add_reverse_edge = [this](NodeID from, NodeID to) {
			node_reverse_deps->maybePutAndUpdate(
				to, std::vector<NodeID>{}, [from](Ref<std::vector<NodeID>> parents) {
					parents->push_back(from);
				}
			);
		};
		for (const auto& member: cycle) add_reverse_edge(member, center);
		for (const auto& dep: external_deps) add_reverse_edge(center, dep);
	}

	std::vector<NodeID> QueryGraph::getNodeDeps(internal::NodeID node_id) const {
		CORE_ASSERT(
			node_deps->contains(node_id), "Node not found in dep graph, call the given query first."
		);

		// some simple bfs for now:
		std::set<NodeID>   visited;
		std::queue<NodeID> queue;
		queue.push(node_id);

		while (!queue.empty()) {
			auto visited_node_id = queue.front();
			queue.pop();

			if (visited.contains(visited_node_id)) continue;
			visited.insert(visited_node_id);

			CORE_ASSERT(
				node_deps->contains(visited_node_id),
				"Node not found in dep graph. Node ID: ",
				visited_node_id.q_id.getData().name,
				" Key: ",
				visited_node_id.hash.val.toStringHex()
			);

			const auto node            = node_deps->atMaybe(visited_node_id).value();
			auto       children_holder = node->getHolder();
			for (auto dep: *children_holder)
				if (!visited.contains(dep)) queue.push(dep);
		}

		// make issue for query types (side input/input/standard/etc):
		// it would be cool to print only input ones, but for now we print all of them:

		return { visited.begin(), visited.end() };
	}

	std::vector<NodeID> QueryGraph::getNodeDepsFiltered(
		internal::NodeID node_id, QueryID dependency_id
	) const {
		return getNodeDeps(node_id) | std::views::filter([dependency_id](const NodeID& id) {
				   return id.q_id == dependency_id;
			   })
		     | std::ranges::to<std::vector<NodeID>>();
	}

	const std::vector<NodeID>& QueryGraph::getDirectDependencies(const NodeID& node_id) const {
		CORE_ASSERT(
			node_deps->contains(node_id),
			"Node not found in dep graph when requesting direct dependencies."
		);
		auto  children_data   = node_deps->atMaybe(node_id).value();
		auto  children_holder = children_data->getHolder();
		auto& children        = *children_holder;
		children_holder.release();
		return children;
	}

	void QueryGraph::debugPrint(std::ostream& out) const {
		out << "Dep Graph: \n";
		std::vector<NodeID> all_nodes;
		for (const auto& [k, _]: *node_deps) all_nodes.push_back(k);
		debugPrintNodes(all_nodes, out);
	}

	void QueryGraph::debugPrintForDrawing(std::ostream& out) const {
		out << "Dep Graph: \n";
		out << node_deps->size() << "\n";

		std::map<NodeID, u64> index;
		u64                   id = 0;
		for (auto& [k, _]: *node_deps) {
			index[k] = id++;
			out << id << " " << k.q_id.getData().name << "\n";
		}

		for (auto& [k, v]: *node_deps) {
			auto children_holder = v.getHolder();
			for (auto& dep: *children_holder) out << index[k] << " " << index[dep] << "\n";
		}
	}

	void QueryGraph::debugPrintNodes(const std::vector<NodeID>& nodes, std::ostream& out) const {
		std::string spacing(25, ' ');
		for (const auto& n: nodes) {
			auto        children_data   = node_deps->atMaybe(n).value();
			auto        children_holder = children_data->getHolder();
			const auto& node_data_entry = *children_holder;
			out << "    > Query - " << std::setw(5) << std::left;
			out << n.q_id.asInt() << "\"" << n.q_id.getData().name << "\"";
			out << " Key " << n.hash.val << " :=>\n";
			for (const auto& dep: node_data_entry) {
				out << spacing << "(Q: \"" << dep.q_id.getData().name << "\", "
				    << "K: " << dep.hash.val << "),\n";
			}
			if (!node_data_entry.empty()) out << '\n';
		}
	}

	bool QueryGraph::compare(const QueryGraph& other) const {
		if (node_deps->size() != other.node_deps->size()) return false;

		for (auto& [node, deps]: *node_deps) {
			auto it = other.node_deps->atMaybe(node);
			if (!it.has_value()) return false;

			auto deps_holder       = deps.getHolder();
			auto other_deps_holder = it.value()->getHolder();

			if (*deps_holder != *other_deps_holder) return false;
		}

		for (auto& [node, deps]: *other.node_deps) {
			auto it = node_deps->atMaybe(node);
			if (!it.has_value()) return false;

			auto deps_holder       = deps.getHolder();
			auto other_deps_holder = it.value()->getHolder();

			bool are_same = *deps_holder == *other_deps_holder;
			if (!are_same) return false;
		}

		return true;
	}

	bool QueryGraph::ReducedGraphData::isConsistent() const {
		if (nodes.size() != adjacency.size()) return false;
		for (const auto& deps: adjacency)
			for (usize dep_idx: deps)
				if (dep_idx >= nodes.size()) return false;

		// Duplicate NodeIDs are not looked for here: fromReducedGraphData finds them for free
		// while it inserts the nodes, including the ones that only appear after remapping.
		return true;
	}

	QueryGraph::ReducedGraphData QueryGraph::toReducedGraphData() const {
		std::vector<NodeID> nodes;
		nodes.reserve(node_deps->size());
		base::HashMap<NodeID, usize> node_to_index;

		usize next_index = 0;
		for (const auto& [node, _]: *node_deps) {
			node_to_index.put(node, next_index++);
			nodes.push_back(node);
		}

		const usize node_count = nodes.size();

		std::vector<std::vector<usize>> adjacency(node_count);
		for (const auto& node: nodes) {
			auto& deps        = *node_deps->atMaybe(node).value();
			auto  deps_holder = deps.getHolder();

			auto& out = adjacency.at(node_to_index.at(node));
			out.reserve(deps_holder->size());
			for (const auto& dep: *deps_holder) {
				CORE_ASSERT(
					node_to_index.contains(dep),
					"Dependency node missing from graph during serialization."
				);
				out.push_back(node_to_index.at(dep));
			}
		}

		return ReducedGraphData{ .nodes = std::move(nodes), .adjacency = std::move(adjacency) };
	}

	base::Optional<QueryGraph> QueryGraph::fromReducedGraphData(
		ReducedGraphData reduced_graph, std::function<NodeID(NodeID)> node_mapper
	) {
		if (!node_mapper) node_mapper = [](NodeID node) { return node; };

		if (!reduced_graph.isConsistent()) return {};

		QueryGraph graph;

		std::vector<NodeID> nodes;
		nodes.reserve(reduced_graph.nodes.size());
		for (const NodeID& raw_node: reduced_graph.nodes) nodes.emplace_back(node_mapper(raw_node));

		for (usize node_index = 0; node_index < nodes.size(); ++node_index) {
			const auto& deps = reduced_graph.adjacency.at(node_index);

			std::vector<NodeID> children;
			children.reserve(deps.size());

			for (usize dep_index: deps) children.emplace_back(nodes.at(dep_index));

			auto key_value_pair
			    = graph.node_deps->maybePut(nodes.at(node_index), std::move(children));

			// The same NodeID twice - in the stream, or after node_mapper - is not one graph.
			if (key_value_pair == nullptr) return {};
		}

		return base::Optional<QueryGraph>{ std::move(graph) };
	}

	std::vector<NodeID> QueryGraph::getAllNodes() const {
		std::vector<NodeID> nodes;
		nodes.reserve(node_deps->size());
		for (const auto& [node, _]: *node_deps) nodes.push_back(node);
		return nodes;
	}

	bool QueryGraph::hasDependencies(const NodeID& node_id) const {
		auto it = node_deps->atMaybe(node_id);
		if (!it.has_value()) return false;
		auto& deps        = *it.value();
		auto  deps_holder = deps.getHolder();
		return !deps_holder->empty();
	}

	QueryGraph::Dependents QueryGraph::getDependentNodes(
		const std::vector<NodeID>& start_nodes
	) const {
		CORE_ASSERT(
			getTrackReverseGraph(),
			"Reverse graph tracking must be enabled to erase nodes based on dependencies."
		);

		enum class State {
			PreVisit,
			PostVisit,
		};
		std::vector<std::pair<NodeID, State>> stack;
		stack.reserve(start_nodes.size());
		for (auto& start_node: start_nodes) stack.emplace_back(start_node, State::PreVisit);

		std::unordered_set<NodeID> visited;
		std::vector<NodeID>        result;

		while (not stack.empty()) {
			auto [node, state] = stack.back();
			stack.pop_back();

			switch (state) {
			case State::PreVisit: {
				if (visited.contains(node)) continue;
				visited.insert(node);

				stack.emplace_back(node, State::PostVisit);

				if_opt_some(node_reverse_deps->atMaybe(node), its_reverse_deps) {
					for (auto& new_node: *its_reverse_deps)
						stack.emplace_back(new_node, State::PreVisit);
				}
				break;
			}
			case State::PostVisit: {
				result.push_back(node);
				break;
			}
			}
		}

		return QueryGraph::Dependents{ .dependents_recursive = std::move(result) };
	}

	void QueryGraph::eraseNodes(const QueryGraph::Dependents& nodes_to_erase) {
		CORE_ASSERT(
			getTrackReverseGraph(),
			"Reverse graph tracking must be enabled to erase nodes based on dependencies."
		);


		// A(input) <- B <- C
		//        D <--┘
		// deps(B) = {A, D}
		// rev_deps(A) = {B}
		// rev_deps(D) = {B}
		//
		// Erasing B removes it from the reverse dependencies of A and D. Erased nodes often share
		// a dependency (e.g. every function reading one constant), so every touched
		// reverse-dependency list is filtered once against the set of erased nodes, which keeps
		// this linear in the number of erased nodes. The lists of erased nodes are dropped as a
		// whole.
		const auto&                      erase_list = nodes_to_erase.dependents_recursive;
		const std::unordered_set<NodeID> erased(erase_list.begin(), erase_list.end());
		std::unordered_set<NodeID>       touched;
		for (const auto& node: erase_list) {
			// Some inputs may have no dependencies at all when in Language Server mode (e.g. no
			// queries were executed between reparsings).
			if_opt_some(node_deps->atMaybe(node), node_deps_children_data) {
				auto removed_node_deps = node_deps_children_data->getHolder();
				for (const auto& dep: *removed_node_deps) touched.insert(dep);
			}
		}
		for (const auto& dep: touched) {
			if (erased.contains(dep)) continue;
			if_opt_some(node_reverse_deps->atMaybe(dep), its_reverse_deps) {
				std::erase_if(*its_reverse_deps, [&](const NodeID& n) {
					return erased.contains(n);
				});
			}
		}
		for (const auto& node: erase_list) {
			node_deps->erase(node);
			node_reverse_deps->erase(node);
		}
	}
}
