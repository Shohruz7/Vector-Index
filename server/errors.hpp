#pragma once

// Why a Collection refuses a write, besides InvalidArgument and IoError (ADR 0015). Searches still
// work after each of these.

#include "vindex/error.hpp"

namespace vindex::server {

/// The points don't fit beside the vectors that are stored. Nothing was written.
class CollectionFull : public Error {
 public:
  using Error::Error;
};

/// The collection is being compacted. Nothing was written; try again later.
class Unavailable : public Error {
 public:
  using Error::Error;
};

/// Something failed that makes further writes unsafe. They are refused until the collection is
/// opened again. If the write was already in progress, it may or may not be there afterwards.
class WritesStopped : public Error {
 public:
  using Error::Error;
};

}  // namespace vindex::server
