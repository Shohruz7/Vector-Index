// The one instantiation the library uses (ADR 0001 defaults). M2b adds the ablation variants.
#include "graph/hnsw.hpp"

namespace vindex::graph {

template class HnswGraph<FlatLinkStore, GenerationVisited>;

}  // namespace vindex::graph
