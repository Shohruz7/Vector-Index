// Explicit instantiations: the default (ADR 0001), the five store/visited-set ablations and the two
// prefetch ablations (M4).
#include "graph/hnsw.hpp"

namespace vindex::graph {

template class HnswGraph<FlatLinkStore, GenerationVisited>;
template class HnswGraph<FlatLinkStore, GenerationVisited, NextNeighborPrefetch>;
template class HnswGraph<FlatLinkStore, GenerationVisited, AllNeighborsPrefetch>;
template class HnswGraph<FlatLinkStore, BitsetVisited>;
template class HnswGraph<FlatLinkStore, UnorderedSetVisited>;
template class HnswGraph<NestedLinkStore, GenerationVisited>;
template class HnswGraph<NestedLinkStore, BitsetVisited>;
template class HnswGraph<NestedLinkStore, UnorderedSetVisited>;

}  // namespace vindex::graph
