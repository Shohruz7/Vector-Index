#pragma once

// Error types thrown at the public API boundary (ADR 0011).
//
// Every public function documents which of these it can throw. Hot-path kernels are noexcept and
// check their preconditions with assert; public entry points validate once before the hot loop.

#include <stdexcept>

namespace vindex {

/// Base class of every error the library throws.
class Error : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// A file could not be opened or read. The message names the path and the OS error.
class IoError : public Error {
 public:
  using Error::Error;
};

/// A file was readable but its contents are malformed (truncated, wrong dimension, bad value).
/// The message names the path and, where known, the byte offset and row.
class FormatError : public Error {
 public:
  using Error::Error;
};

/// The caller violated a documented precondition of a public function (k == 0, threads == 0,
/// mismatched dimensions, ...).
class InvalidArgument : public Error {
 public:
  using Error::Error;
};

}  // namespace vindex
